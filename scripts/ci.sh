#!/usr/bin/env bash
# scripts/ci.sh — GitHub Actions CI 运行状态监控
#
# 三种模式：默认 watch（跟踪一次运行直到结束）、--once（一次状态快照）、
# --daemon（常驻跟踪之后出现的每次新运行）。失败时列出失败作业并抓取
# --log-failed 日志尾部；退出码可直接串到其它命令。
#
# 仅覆盖 GitHub Actions，依赖 gh（已登录）与 jq。
#
# 用法: ./ci.sh --help

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"

usage() {
  cat <<'EOF'
用法: ci.sh [选项]

模式（默认 watch，跟踪一次运行直到结束）:
  --once              只打印一次状态快照，不等待、不轮询
  --daemon            常驻监控，跟踪启动后出现的每次新运行直到结束

选项:
  --run ID            指定 run ID。默认自动选最新 in_progress，若无则取最近一次
  --workflow NAME     按 workflow 名称过滤自动选取 / 守护发现（子串匹配，忽略大小写）
  --interval SEC      轮询间隔，watch 默认 15，daemon 默认 30
  --timeout SEC       watch 最长等待秒数，默认 1800；0 表示不限
  --log-lines N       失败时打印日志尾部行数，默认 80
  --repo OWNER/REPO   覆盖仓库（默认从 origin 解析）
  -h, --help          显示帮助

退出码:
  0   成功（或仅查询）
  1   CI 结论非 success（failure / cancelled / timed_out 等）
  2   监控超时
  3   参数或环境错误（gh/jq 缺失、未登录、run 不存在）
  130 用户中断

示例:
  ./ci.sh                              # 跟踪当前正在跑的那次 CI
  ./ci.sh --run 46233464577            # 跟踪指定 run
  ./ci.sh --once                       # 只看一次状态
  ./ci.sh --daemon --interval 30       # 常驻监控后续每次 push
  ./ci.sh --once --workflow Sanitizers

说明: daemon 串行跟踪，某个 run 运行期间新出现的 run 要等它结束后才会被发现。
EOF
}

log() { printf '[ci] %s\n' "$*"; }
die() { printf '[ci] ERROR: %s\n' "$*" >&2; exit 3; }

# ---------------------------------------------------------------- 参数解析
MODE="watch"
MODE_EXPLICIT=0
RUN_ID=""
WORKFLOW=""
INTERVAL=""
TIMEOUT=1800
LOG_LINES=80
REPO=""

need_arg() { [ "$#" -ge 2 ] || die "$1 缺少参数"; }
is_uint()  { [[ "$1" =~ ^[0-9]+$ ]]; }

while [ "$#" -gt 0 ]; do
  case "$1" in
    --once|--daemon)
      if [ "$MODE_EXPLICIT" -eq 1 ] && [ "$MODE" != "${1#--}" ]; then
        die "--once 与 --daemon 不能同时使用"
      fi
      MODE="${1#--}"; MODE_EXPLICIT=1; shift ;;
    --run)       need_arg "$@"; RUN_ID="$2";   shift 2 ;;
    --workflow)  need_arg "$@"; WORKFLOW="$2"; shift 2 ;;
    --interval)  need_arg "$@"; INTERVAL="$2"; shift 2 ;;
    --timeout)   need_arg "$@"; TIMEOUT="$2";  shift 2 ;;
    --log-lines) need_arg "$@"; LOG_LINES="$2"; shift 2 ;;
    --repo)      need_arg "$@"; REPO="$2";     shift 2 ;;
    -h|--help|help) usage; exit 0 ;;
    *) die "未知参数: $1（用 --help 查看）" ;;
  esac
done

if [ -z "$INTERVAL" ]; then
  if [ "$MODE" = "daemon" ]; then INTERVAL=30; else INTERVAL=15; fi
fi
is_uint "$INTERVAL"  || die "--interval 必须是整数"
is_uint "$TIMEOUT"   || die "--timeout 必须是整数"
is_uint "$LOG_LINES" || die "--log-lines 必须是整数"
[ "$INTERVAL"  -gt 0 ] || die "--interval 必须大于 0"
[ "$LOG_LINES" -gt 0 ] || die "--log-lines 必须大于 0"
if [ -n "$RUN_ID" ] && ! is_uint "$RUN_ID"; then die "--run 必须是数字 ID"; fi
if [ "$MODE" = "daemon" ] && [ -n "$RUN_ID" ]; then die "--daemon 与 --run 不能同时使用"; fi

LOG_FILE=""
LOG_PART=""
trap 'rm -f "${LOG_PART:-}"; printf "\n[ci] 已中断\n" >&2; exit 130' INT TERM

