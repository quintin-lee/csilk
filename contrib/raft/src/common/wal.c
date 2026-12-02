/**
 * @file wal.c
 * @brief Single shared Write-Ahead Log (WAL) durability, framing, scan, and
 *        async group-commit primitive for csilk modules (MQ, Raft, Workflow).
 * @copyright MIT License
 */

#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include "csilk/core/sync.h"
#include "common/wal.h"

typedef struct _csilk_raft_wal_async_task_s {
    int                                  fd;
    char*                                path;
    void*                                buf;
    size_t                               len;
    struct _csilk_raft_wal_async_task_s* next;
} _csilk_raft_wal_async_task_t;

struct _csilk_raft_wal_async_s {
    csilk_mutex_t                 mutex;
    csilk_cond_t                  cond;
    csilk_thread_t                thread;
    _csilk_raft_wal_async_task_t* head;
    _csilk_raft_wal_async_task_t* tail;
    uint32_t                      batch_wait_ms;
    int                           thread_started;
    int                           shutdown;
    int                           writing;
};

static uint32_t     s_crc32_table[256];
static csilk_once_t s_crc32_once = CSILK_ONCE_INIT;

static void
wal_crc32_init_table(void)
{
    for (uint32_t i = 0; i < 256U; i++) {
        uint32_t c = i;
        for (int bit = 0; bit < 8; bit++) {
            if (c & 1U) {
                c = 0xEDB88320U ^ (c >> 1U);
            } else {
                c >>= 1U;
            }
        }
        s_crc32_table[i] = c;
    }
}

uint32_t
_csilk_raft_wal_crc32(uint32_t crc, const void* data, size_t len)
{
    csilk_once(&s_crc32_once, wal_crc32_init_table);

    const uint8_t* p = (const uint8_t*)data;
    if (!p || len == 0) {
        return crc;
    }

    uint32_t c = crc ^ 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        c = s_crc32_table[(c ^ p[i]) & 0xFFU] ^ (c >> 8U);
    }
    return c ^ 0xFFFFFFFFU;
}

uint32_t
_csilk_raft_wal_fnv1a_init(void)
{
    return 2166136261U;
}

uint32_t
_csilk_raft_wal_fnv1a_update(uint32_t hash, const void* data, size_t len)
{
    const uint8_t* p = (const uint8_t*)data;
    if (!p || len == 0) {
        return hash;
    }
    for (size_t i = 0; i < len; i++) {
        hash ^= p[i];
        hash *= 16777619U;
    }
    return hash;
}

int
_csilk_raft_wal_write_all(int fd, const void* buf, size_t len)
{
    if (fd < 0) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }
    if (!buf) {
        return -1;
    }

    const uint8_t* p = (const uint8_t*)buf;
    size_t         written = 0;
    while (written < len) {
        ssize_t n = write(fd, p + written, len - written);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        written += (size_t)n;
    }
    return 0;
}

int
_csilk_raft_wal_writev_all(int fd, const struct iovec* iov, int iovcnt)
{
    if (fd < 0 || !iov || iovcnt <= 0) {
        return -1;
    }

    size_t total = 0;
    for (int i = 0; i < iovcnt; i++) {
        total += iov[i].iov_len;
    }
    if (total == 0) {
        return 0;
    }

    struct iovec  copy[8];
    struct iovec* v = copy;
    if (iovcnt > 8) {
        v = malloc(sizeof(struct iovec) * (size_t)iovcnt);
        if (!v) {
            return -1;
        }
    }
    memcpy(v, iov, sizeof(struct iovec) * (size_t)iovcnt);

    int           cur_cnt = iovcnt;
    struct iovec* cur_iov = v;

    while (cur_cnt > 0) {
        ssize_t n = writev(fd, cur_iov, cur_cnt);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (v != copy) {
                free(v);
            }
            return -1;
        }
        if (n == 0) {
            if (v != copy) {
                free(v);
            }
            return -1;
        }

        size_t rem = (size_t)n;
        while (cur_cnt > 0 && rem >= cur_iov->iov_len) {
            rem -= cur_iov->iov_len;
            cur_iov++;
            cur_cnt--;
        }
        if (cur_cnt > 0 && rem > 0) {
            cur_iov->iov_base = (char*)cur_iov->iov_base + rem;
            cur_iov->iov_len -= rem;
        }
    }

    if (v != copy) {
        free(v);
    }
    return 0;
}

