/**
 * @file skill_exec.c
 * @brief Bounded local process execution and Linux sandbox enforcement for L3 skills.
 *
 * Extracted from skill.c.
 *
 * @copyright MIT License
 */

#include "skill_internal.h"
#include "csilk/core/sys_io.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__linux__)
#include <sched.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#if defined(__has_include)
#if __has_include(<linux/seccomp.h>)
#if __has_include(<linux/filter.h>)
#if __has_include(<linux/audit.h>)
#define CSILK_HAVE_LINUX_SECCOMP_HEADERS 1
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#endif
#endif
#endif
#endif
#endif

/* --- Local execution (L3 script, bounded process) --- */

#define SKILL_EXEC_DEFAULT_TIMEOUT_MS 30000
#define SKILL_EXEC_DEFAULT_MAX_OUTPUT 65536

int
csilk_ai_skill_set_exec_cfg(csilk_ai_skill_t* sk, const csilk_skill_exec_cfg_t* cfg)
{
    if (!sk || !cfg) {
        return -1;
    }
    free(sk->exec_cfg.root);
    free(sk->exec_cfg.env);
    sk->exec_cfg.root = cfg->root ? strdup(cfg->root) : NULL;
    sk->exec_cfg.env = cfg->env ? strdup(cfg->env) : NULL;
    sk->exec_cfg.timeout_ms = cfg->timeout_ms;
    sk->exec_cfg.max_output_bytes = cfg->max_output_bytes;
    sk->exec_cfg.sandbox_flags = cfg->sandbox_flags;
    if (cfg->root && !sk->exec_cfg.root) {
        return -1;
    }
    if (cfg->env && !sk->exec_cfg.env) {
        free(sk->exec_cfg.root);
        sk->exec_cfg.root = NULL; /* avoid double free in csilk_ai_skill_free */
        return -1;
    }
    return 0;
}

/**
 * @brief Reject any path that escapes @p root: absolute paths, `..` segments,
 *        or NUL bytes.
 */
static int
path_within_root(const char* root, const char* path)
{
    if (!root || !path) {
        return -1;
    }
    if (path[0] == '/' || path[0] == 0) {
        return -1;
    }
    if (strpbrk(path, "\n\r") != NULL) {
        return -1;
    }
    /* Disallow any parent-directory reference. */
    for (const char* p = path; *p; p++) {
        if (p[0] == '.' && p[1] == '.') {
            if (p == path && p[2] == '.') {
                return -1; /* `.../...` */
            }
            if (p[2] == '/' || p[2] == 0) {
                return -1; /* `..` or `../` */
            }
        }
    }
    return 0;
}

/** @brief Canonicalize @p root/@p path and reject directory-symlink escapes.
 *
 * path_within_root() only inspects the literal string; a symlinked directory
 * inside the root could still point outside it. Resolve the parent directory
 * with realpath() and require it to stay under the canonical root. The final
 * component is deliberately left unresolved so legitimate executable symlinks
 * (e.g. bin/sh -> /bin/sh) keep working. Runs in the parent (before fork)
 * because realpath() is not async-signal-safe. */
static int
path_resolve_in_root(const char* root, const char* path, char* out, size_t out_size)
{
    char root_real[PATH_MAX];
    if (!realpath(root, root_real)) {
        return -1;
    }
    char joined[PATH_MAX];
    int  n = snprintf(joined, sizeof(joined), "%s/%s", root_real, path);
    if (n < 0 || (size_t)n >= sizeof(joined)) {
        return -1;
    }

    char* slash = strrchr(joined, '/');
    if (!slash || slash[1] == '\0') {
        return -1;
    }
    const char* base = slash + 1;
    *slash = '\0';

    char parent_real[PATH_MAX];
    if (!realpath(joined, parent_real)) {
        return -1;
    }
    size_t root_len = strlen(root_real);
    bool   under_root;
    if (root_len == 1 && root_real[0] == '/') {
        under_root = true; /* root is the filesystem root */
    } else {
        under_root = strncmp(parent_real, root_real, root_len) == 0 &&
                     (parent_real[root_len] == '/' || parent_real[root_len] == '\0');
    }
    if (!under_root) {
        return -1;
    }

    n = snprintf(out, out_size, "%s/%s", parent_real, base);
    if (n < 0 || (size_t)n >= out_size) {
        return -1;
    }
    return 0;
}