# ---------------------------------------------------------------- 环境与仓库
check_env() {
  command -v gh >/dev/null 2>&1 || die "缺少 gh（GitHub CLI），请先安装"
  command -v jq >/dev/null 2>&1 || die "缺少 jq，请先安装"
  gh auth status >/dev/null 2>&1  || die "gh 未登录或凭据失效，请运行 gh auth login"
}

resolve_repo() {
  local url
  url="$(git -C "$REPO_DIR" remote get-url origin 2>/dev/null || true)"
  case "$url" in
    git@github.com:*)       url="${url#git@github.com:}" ;;
    https://github.com/*)   url="${url#https://github.com/}" ;;
    ssh://git@github.com/*) url="${url#ssh://git@github.com/}" ;;
    *) printf '%s' 'quintin-lee/Minefolio'; return 0 ;;
  esac
  url="${url%.git}"
  printf '%s' "$url"
}

# ---------------------------------------------------------------- 数据获取
FIELDS='status,conclusion,displayTitle,headBranch,event,headSha,createdAt,startedAt,updatedAt,url,workflowName,jobs'
RUN_JSON=""

jqr() { printf '%s' "$RUN_JSON" | jq -r "$1" 2>/dev/null; }

list_runs() {
  gh -R "$REPO" run list --limit 20 --json databaseId,status,workflowName 2>/dev/null
}

fetch_run() {
  local out
  out="$(gh -R "$REPO" run view "$1" --json "$FIELDS" 2>/dev/null)" || return 1
  printf '%s' "$out" | jq -e '.jobs | type == "array"' >/dev/null 2>&1 || return 1
  RUN_JSON="$out"
  return 0
}

# workflow 过滤（子串、忽略大小写），供两种列表用途复用
RUN_FILTER='
  ( if $wf == "" then .
    else map(select((.workflowName // "" | ascii_downcase) | contains($wf | ascii_downcase)))
    end ) as $r
'
RUN_PICK="$RUN_FILTER"'
  | ( ( $r | map(select(.status == "in_progress")) | max_by(.databaseId) | .databaseId? )
      // ( $r | max_by(.databaseId) | .databaseId? ) ) // empty
'
RUN_ROWS="$RUN_FILTER"'
  | .[] | "\(.databaseId)\t\(.status)"
'

pick_run() {
  local raw out
  raw="$(list_runs)" || return 1
  out="$(printf '%s' "$raw" | jq -r --arg wf "$WORKFLOW" "$RUN_PICK" | head -n 1)" || return 1
  [ -n "$out" ] || return 1
  printf '%s' "$out"
}

run_list_rows() {
  local raw
  raw="$(list_runs)" || return 1
  printf '%s' "$raw" | jq -r --arg wf "$WORKFLOW" "$RUN_ROWS"
}

# ---------------------------------------------------------------- 展示
elapsed() {
  local s c d
  [ -n "${1:-}" ] && [ "$1" != "null" ] && [ -n "${2:-}" ] && [ "$2" != "null" ] \
    || { printf -- '-'; return 0; }
  s="$(date -d "$1" +%s 2>/dev/null)" || { printf -- '-'; return 0; }
  c="$(date -d "$2" +%s 2>/dev/null)" || { printf -- '-'; return 0; }
  d=$((c - s))
  [ "$d" -lt 0 ] && d=0
  if [ "$d" -ge 60 ]; then
    printf '%dm%02ds' "$((d / 60))" "$((d % 60))"
  else
    printf '%ds' "$d"
  fi
}

declare -A JOB_STATE=()
TOTAL=0; DONE=0; RUNNING=0; PENDING=0; OK_COUNT=0; FAIL_COUNT=0; OTHER_COUNT=0

reset_job_state() {
  local k
  for k in "${!JOB_STATE[@]}"; do unset "JOB_STATE[$k]"; done
}

job_line() {
  local name="$1" status="$2" conclusion="$3" started="$4" completed="$5"
  local tag dur
  dur="$(elapsed "$started" "$completed")"
  case "$status:$conclusion" in
    completed:success)                       tag='[OK]  ' ;;
    completed:failure)                       tag='[FAIL]' ;;
    completed:timed_out|completed:action_required) tag='[FAIL]' ;;
    completed:*)                             tag='[SKIP]'; dur='-' ;;
    in_progress:*)                           tag='[RUN] ' ;;
    *)                                       tag='[WAIT]'; dur='-' ;;
  esac
  printf '  %s %-44s %s\n' "$tag" "$name" "$dur"
}