int
_csilk_raft_wal_read_all(int fd, void* buf, size_t len)
{
    if (fd < 0) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }
    if (!buf) {
        return -1;
    }

    uint8_t* p = (uint8_t*)buf;
    size_t   total = 0;
    while (total < len) {
        ssize_t n = read(fd, p + total, len - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return (total == 0) ? 1 : -1;
        }
        total += (size_t)n;
    }
    return 0;
}

int
_csilk_raft_wal_fsync_fd(int fd)
{
    if (fd < 0) {
        return -1;
    }
    int rc;
    do {
#ifdef __APPLE__
        rc = fsync(fd);
#else
        rc = fdatasync(fd);
#endif
    } while (rc < 0 && errno == EINTR);
    return rc == 0 ? 0 : -1;
}

int
_csilk_raft_wal_fsync_dir(const char* file_path)
{
    if (!file_path) {
        return -1;
    }
    char* copy = strdup(file_path);
    if (!copy) {
        return -1;
    }
    const char* dir = dirname(copy);
    int         dfd = open(dir, O_RDONLY);
    int         rc = 0;
    if (dfd >= 0) {
        while (fsync(dfd) < 0 && errno == EINTR) {
        }
        close(dfd);
    } else {
        rc = -1;
    }
    free(copy);
    return rc;
}

int
_csilk_raft_wal_mkdir_p(const char* dir)
{
    if (!dir || dir[0] == '\0') {
        return -1;
    }

    char* tmp = strdup(dir);
    if (!tmp) {
        return -1;
    }

    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') {
        tmp[--len] = '\0';
    }

    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) < 0 && errno != EEXIST) {
                free(tmp);
                return -1;
            }
            *p = '/';
        }
    }

    if (mkdir(tmp, 0755) < 0 && errno != EEXIST) {
        free(tmp);
        return -1;
    }

    free(tmp);
    return 0;
}

int
_csilk_raft_wal_write_atomic(const char* path, const void* data, size_t len)
{
    if (!path || (!data && len > 0)) {
        return -1;
    }

    size_t tmp_cap = strlen(path) + 16U;
    char*  tmp_path = malloc(tmp_cap);
    if (!tmp_path) {
        return -1;
    }
    snprintf(tmp_path, tmp_cap, "%s.tmp", path);

    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) {
        free(tmp_path);
        return -1;
    }

    if (_csilk_raft_wal_write_all(fd, data, len) != 0) {
        close(fd);
        unlink(tmp_path);
        free(tmp_path);
        return -1;
    }

    if (fsync(fd) != 0) {
        close(fd);
        unlink(tmp_path);
        free(tmp_path);
        return -1;
    }

    if (close(fd) != 0) {
        unlink(tmp_path);
        free(tmp_path);
        return -1;
    }

    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        free(tmp_path);
        return -1;
    }

    (void)_csilk_raft_wal_fsync_dir(path);
    free(tmp_path);
    return 0;
}

uint64_t
_csilk_raft_wal_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

/* ── Synchronous / io_uring WAL handle ──────────────────────────────────── */

void
_csilk_raft_wal_handle_init(_csilk_raft_wal_t*            wal,
                            _csilk_raft_wal_sync_policy_t sync_policy,
                            size_t                        sync_batch_size,
                            uint32_t                      sync_interval_ms)
{
    if (!wal) {
        return;
    }
    memset(wal, 0, sizeof(*wal));
    wal->fd = -1;
    wal->sync_policy = sync_policy;
    wal->sync_batch_size = sync_batch_size > 0 ? sync_batch_size : 16U;
    wal->sync_interval_ms = sync_interval_ms > 0 ? sync_interval_ms : 100U;
    wal->last_sync_ms = _csilk_raft_wal_now_ms();
}