#if defined(__linux__) && defined(CSILK_HAS_SECCOMP_SANDBOX) &&                                    \
    defined(CSILK_HAVE_LINUX_SECCOMP_HEADERS)
/* Emit a deny-with-EPERM pair for syscall `name`. */
#define _CSILK_DENY_SYSCALL(name)                                                                  \
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_##name, 0, 1),                                        \
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA))

static int
_csilk_skill_apply_sandbox(int flags)
{
    if (!flags) {
        return 0;
    }

    /* 1. Linux namespaces isolation (if requested).
     * In containerized or unprivileged environments, unshare may return ENOSYS or EPERM.
     * We attempt it gracefully with and without CLONE_NEWUSER. */
    if (flags & (CSILK_SKILL_SANDBOX_NET | CSILK_SKILL_SANDBOX_PID)) {
        int unshare_flags = 0;
        if (flags & CSILK_SKILL_SANDBOX_NET) {
            unshare_flags |= CLONE_NEWNET;
        }
        if (flags & CSILK_SKILL_SANDBOX_PID) {
            unshare_flags |= CLONE_NEWPID;
        }
        if (unshare(unshare_flags) != 0) {
#ifdef CLONE_NEWUSER
            (void)unshare(unshare_flags | CLONE_NEWUSER);
#endif
        }
    }

    /* 2. Disallow acquiring new privileges via setuid/setgid binaries.
     * This is required by the Linux kernel to install unprivileged seccomp filters. */
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        return -1;
    }

    /* 3. Seccomp BPF filter to restrict network and dangerous system calls */
    if (flags & (CSILK_SKILL_SANDBOX_SECCOMP | CSILK_SKILL_SANDBOX_NET)) {
        struct sock_filter filter[] = {
            /* 3.1 Validate architecture */
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (offsetof(struct seccomp_data, arch))),
#if defined(__x86_64__)
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_X86_64, 1, 0),
#elif defined(__aarch64__)
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_AARCH64, 1, 0),
#else
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 0),
#endif
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

            /* 3.2 Load syscall number */
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (offsetof(struct seccomp_data, nr))),

        /* 3.3 Deny network syscalls (EPERM) */
#ifdef __NR_socket
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_socket, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_connect
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_connect, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_bind
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_bind, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_listen
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_listen, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_accept
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_accept, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_accept4
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_accept4, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_sendto
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_sendto, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_sendmsg
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_sendmsg, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_socketpair
            _CSILK_DENY_SYSCALL(socketpair),
#endif
#ifdef __NR_sendmmsg
            _CSILK_DENY_SYSCALL(sendmmsg),
#endif
#ifdef __NR_recvmmsg
            _CSILK_DENY_SYSCALL(recvmmsg),
#endif
#ifdef __NR_io_uring_setup
            _CSILK_DENY_SYSCALL(io_uring_setup),
#endif
#ifdef __NR_io_uring_enter
            _CSILK_DENY_SYSCALL(io_uring_enter),
#endif
#ifdef __NR_io_uring_register
            _CSILK_DENY_SYSCALL(io_uring_register),
#endif

        /* 3.4 Deny dangerous privileges and system alteration */
#ifdef __NR_ptrace
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_ptrace, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_bpf
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_bpf, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_reboot
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_reboot, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_mount
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_mount, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_umount2
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_umount2, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_chroot
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_chroot, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_setuid
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_setuid, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_setgid
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_setgid, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EPERM & SECCOMP_RET_DATA)),
#endif
#ifdef __NR_setns
            _CSILK_DENY_SYSCALL(setns),
#endif
#ifdef __NR_unshare
            _CSILK_DENY_SYSCALL(unshare),
#endif
#ifdef __NR_pivot_root
            _CSILK_DENY_SYSCALL(pivot_root),
#endif
#ifdef __NR_open_by_handle_at
            _CSILK_DENY_SYSCALL(open_by_handle_at),
#endif
#ifdef __NR_name_to_handle_at
            _CSILK_DENY_SYSCALL(name_to_handle_at),
#endif
#ifdef __NR_init_module
            _CSILK_DENY_SYSCALL(init_module),