# $1 = 1 时只打印状态发生变化的作业，避免轮询刷屏
render_jobs() {
  local incremental="$1"
  local rows name status conclusion started completed url key cur
  rows="$(jqr '.jobs[] | [ (.name // ""), (.status // ""), (.conclusion // ""),
                          (.startedAt // ""), (.completedAt // ""), (.url // "") ]
                | join("\u001f")')" || return 1
  TOTAL=0; DONE=0; RUNNING=0; PENDING=0; OK_COUNT=0; FAIL_COUNT=0; OTHER_COUNT=0
  while IFS=$'\x1f' read -r name status conclusion started completed url || [ -n "${name:-}" ]; do
    [ -n "${name:-}" ] || continue
    TOTAL=$((TOTAL + 1))
    key="$name"
    cur="$status:$conclusion"
    if [ "$status" = "completed" ]; then
      DONE=$((DONE + 1))
      case "$conclusion" in
        success) OK_COUNT=$((OK_COUNT + 1)) ;;
        failure|timed_out|action_required) FAIL_COUNT=$((FAIL_COUNT + 1)) ;;
        *) OTHER_COUNT=$((OTHER_COUNT + 1)) ;;
      esac
    else
      PENDING=$((PENDING + 1))
      [ "$status" = "in_progress" ] && RUNNING=$((RUNNING + 1))
    fi
    if [ "$incremental" -ne 1 ] || [ "${JOB_STATE["$key"]:-}" != "$cur" ]; then
      JOB_STATE["$key"]="$cur"
      job_line "$name" "$status" "$conclusion" "$started" "$completed"
    fi
  done <<< "$rows"
  return 0
}

print_header() {
  local status conclusion
  status="$(jqr '.status // ""')"
  conclusion="$(jqr '.conclusion // ""')"
  printf '\n== run %s ==\n' "$1"
  printf '标题   : %s\n' "$(jqr '.displayTitle // ""')"
  printf '工作流 : %s\n' "$(jqr '.workflowName // ""')"
  printf '分支   : %-12s 事件: %-16s 提交: %s\n' \
    "$(jqr '.headBranch // ""')" "$(jqr '.event // ""')" \
    "$(jqr '.headSha // ""' | cut -c1-8)"
  if [ -n "$conclusion" ]; then
    printf '状态   : %s / %s\n' "$status" "$conclusion"
  else
    printf '状态   : %s\n' "$status"
  fi
  printf '开始   : %s\n' "$(jqr '.startedAt // .createdAt // ""')"
  printf '链接   : %s\n' "$(jqr '.url // ""')"
  printf '\n'
}

print_result() {
  local conclusion end_ts=''
  conclusion="$(jqr '.conclusion // ""')"
  # run 级别没有 completedAt，用已完成作业里最晚的 completedAt 近似整体结束时间
  if [ "$(jqr '.status')" = "completed" ]; then
    end_ts="$(jqr '[.jobs[].completedAt // empty] | max // ""')"
  fi
  printf '\n== 结果 ==\n'
  printf '结论   : %s\n' "${conclusion:-（未完成）}"
  printf '耗时   : %s\n' "$(elapsed "$(jqr '.startedAt // .createdAt // ""')" "$end_ts")"
  printf '作业   : %s 总计 / %s 成功 / %s 失败 / %s 其它\n' \
    "$TOTAL" "$OK_COUNT" "$FAIL_COUNT" "$OTHER_COUNT"
  [ "$PENDING" -eq 0 ] || printf '未结束 : %s\n' "$PENDING"
}

dump_failed_log() {
  local id="$1"
  LOG_FILE="${TMPDIR:-/tmp}/minefolio-ci-${id}-failed.log"
  LOG_PART="${LOG_FILE}.part"
  log "正在拉取失败日志（最多 60s）…"
  timeout 60 gh -R "$REPO" run view "$id" --log-failed > "$LOG_PART" 2>/dev/null || true
  if [ -s "$LOG_PART" ]; then
    mv -f "$LOG_PART" "$LOG_FILE"
  else
    rm -f "$LOG_PART"
  fi
  LOG_PART=""
  if [ -s "$LOG_FILE" ]; then
    log "完整日志: $LOG_FILE"
    printf -- '----- 日志尾部 (最后 %s 行) -----\n' "$LOG_LINES"
    sed -r 's/\x1B\[[0-9;]*[mK]//g' "$LOG_FILE" | tail -n "$LOG_LINES"
    printf -- '----- 日志结束 -----\n'
  else
    rm -f "$LOG_FILE"
    log "未取到失败日志（可能日志已过期或权限不足），请用上方作业链接查看"
  fi
}