int
_csilk_raft_wal_open(_csilk_raft_wal_t* wal, const char* path, int use_uring)
{
    if (!wal || !path || path[0] == '\0') {
        return -1;
    }
    int fd = open(path, O_RDWR | O_CREAT, 0644);
    if (fd < 0) {
        return -1;
    }
    wal->fd = fd;
    wal->file_size = 0;
    wal->pending_sync_entries = 0;
    if (use_uring && !wal->ring) {
        wal->ring = csilk_wal_ring_create(128);
    }
    return 0;
}

void
_csilk_raft_wal_close(_csilk_raft_wal_t* wal)
{
    if (!wal) {
        return;
    }
    if (wal->ring) {
        csilk_wal_ring_destroy(wal->ring);
        wal->ring = NULL;
    }
    if (wal->fd >= 0) {
        close(wal->fd);
        wal->fd = -1;
    }
}

int
_csilk_raft_wal_append_iov_fd(
    csilk_wal_ring_t* ring, int fd, off_t offset, const struct iovec* iov, int iovcnt)
{
    if (fd < 0 || !iov || iovcnt <= 0) {
        return -1;
    }
    if (ring) {
        if (csilk_wal_ring_submit_writev(ring, fd, iov, iovcnt, offset) != 0) {
            return -1;
        }
        return (csilk_wal_ring_flush(ring, 1) >= 0) ? 0 : -1;
    }
    if (offset >= 0 && lseek(fd, offset, SEEK_SET) < 0) {
        return -1;
    }
    return _csilk_raft_wal_writev_all(fd, iov, iovcnt);
}

int
_csilk_raft_wal_append_iov(_csilk_raft_wal_t*  wal,
                           const struct iovec* iov,
                           int                 iovcnt,
                           size_t              total_bytes,
                           uint64_t*           out_offset)
{
    if (!wal || wal->fd < 0 || !iov || iovcnt <= 0) {
        return -1;
    }
    uint64_t off = wal->file_size;
    if (_csilk_raft_wal_append_iov_fd(wal->ring, wal->fd, (off_t)off, iov, iovcnt) != 0) {
        (void)ftruncate(wal->fd, (off_t)off);
        (void)lseek(wal->fd, (off_t)off, SEEK_SET);
        return -1;
    }
    wal->file_size = off + (uint64_t)total_bytes;
    wal->pending_sync_entries++;
    if (out_offset) {
        *out_offset = off;
    }
    return 0;
}

int
_csilk_raft_wal_sync(_csilk_raft_wal_t* wal)
{
    if (!wal) {
        return -1;
    }
    if (wal->fd < 0) {
        wal->pending_sync_entries = 0;
        return 0;
    }
    if (wal->pending_sync_entries == 0) {
        return 0;
    }
    if (wal->ring) {
        if (csilk_wal_ring_submit_fsync(wal->ring, wal->fd, 1) != 0 ||
            csilk_wal_ring_flush(wal->ring, 1) < 0) {
            return -1;
        }
    } else {
        if (_csilk_raft_wal_fsync_fd(wal->fd) != 0) {
            return -1;
        }
    }
    wal->sync_count++;
    wal->pending_sync_entries = 0;
    wal->last_sync_ms = _csilk_raft_wal_now_ms();
    return 0;
}

int
_csilk_raft_wal_maybe_sync(_csilk_raft_wal_t* wal, uint64_t now_ms)
{
    if (!wal || wal->fd < 0 || wal->pending_sync_entries == 0) {
        return 0;
    }

    int need_sync = 0;
    switch (wal->sync_policy) {
    case _CSILK_RAFT_WAL_SYNC_ALWAYS:
        need_sync = 1;
        break;
    case _CSILK_RAFT_WAL_SYNC_BATCH:
        if (wal->pending_sync_entries >= wal->sync_batch_size) {
            need_sync = 1;
        }
        break;
    case _CSILK_RAFT_WAL_SYNC_INTERVAL_MS: {
        uint64_t now = (now_ms > 0) ? now_ms : _csilk_raft_wal_now_ms();
        if (now >= wal->last_sync_ms &&
            (now - wal->last_sync_ms) >= (uint64_t)wal->sync_interval_ms) {
            need_sync = 1;
        }
        break;
    }
    default:
        need_sync = 1;
        break;
    }

    if (need_sync) {
        return _csilk_raft_wal_sync(wal);
    }
    return 0;
}