#endif
#ifdef __NR_finit_module
            _CSILK_DENY_SYSCALL(finit_module),
#endif
#ifdef __NR_delete_module
            _CSILK_DENY_SYSCALL(delete_module),
#endif
#ifdef __NR_kexec_load
            _CSILK_DENY_SYSCALL(kexec_load),
#endif
#ifdef __NR_swapon
            _CSILK_DENY_SYSCALL(swapon),
#endif
#ifdef __NR_swapoff
            _CSILK_DENY_SYSCALL(swapoff),
#endif

            /* 3.5 Allow normal syscalls */
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        };

        struct sock_fprog prog = {
            .len = (unsigned short)(sizeof(filter) / sizeof(filter[0])),
            .filter = filter,
        };

        if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) != 0) {
            return -1;
        }
    }

    return 0;
}
#undef _CSILK_DENY_SYSCALL
#else
static inline int
_csilk_skill_apply_sandbox(int flags)
{
    /* Sandbox requested but this platform/build cannot enforce it: refuse to
     * run rather than silently executing the skill unsandboxed. */
    return flags ? -1 : 0;
}
#endif

int
csilk_skill_exec_local(
    csilk_ai_skill_t* sk, const char* path, const char* args, int timeout_ms, char** out_result)
{
    if (out_result) {
        *out_result = NULL;
    }
    if (!sk || !out_result) {
        return -1;
    }

    if (!sk->exec_cfg.root) {
        *out_result = strdup("{\"error\":\"no exec root configured\"}");
        return -1;
    }
    if (path_within_root(sk->exec_cfg.root, path) != 0) {
        *out_result = strdup("{\"error\":\"path escapes exec root\"}");
        return -1;
    }
    char resolved_path[PATH_MAX];
    if (path_resolve_in_root(sk->exec_cfg.root, path, resolved_path, sizeof(resolved_path)) != 0) {
        *out_result = strdup("{\"error\":\"path escapes exec root\"}");
        return -1;
    }

    /* `path` is an executable; `args` are space-separated argv. */
    char  argbuf[4096];
    char* argv[256];
    int   argc = 0;
    argv[argc++] = strdup(resolved_path);
    if (!argv[0]) {
        return -1;
    }
    if (args && args[0]) {
        strncpy(argbuf, args, sizeof(argbuf) - 1);
        argbuf[sizeof(argbuf) - 1] = 0;
        char* saveptr_arg = NULL;
        char* tok = strtok_r(argbuf, " ", &saveptr_arg);
        while (tok && argc < (int)(sizeof(argv) / sizeof(argv[0]) - 1)) {
            argv[argc++] = tok;
            tok = strtok_r(NULL, " ", &saveptr_arg);
        }
    }
    argv[argc] = NULL;

    int timeout = timeout_ms > 0 ? timeout_ms : sk->exec_cfg.timeout_ms;
    if (timeout <= 0) {
        timeout = SKILL_EXEC_DEFAULT_TIMEOUT_MS;
    }
    int max_output = sk->exec_cfg.max_output_bytes > 0 ? sk->exec_cfg.max_output_bytes
                                                       : SKILL_EXEC_DEFAULT_MAX_OUTPUT;

    /* Cross-platform env isolation: build a minimal env array (PATH + user-
     * supplied KEY=VALUE tokens) that the child passes explicitly to execve.
     * `environ` and `clearenv` are both feature-macro-gated on macOS
     * (need __DARWIN_C_FULL); `execve` is unconditionally available on
     * glibc, macOS/BSD, and other POSIX systems.  execve does not search
     * PATH, so the child resolves argv[0] to an absolute path before the
     * call. */
    char  s_env_tokens[4096];
    char* envp[64];
    int   envc = 0;
    envp[envc++] = "PATH=/usr/bin:/bin";
    if (sk->exec_cfg.env && sk->exec_cfg.env[0]) {
        memset(s_env_tokens, 0, sizeof(s_env_tokens));
        strncpy(s_env_tokens, sk->exec_cfg.env, sizeof(s_env_tokens) - 1);
        char* saveptr_env = NULL;
        char* etok = strtok_r(s_env_tokens, " ", &saveptr_env);
        while (etok && envc < 63) {
            envp[envc++] = etok;
            etok = strtok_r(NULL, " ", &saveptr_env);
        }
    }
    envp[envc] = NULL;

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        *out_result = strdup("{\"error\":\"pipe failed\"}");
        free(argv[0]);
        return -1;
    }

    int max_fd = (int)sysconf(_SC_OPEN_MAX);
    if (max_fd < 3 || max_fd > 4096) {
        max_fd = 4096;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        free(argv[0]);
        *out_result = strdup("{\"error\":\"fork failed\"}");
        return -1;
    }

    if (pid == 0) {
        close(pipefd[0]);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[1]);
        /* Close inherited file descriptors above stderr before execve (async-signal-safe). */