report_failure() {
  local id="$1" rows name conclusion url
  rows="$(jqr '.jobs[]
               | select(.conclusion == "failure" or .conclusion == "timed_out" or .conclusion == "action_required")
               | [ (.name // ""), (.conclusion // ""), (.url // "") ] | join("\u001f")')" || true
  if [ -n "$rows" ]; then
    printf '\n失败作业:\n'
    while IFS=$'\x1f' read -r name conclusion url || [ -n "${name:-}" ]; do
      [ -n "${name:-}" ] || continue
      printf '  [FAIL] %s (%s)\n' "$name" "$conclusion"
      [ -n "${url:-}" ] && printf '         %s\n' "$url"
    done <<< "$rows"
  fi
  dump_failed_log "$id"
}

# ---------------------------------------------------------------- 三种模式
# 返回: 0 成功, 1 结论非 success, 2 超时, 3 读取失败
watch_run() {
  local id="$1" start_ts now conclusion
  reset_job_state
  fetch_run "$id" || { log "WARN: 无法读取 run $id"; return 3; }
  print_header "$id"
  render_jobs 0 || { log "WARN: 作业状态解析失败"; return 3; }

  if [ "$(jqr '.status')" != "completed" ]; then
    start_ts="$(date +%s)"
    while :; do
      sleep "$INTERVAL"
      now="$(date +%s)"
      if [ "$TIMEOUT" -gt 0 ] && [ "$((now - start_ts))" -ge "$TIMEOUT" ]; then
        log "等待超过 ${TIMEOUT}s，停止监控"
        printf '\n== 超时时的状态 ==\n'
        render_jobs 0 || true
        return 2
      fi
      fetch_run "$id" || { log "WARN: 刷新 run $id 失败，稍后重试"; continue; }
      render_jobs 1 || true
      [ "$(jqr '.status')" = "completed" ] && break
      log "${DONE}/${TOTAL} 完成，${PENDING} 未结束 … ${INTERVAL}s 后刷新"
    done
  fi

  print_result
  conclusion="$(jqr '.conclusion // ""')"
  if [ -z "$conclusion" ] || [ "$conclusion" = "success" ]; then return 0; fi
  report_failure "$id"
  return 1
}

run_once() {
  local id="$RUN_ID" conclusion
  [ -n "$id" ] || id="$(pick_run)" || die "未找到匹配的 run（检查 --workflow 或 gh 权限）"
  fetch_run "$id" || die "无法读取 run $id（ID 不存在或无权访问）"
  reset_job_state
  log "快照模式，仓库 $REPO"
  print_header "$id"
  render_jobs 0 || die "作业状态解析失败"
  print_result
  if [ "$(jqr '.status')" != "completed" ]; then
    log "run 仍在进行中，快照结束（去掉 --once 即可等待）"
    return 0
  fi
  conclusion="$(jqr '.conclusion // ""')"
  [ "$conclusion" = "success" ] && return 0
  report_failure "$id"
  return 1
}

run_daemon() {
  local raw id status pending=""
  declare -A SEEN=()
  raw="$(run_list_rows)" || die "无法列出 run"
  while IFS=$'\t' read -r id status || [ -n "${id:-}" ]; do
    [ -n "${id:-}" ] || continue
    if [ "$status" = "in_progress" ]; then
      pending="$pending $id"
    else
      SEEN["$id"]=1
    fi
  done <<< "$raw"

  log "守护模式已启动，仓库 $REPO，间隔 ${INTERVAL}s，超时 ${TIMEOUT}s"
  if [ -n "$pending" ]; then
    log "启动前已在运行的 run:$pending"
  else
    log "已记录当前 run 为基线，等待新的运行…"
  fi

  while :; do
    for id in $pending; do
      SEEN["$id"]=1
      watch_run "$id" || true
    done
    pending=""
    sleep "$INTERVAL"
    raw="$(run_list_rows)" || { log "WARN: 列出 run 失败，稍后重试"; continue; }
    while IFS=$'\t' read -r id status || [ -n "${id:-}" ]; do
      [ -n "${id:-}" ] || continue
      [ -z "${SEEN["$id"]:-}" ] && pending="$pending $id"
    done <<< "$raw"
  done
}

# ---------------------------------------------------------------- 主流程
check_env
[ -n "$REPO" ] || REPO="$(resolve_repo)"
log "Minefolio CI 监控  仓库: $REPO"

case "$MODE" in
  once)   run_once; exit $? ;;
  daemon) run_daemon ;;
  watch)
    [ -n "$RUN_ID" ] || RUN_ID="$(pick_run)" || die "未找到匹配的 run"
    log "跟踪模式，间隔 ${INTERVAL}s，超时 ${TIMEOUT}s"
    watch_run "$RUN_ID"
    rc=$?
    case "$rc" in
      0) exit 0 ;;
      1) exit 1 ;;
      2) exit 2 ;;
      *) die "无法读取 run $RUN_ID" ;;
    esac ;;
esac