int
_csilk_raft_wal_truncate(_csilk_raft_wal_t* wal, uint64_t new_size)
{
    if (!wal) {
        return -1;
    }
    if (wal->fd < 0) {
        wal->file_size = new_size;
        wal->pending_sync_entries = 0;
        return 0;
    }
    if (ftruncate(wal->fd, (off_t)new_size) != 0) {
        return -1;
    }
    if (lseek(wal->fd, (off_t)new_size, SEEK_SET) < 0) {
        return -1;
    }
    if (_csilk_raft_wal_fsync_fd(wal->fd) != 0) {
        return -1;
    }
    wal->file_size = new_size;
    wal->pending_sync_entries = 0;
    wal->sync_count++;
    return 0;
}

int
_csilk_raft_wal_scan_fd(int                       fd,
                        uint64_t*                 out_valid_offset,
                        int*                      out_need_truncate,
                        _csilk_raft_wal_scan_cb_t cb,
                        void*                     ctx)
{
    if (fd < 0 || !cb) {
        return -1;
    }
    if (lseek(fd, 0, SEEK_SET) < 0) {
        return -1;
    }

    uint64_t offset = 0;
    int      need_truncate = 0;

    for (;;) {
        uint64_t next_offset = offset;
        int      rc = cb(fd, offset, &next_offset, ctx);
        if (rc == 1) {
            break; /* clean EOF */
        }
        if (rc == -1) {
            need_truncate = 1;
            break;
        }
        if (rc < -1) {
            return -1;
        }
        offset = next_offset;
    }

    if (out_valid_offset) {
        *out_valid_offset = offset;
    }
    if (out_need_truncate) {
        *out_need_truncate = need_truncate;
    }
    return 0;
}

int
_csilk_raft_wal_scan_path(const char* path, _csilk_raft_wal_scan_cb_t cb, void* ctx)
{
    if (!path || !cb) {
        return -1;
    }
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }
    int rc = _csilk_raft_wal_scan_fd(fd, NULL, NULL, cb, ctx);
    close(fd);
    return rc;
}

/* ── Shared async group-commit WAL writer ───────────────────────────────── */

static void
wal_async_thread_fn(void* arg)
{
    _csilk_raft_wal_async_t* w = (_csilk_raft_wal_async_t*)arg;
    while (1) {
        csilk_mutex_lock(&w->mutex);
        while (w->head == NULL && !w->shutdown) {
            if (w->batch_wait_ms > 0) {
                (void)csilk_cond_timedwait(
                    &w->cond, &w->mutex, (uint64_t)w->batch_wait_ms * 1000000ULL);
            } else {
                csilk_cond_wait(&w->cond, &w->mutex);
            }
        }
        if (w->shutdown && w->head == NULL) {
            csilk_mutex_unlock(&w->mutex);
            break;
        }

        _csilk_raft_wal_async_task_t* batch = w->head;
        w->head = NULL;
        w->tail = NULL;
        w->writing = 1;
        csilk_mutex_unlock(&w->mutex);

        int                           sync_fds[64];
        size_t                        sync_fd_count = 0;
        _csilk_raft_wal_async_task_t* task = batch;

        while (task) {
            _csilk_raft_wal_async_task_t* next = task->next;

            if (task->path) {
                int fd = open(task->path, O_WRONLY | O_APPEND | O_CREAT, 0644);
                if (fd >= 0) {
                    if (task->len > 0 && task->buf) {
                        (void)_csilk_raft_wal_write_all(fd, task->buf, task->len);
                    }
                    (void)_csilk_raft_wal_fsync_fd(fd);
                    close(fd);
                }
            } else if (task->fd >= 0) {
                if (task->len > 0 && task->buf) {
                    (void)_csilk_raft_wal_write_all(task->fd, task->buf, task->len);
                }
                bool seen = false;
                for (size_t i = 0; i < sync_fd_count; i++) {
                    if (sync_fds[i] == task->fd) {
                        seen = true;
                        break;
                    }
                }
                if (!seen && sync_fd_count < sizeof(sync_fds) / sizeof(sync_fds[0])) {
                    sync_fds[sync_fd_count++] = task->fd;
                }
            }

            free(task->path);
            free(task->buf);
            free(task);
            task = next;
        }

        for (size_t i = 0; i < sync_fd_count; i++) {
            if (sync_fds[i] >= 0) {
                (void)_csilk_raft_wal_fsync_fd(sync_fds[i]);
            }
        }

        csilk_mutex_lock(&w->mutex);
        w->writing = 0;
        csilk_cond_broadcast(&w->cond);
        csilk_mutex_unlock(&w->mutex);
    }
}