#if defined(__linux__) && defined(__NR_close_range)
        if (syscall(__NR_close_range, 3U, ~0U, 0U) != 0)
#endif
        {
            for (int fd = 3; fd < max_fd; fd++) {
                close(fd);
            }
        }
        if (chdir(sk->exec_cfg.root) != 0) {
            _exit(126);
        }
        if (_csilk_skill_apply_sandbox(sk->exec_cfg.sandbox_flags) != 0) {
            _exit(125);
        }
        /* execve (not execvpe) is POSIX on glibc, macOS, and BSD: it takes
         * an explicit envp array so we never need to touch `environ`/`clearenv`
         * (feature-macro-gated on macOS).  argv[0] is resolved to an absolute
         * path here so execve can find it regardless of the child's CWD. */
        char abspath[4096];
        if (argv[0][0] == '/') {
            /* Already absolute. */
            snprintf(abspath, sizeof(abspath), "%s", argv[0]);
        } else {
            /* Relative to the exec root — child is already chdir'd here.
             * Reject paths whose joined form would not fit: a silent
             * truncation here would make execve target the wrong file. */
            size_t joined = strlen(sk->exec_cfg.root) + 1 + strlen(argv[0]);
            if (joined >= sizeof(abspath)) {
                _exit(126);
            }
            snprintf(abspath, sizeof(abspath), "%s/%s", sk->exec_cfg.root, argv[0]);
        }
        execve(abspath, argv, (char* const*)envp);
        _exit(127); /* exec failed */
    }

    /* Parent.  Close the write end: a blocking read on a pipe whose write
     * end is held only by the child will see EOF once the child closes its
     * stdout.  A blocking read returns the moment any byte is available, so
     * a short-output child drains in one or two reads without a 20ms poll
     * window that previously raced and dropped the data.  The wall-clock
     * budget is still enforced: after each blocking drain we re-check
     * `waitpid(WNOHANG)` and the elapsed time, SIGKILLing the child on
     * expiry — so a silent long-running child that holds the pipe open is
     * killed at @p timeout_ms, not at end-of-output. */
    close(pipefd[1]);

    char* output = malloc((size_t)max_output + 1);
    if (!output) {
        kill(pid, SIGKILL);
        waitpid(pid, NULL, 0);
        close(pipefd[0]);
        free(argv[0]);
        *out_result = strdup("{\"error\":\"oom\"}");
        return -1;
    }

    int       total = 0;
    int       truncated = 0;
    int       timed_out = 0;
    int       elapsed_ms = 0;
    int       status = 0;
    int       done = 0;
    const int poll_ms = 20;
    while (!done) {
        /* poll() with a bounded timeout: returns immediately when data is
         * available (fast path for short-output children), or wakes at the
         * poll deadline to re-check the wall-clock budget and the child's
         * exit (fast path for silent children like `sleep`).  This fixes
         * the original blocking-read deadlock (a silent child held the
         * pipe open forever, stalling past any timeout) while avoiding
         * the 20ms poll-window race that dropped small outputs. */
        int remaining = timeout - elapsed_ms;
        if (remaining <= 0) {
            kill(pid, SIGKILL);
            int st;
            waitpid(pid, &st, 0);
            status = st;
            timed_out = 1;
            done = 1;
            break;
        }
        struct pollfd pfd = {.fd = pipefd[0], .events = POLLIN};
        int           prc = poll(&pfd, 1, remaining > poll_ms ? poll_ms : remaining);
        elapsed_ms += (remaining > poll_ms) ? poll_ms : remaining;
        if (prc < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (prc == 0) {
            /* No data within the poll window — the child may have already
             * exited, or is silent.  Check its exit; keep polling until
             * the budget runs out, then SIGKILL. */
            pid_t r = waitpid(pid, &status, WNOHANG);
            if (r == pid) {
                done = 1;
                break;
            }
            continue;
        }
        /* Data available (or EOF). */
        int n = (int)read(pipefd[0], output + total, max_output - total);
        if (n > 0) {
            total += n;
            if (total >= max_output) {
                truncated = 1;
                break;
            }
        } else if (n == 0) {
            /* EOF: child closed stdout.  The process may still be running
             * (e.g. it spawned a background child); wait for it to fully
             * exit within the budget, else SIGKILL. */
            pid_t r = waitpid(pid, &status, WNOHANG);
            if (r == pid) {
                done = 1;
                break;
            }
            while (elapsed_ms < timeout) {
                usleep((long)poll_ms * 1000);
                elapsed_ms += poll_ms;
                r = waitpid(pid, &status, WNOHANG);
                if (r == pid) {
                    done = 1;
                    break;
                }
            }
            if (!done) {
                kill(pid, SIGKILL);
                int st;
                waitpid(pid, &st, 0);
                status = st;
                timed_out = 1;
                done = 1;
            }
        } else {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
    }
    /* Drain any bytes still buffered in the pipe after the loop exits (for
     * example, when the child wrote its output and exited in the window
     * between poll() returning 0 and waitpid(WNOHANG) reaping it, which
     * happens on macOS Debug/ASAN runners where fork+exec takes ~20ms).
     * Switch pipefd[0] to O_NONBLOCK so this drain cannot block even if a
     * background grandchild inherited the write end. */
    int fl = fcntl(pipefd[0], F_GETFL, 0);
    if (fl >= 0) {
        (void)fcntl(pipefd[0], F_SETFL, fl | O_NONBLOCK);
    }
    while (total < max_output) {
        int n = (int)read(pipefd[0], output + total, max_output - total);
        if (n > 0) {
            total += n;
            if (total >= max_output) {
                truncated = 1;
                break;
            }
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    close(pipefd[0]);
    if (!done) {
        /* Truncation or read error exited the loop early; ensure the child is
         * terminated and reaped so no zombie lingers. */
        if (waitpid(pid, &status, WNOHANG) != pid) {
            kill(pid, SIGKILL);
            waitpid(pid, &status, 0);
        }
    }
    output[total] = 0;

    int exit_code;
    if (timed_out) {
        exit_code = -9;
    } else if (WIFEXITED(status)) {
        exit_code = WEXITSTATUS(status);
    } else if (WIFSIGNALED(status)) {
        exit_code = 128 + WTERMSIG(status);
    } else {
        exit_code = -1;
    }

    /* Build JSON envelope. */
    size_t osize = (size_t)total * 2 + strlen(sk->meta.name) + 64;
    char*  result = malloc(osize);
    if (!result) {
        free(output);
        free(argv[0]);
        *out_result = strdup("{\"error\":\"oom\"}");
        return -1;
    }
    char*  p = result;
    size_t rem = osize;
    rem -= (size_t)snprintf(p, rem, "{\"skill\":\"%s\",\"stdout\":\"", sk->meta.name);
    p += osize - rem;
    rem = osize - (p - result);
    for (int i = 0; i < total && rem > 2; i++) {
        char        c = output[i];
        const char* rep = NULL;
        switch (c) {
        case '"':
            rep = "\\\"";
            break;
        case '\\':
            rep = "\\\\";
            break;
        case '\n':
            rep = "\\n";
            break;
        case '\r':
            rep = "\\r";
            break;
        case '\t':
            rep = "\\t";
            break;
        default:
            break;
        }
        if (rep) {
            size_t rl = strlen(rep);
            if (rem > rl + 1) {
                memcpy(p, rep, rl);
                p += rl;
                rem -= rl;
            }
        } else {
            *p++ = c;
            rem--;
        }
    }
    snprintf(
        p, rem, "\",\"exit_code\":%d,\"truncated\":%s}", exit_code, truncated ? "true" : "false");

    free(output);
    free(argv[0]);
    *out_result = result;
    return 0;
}
