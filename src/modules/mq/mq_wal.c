/**
 * @file mq_wal.c
 * @brief MQ Write-Ahead Log policy layer — framed persistence & recovery on
 *        top of the async WAL helper (mq_wal_async.c).
 *
 * WAL frame format: [topic_len:4][topic:N][payload_len:4][payload:M][fnv1a:4]
 * @copyright MIT License
 */

#include <stdlib.h>
#include <string.h>

#include "csilk/core/platform.h"
#include "csilk/core/sync.h"
#include "csilk/csilk.h"
#include "csilk/messaging/mq.h"
#include "mq_internal.h"
#include "mq_wal_async.h"

enum {
    MQ_WAL_FLUSH_TIMEOUT_MS = 1,
    MQ_WAL_MAX_TOPIC_LEN = 64 * 1024,          /**< 64 KB maximum topic length */
    MQ_WAL_MAX_PAYLOAD_LEN = 64 * 1024 * 1024, /**< 64 MB maximum payload length */
};

static _csilk_wal_async_t* g_mq_wal_async = NULL;
static csilk_once_t        g_mq_wal_once = CSILK_ONCE_INIT;

static void
mq_wal_cleanup(void)
{
    if (g_mq_wal_async) {
        _csilk_wal_async_free(g_mq_wal_async);
        g_mq_wal_async = NULL;
    }
}

static void
mq_wal_init_once(void)
{
    g_mq_wal_async = _csilk_wal_async_new(MQ_WAL_FLUSH_TIMEOUT_MS);
    if (g_mq_wal_async) {
        atexit(mq_wal_cleanup);
    }
}

static _csilk_wal_async_t*
mq_wal_writer(void)
{
    csilk_once(&g_mq_wal_once, mq_wal_init_once);
    return g_mq_wal_async;
}

CSILK_INTERNAL uint32_t
mq_wal_checksum(const char* topic, uint32_t topic_len, const void* payload, uint32_t payload_len)
{
    uint32_t hash = _csilk_wal_fnv1a_init();
    hash = _csilk_wal_fnv1a_update(hash, topic, topic_len);
    hash = _csilk_wal_fnv1a_update(hash, payload, payload_len);
    return hash;
}

CSILK_INTERNAL int
_mq_wal_flush(void)
{
    _csilk_wal_async_t* writer = mq_wal_writer();
    if (!writer) {
        return -1;
    }
    return _csilk_wal_async_flush_ex(writer);
}

CSILK_INTERNAL int
_mq_append_wal(csilk_mq_t* mq, const char* topic, const void* payload, size_t len)
{
    if (!mq || !topic) {
        return 0;
    }

    csilk_mutex_lock(&mq->wal_mutex);
    if (mq->wal_fd < 0) {
        csilk_mutex_unlock(&mq->wal_mutex);
        return 0;
    }

    size_t tlen_sz = strlen(topic);
    if (tlen_sz == 0 || tlen_sz > MQ_WAL_MAX_TOPIC_LEN || len > MQ_WAL_MAX_PAYLOAD_LEN) {
        csilk_mutex_unlock(&mq->wal_mutex);
        return -1;
    }

    uint32_t topic_len = (uint32_t)tlen_sz;
    uint32_t payload_len = (payload && len > 0) ? (uint32_t)len : 0U;
    uint32_t checksum = mq_wal_checksum(topic, topic_len, payload, payload_len);

    size_t   frame_len = 4U + (size_t)topic_len + 4U + (size_t)payload_len + 4U;
    uint8_t* frame = malloc(frame_len);
    if (!frame) {
        csilk_mutex_unlock(&mq->wal_mutex);
        return -1;
    }

    uint8_t* p = frame;
    memcpy(p, &topic_len, 4);
    p += 4;
    memcpy(p, topic, topic_len);
    p += topic_len;
    memcpy(p, &payload_len, 4);
    p += 4;
    if (payload_len > 0) {
        memcpy(p, payload, payload_len);
        p += payload_len;
    }
    memcpy(p, &checksum, 4);

    int rc = _csilk_wal_async_enqueue_fd(mq_wal_writer(), mq->wal_fd, frame, frame_len);
    if (rc != 0) {
        free(frame);
    }
    csilk_mutex_unlock(&mq->wal_mutex);
    return rc;
}