_csilk_raft_wal_async_t*
_csilk_raft_wal_async_new(uint32_t batch_wait_ms)
{
    _csilk_raft_wal_async_t* w = calloc(1, sizeof(_csilk_raft_wal_async_t));
    if (!w) {
        return NULL;
    }
    csilk_mutex_init(&w->mutex);
    csilk_cond_init(&w->cond);
    w->batch_wait_ms = batch_wait_ms;
    return w;
}

void
_csilk_raft_wal_async_free(_csilk_raft_wal_async_t* writer)
{
    if (!writer) {
        return;
    }

    csilk_mutex_lock(&writer->mutex);
    writer->shutdown = 1;
    int started = writer->thread_started;
    csilk_cond_signal(&writer->cond);
    csilk_mutex_unlock(&writer->mutex);

    if (started) {
        csilk_thread_join(&writer->thread);
    }

    _csilk_raft_wal_async_task_t* task = writer->head;
    while (task) {
        _csilk_raft_wal_async_task_t* next = task->next;
        free(task->path);
        free(task->buf);
        free(task);
        task = next;
    }

    csilk_cond_destroy(&writer->cond);
    csilk_mutex_destroy(&writer->mutex);
    free(writer);
}

static int
wal_async_enqueue_common(
    _csilk_raft_wal_async_t* writer, int fd, const char* path, void* frame_buf, size_t len)
{
    if (!writer || (!path && fd < 0) || (len > 0 && !frame_buf)) {
        return -1;
    }

    _csilk_raft_wal_async_task_t* task = malloc(sizeof(_csilk_raft_wal_async_task_t));
    if (!task) {
        return -1;
    }
    task->fd = fd;
    task->path = path ? strdup(path) : NULL;
    if (path && !task->path) {
        free(task);
        return -1;
    }
    task->buf = frame_buf;
    task->len = len;
    task->next = NULL;

    csilk_mutex_lock(&writer->mutex);
    if (writer->shutdown) {
        csilk_mutex_unlock(&writer->mutex);
        free(task->path);
        free(task);
        return -1;
    }
    if (!writer->thread_started) {
        if (csilk_thread_create(&writer->thread, wal_async_thread_fn, writer) == 0) {
            writer->thread_started = 1;
        }
    }
    if (writer->tail) {
        writer->tail->next = task;
        writer->tail = task;
    } else {
        writer->head = task;
        writer->tail = task;
    }
    csilk_cond_signal(&writer->cond);
    csilk_mutex_unlock(&writer->mutex);
    return 0;
}

int
_csilk_raft_wal_async_enqueue_fd(_csilk_raft_wal_async_t* writer,
                                 int                      fd,
                                 void*                    frame_buf,
                                 size_t                   len)
{
    return wal_async_enqueue_common(writer, fd, NULL, frame_buf, len);
}

int
_csilk_raft_wal_async_enqueue_path(_csilk_raft_wal_async_t* writer,
                                   const char*              path,
                                   void*                    frame_buf,
                                   size_t                   len)
{
    return wal_async_enqueue_common(writer, -1, path, frame_buf, len);
}

void
_csilk_raft_wal_async_flush(_csilk_raft_wal_async_t* writer)
{
    if (!writer) {
        return;
    }
    csilk_mutex_lock(&writer->mutex);
    while (writer->head != NULL || writer->writing) {
        csilk_cond_wait(&writer->cond, &writer->mutex);
    }
    csilk_mutex_unlock(&writer->mutex);
}
