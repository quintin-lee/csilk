/**
 * @file mq_wal_async.c
 * @brief Write-Ahead Log (WAL) hashing and async group-commit helper for csilk_mq.
 * @copyright MIT License
 */

#include <errno.h>
#include <stdlib.h>
#include <unistd.h>

#include "csilk/core/log.h"
#include "csilk/core/sync.h"
#include "mq_wal_async.h"

typedef struct _csilk_wal_async_task_s {
    int                             fd;
    void*                           buf;
    size_t                          len;
    struct _csilk_wal_async_task_s* next;
} _csilk_wal_async_task_t;

struct _csilk_wal_async_s {
    csilk_mutex_t            mutex;
    csilk_cond_t             cond;
    csilk_thread_t           thread;
    _csilk_wal_async_task_t* head;
    _csilk_wal_async_task_t* tail;
    uint32_t                 batch_wait_ms;
    int                      thread_started;
    int                      shutdown;
    int                      writing;
    int                      write_error; /* Sticky: set on any write/fsync failure. */
};

static int
wal_write_all(int fd, const void* buf, size_t len)
{
    if (fd < 0 || (!buf && len > 0)) {
        return -1;
    }
    if (len == 0) {
        return 0;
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

static int
wal_fsync_fd(int fd)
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

uint32_t
_csilk_wal_fnv1a_init(void)
{
    return 2166136261U;
}

uint32_t
_csilk_wal_fnv1a_update(uint32_t hash, const void* data, size_t len)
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

static void
wal_async_thread_fn(void* arg)
{
    _csilk_wal_async_t* w = (_csilk_wal_async_t*)arg;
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

        _csilk_wal_async_task_t* batch = w->head;
        w->head = NULL;
        w->tail = NULL;
        w->writing = 1;
        csilk_mutex_unlock(&w->mutex);

        int                      sync_fds[64];
        size_t                   sync_fd_count = 0;
        int                      batch_error = 0;
        _csilk_wal_async_task_t* task = batch;

        while (task) {
            _csilk_wal_async_task_t* next = task->next;
            if (task->fd >= 0) {
                if (task->len > 0 && task->buf) {
                    if (wal_write_all(task->fd, task->buf, task->len) != 0) {
                        batch_error = -1;
                    }
                }
                bool seen = false;
                for (size_t i = 0; i < sync_fd_count; i++) {
                    if (sync_fds[i] == task->fd) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) {
                    if (sync_fd_count < sizeof(sync_fds) / sizeof(sync_fds[0])) {
                        sync_fds[sync_fd_count++] = task->fd;
                    } else {
                        /* Batch spans more distinct fds than the dedup table
                         * holds: sync this one directly rather than dropping
                         * its durability guarantee. */
                        if (wal_fsync_fd(task->fd) != 0) {
                            batch_error = -1;
                        }
                    }
                }
            }
            free(task->buf);
            free(task);
            task = next;
        }

        for (size_t i = 0; i < sync_fd_count; i++) {
            if (sync_fds[i] >= 0 && wal_fsync_fd(sync_fds[i]) != 0) {
                batch_error = -1;
            }
        }

        csilk_mutex_lock(&w->mutex);
        if (batch_error != 0 && w->write_error == 0) {
            w->write_error = -1;
            CSILK_LOG_E("MQ WAL: async write/fsync failed; subsequent flushes will report -1");
        }
        w->writing = 0;
        csilk_cond_broadcast(&w->cond);
        csilk_mutex_unlock(&w->mutex);
    }
}

_csilk_wal_async_t*
_csilk_wal_async_new(uint32_t batch_wait_ms)
{
    _csilk_wal_async_t* w = calloc(1, sizeof(_csilk_wal_async_t));
    if (!w) {
        return NULL;
    }
    csilk_mutex_init(&w->mutex);
    csilk_cond_init(&w->cond);
    w->batch_wait_ms = batch_wait_ms;
    return w;
}

void
_csilk_wal_async_free(_csilk_wal_async_t* writer)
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

    _csilk_wal_async_task_t* task = writer->head;
    while (task) {
        _csilk_wal_async_task_t* next = task->next;
        free(task->buf);
        free(task);
        task = next;
    }

    csilk_cond_destroy(&writer->cond);
    csilk_mutex_destroy(&writer->mutex);
    free(writer);
}

int
_csilk_wal_async_enqueue_fd(_csilk_wal_async_t* writer, int fd, void* frame_buf, size_t len)
{
    if (!writer || fd < 0 || (len > 0 && !frame_buf)) {
        return -1;
    }

    _csilk_wal_async_task_t* task = malloc(sizeof(_csilk_wal_async_task_t));
    if (!task) {
        return -1;
    }
    task->fd = fd;
    task->buf = frame_buf;
    task->len = len;
    task->next = NULL;

    csilk_mutex_lock(&writer->mutex);
    if (writer->shutdown) {
        csilk_mutex_unlock(&writer->mutex);
        free(task);
        return -1;
    }
    if (!writer->thread_started) {
        if (csilk_thread_create(&writer->thread, wal_async_thread_fn, writer) == 0) {
            writer->thread_started = 1;
        } else {
            /* No writer thread: write synchronously rather than queue frames
             * that nothing will drain (which would hang flush forever). */
            CSILK_LOG_W("MQ WAL: writer thread unavailable; writing frame synchronously");
            if (writer->write_error == 0 &&
                (wal_write_all(fd, frame_buf, len) != 0 || wal_fsync_fd(fd) != 0)) {
                writer->write_error = -1;
                CSILK_LOG_E("MQ WAL: synchronous write/fsync failed");
            }
            int err = writer->write_error;
            csilk_mutex_unlock(&writer->mutex);
            free(task);
            if (err != 0) {
                return -1; /* Caller retains ownership of frame_buf on failure. */
            }
            free(frame_buf);
            return 0;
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
_csilk_wal_async_flush_ex(_csilk_wal_async_t* writer)
{
    if (!writer) {
        return -1;
    }
    csilk_mutex_lock(&writer->mutex);
    while (writer->head != NULL || writer->writing) {
        csilk_cond_wait(&writer->cond, &writer->mutex);
    }
    int err = writer->write_error;
    csilk_mutex_unlock(&writer->mutex);
    return err;
}

void
_csilk_wal_async_flush(_csilk_wal_async_t* writer)
{
    (void)_csilk_wal_async_flush_ex(writer);
}