CSILK_INTERNAL int
_mq_recovery(csilk_mq_t* mq)
{
    if (!mq || mq->wal_fd < 0) {
        return 0;
    }

    if (_mq_wal_flush() != 0) {
        CSILK_LOG_W("MQ: WAL flush reported a write/sync failure before recovery; "
                    "WAL contents may be incomplete");
    }

    CSILK_LOG_I("MQ: Starting WAL recovery from path '%s'",
                mq->wal_path ? mq->wal_path : "unknown");

    uint64_t offset = 0;
    size_t   recovered_count = 0;

    while (1) {
        uint32_t      topic_len = 0;
        uint32_t      payload_len = 0;
        uint32_t      checksum = 0;
        csilk_io_fs_t read_req;
        int           nread;

        csilk_io_buf_t buf = csilk_io_buf_init((char*)&topic_len, 4);
        nread = csilk_io_fs_read(mq->loop, &read_req, mq->wal_fd, &buf, 1, offset, NULL);
        csilk_io_fs_req_cleanup(&read_req);
        if (nread < 4) {
            if (nread > 0) {
                CSILK_LOG_W("MQ: WAL recovery stopped at offset %zu: truncated topic_len",
                            (size_t)offset);
            }
            break;
        }
        offset += 4;

        if (topic_len == 0 || topic_len > MQ_WAL_MAX_TOPIC_LEN) {
            CSILK_LOG_W("MQ: WAL recovery stopped at offset %zu: invalid topic_len %u",
                        (size_t)offset - 4,
                        topic_len);
            break;
        }

        char* topic = malloc(topic_len + 1);
        if (!topic) {
            CSILK_LOG_E("MQ: WAL recovery memory allocation failed for topic at offset %zu",
                        (size_t)offset);
            break;
        }
        buf = csilk_io_buf_init(topic, topic_len);
        nread = csilk_io_fs_read(mq->loop, &read_req, mq->wal_fd, &buf, 1, offset, NULL);
        csilk_io_fs_req_cleanup(&read_req);
        if (nread < (int)topic_len) {
            CSILK_LOG_W("MQ: WAL recovery stopped at offset %zu: truncated topic bytes",
                        (size_t)offset);
            free(topic);
            break;
        }
        topic[topic_len] = '\0';
        offset += topic_len;

        buf = csilk_io_buf_init((char*)&payload_len, 4);
        nread = csilk_io_fs_read(mq->loop, &read_req, mq->wal_fd, &buf, 1, offset, NULL);
        csilk_io_fs_req_cleanup(&read_req);
        if (nread < 4) {
            CSILK_LOG_W("MQ: WAL recovery stopped at offset %zu: truncated payload_len",
                        (size_t)offset);
            free(topic);
            break;
        }
        offset += 4;

        if (payload_len > MQ_WAL_MAX_PAYLOAD_LEN) {
            CSILK_LOG_W("MQ: WAL recovery stopped at offset %zu: payload_len %u exceeds limit",
                        (size_t)offset - 4,
                        payload_len);
            free(topic);
            break;
        }

        void* payload = NULL;
        if (payload_len > 0) {
            payload = malloc(payload_len);
            if (!payload) {
                CSILK_LOG_E("MQ: WAL recovery memory allocation failed for payload at offset %zu",
                            (size_t)offset);
                free(topic);
                break;
            }
            buf = csilk_io_buf_init(payload, payload_len);
            nread = csilk_io_fs_read(mq->loop, &read_req, mq->wal_fd, &buf, 1, offset, NULL);
            csilk_io_fs_req_cleanup(&read_req);
            if (nread < (int)payload_len) {
                CSILK_LOG_W("MQ: WAL recovery stopped at offset %zu: truncated payload bytes",
                            (size_t)offset);
                free(topic);
                free(payload);
                break;
            }
            offset += payload_len;
        }

        buf = csilk_io_buf_init((char*)&checksum, 4);
        nread = csilk_io_fs_read(mq->loop, &read_req, mq->wal_fd, &buf, 1, offset, NULL);
        csilk_io_fs_req_cleanup(&read_req);
        if (nread < 4) {
            CSILK_LOG_W("MQ: WAL recovery stopped at offset %zu: truncated checksum",
                        (size_t)offset);
            free(topic);
            free(payload);
            break;
        }
        offset += 4;

        uint32_t calc_checksum = mq_wal_checksum(topic, topic_len, payload, payload_len);
        if (calc_checksum == checksum) {
            CSILK_LOG_D(
                "MQ: WAL recovering valid frame. Topic: '%s', Length: %u", topic, payload_len);
            _mq_enqueue(mq, topic, payload, payload_len);
            recovered_count++;
        } else {
            CSILK_LOG_W("MQ: WAL recovery checksum mismatch at offset %zu: calculated "
                        "0x%08x, stored 0x%08x. Stopping recovery.",
                        (size_t)(offset - 4),
                        calc_checksum,
                        checksum);
            free(topic);
            free(payload);
            break;
        }

        free(topic);
        free(payload);
    }

    CSILK_LOG_I("MQ: WAL recovery finished. Total recovered messages: %zu", recovered_count);
    return 0;
}

int
csilk_mq_set_persistence(csilk_mq_t* mq, const char* wal_path)
{
    if (!mq || !wal_path) {
        CSILK_LOG_E("MQ: Set persistence failed: invalid arguments");
        return -1;
    }

    CSILK_LOG_I("MQ: Enabling WAL persistence at path '%s'", wal_path);

    csilk_mutex_lock(&mq->wal_mutex);

    if (_mq_wal_flush() != 0) {
        CSILK_LOG_E("MQ: Cannot switch WAL persistence: flushing the current WAL failed");
        csilk_mutex_unlock(&mq->wal_mutex);
        return -1;
    }

    if (mq->wal_fd >= 0) {
        CSILK_LOG_I("MQ: Closing active WAL file descriptor: %d", mq->wal_fd);
        csilk_io_fs_t close_req;
        csilk_io_fs_close(mq->loop, &close_req, mq->wal_fd, NULL);
        csilk_io_fs_req_cleanup(&close_req);
        mq->wal_fd = -1;
    }
    if (mq->wal_path) {
        free(mq->wal_path);
        mq->wal_path = NULL;
    }

    csilk_io_fs_t open_req;
    int           fd = csilk_io_fs_open(
        mq->loop, &open_req, wal_path, O_CREAT | O_RDWR | O_APPEND | CSILK_O_BINARY, 0644, NULL);
    csilk_io_fs_req_cleanup(&open_req);

    if (fd < 0) {
        CSILK_LOG_E("MQ: Failed to open WAL file '%s' (error: %d)", wal_path, fd);
        csilk_mutex_unlock(&mq->wal_mutex);
        return fd;
    }

    mq->wal_fd = fd;
    mq->wal_path = strdup(wal_path);

    CSILK_LOG_D("MQ: WAL file opened successfully (fd: %d). Starting replay...", fd);
    _mq_recovery(mq);

    csilk_mutex_unlock(&mq->wal_mutex);

    return 0;
}
