/**
 * @file server_spa.c
 * @brief Single Page Application (SPA) fallback handler and index cache.
 *
 * Extracted from server_lifecycle.c to isolate static-index validation,
 * pre-reading, and async fallback serving from core server lifecycle.
 * @copyright MIT License
 */

#include <errno.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "csilk/core/platform.h"

#include "csilk/core/sync.h"
#include "internal/ctx_internal.h"
#include "internal/internal.h"
#include "internal/srv_internal.h"
#include "internal/srv_impl.h"

/** @brief Maximum size of pre-read SPA index.html cached in memory (4 MiB). */
enum { CSILK_SPA_MAX_CACHE_BYTES = 4 * 1024 * 1024 };

/** @brief Async threadpool payload for SPA index.html cache-miss fallback. */
typedef struct {
    csilk_async_token_t token;
    char                doc_root[CSILK_PATH_MAX];
    bool                allow_sendfile;
    int                 status_code;
    int                 fd;
    size_t              total_size;
    char*               body;
    size_t              body_len;
} spa_work_data_t;

static bool
spa_path_is_safe(const char* path)
{
    if (!path || path[0] == '\0') {
        return false;
    }
    for (const char* p = path; *p != '\0'; p++) {
        if ((unsigned char)*p < 0x20) {
            return false;
        }
        if (p[0] == '.' && p[1] == '.') {
            char prev = (p == path) ? '/' : *(p - 1);
            char next = *(p + 2);
            bool prev_sep = (prev == '/' || prev == '\\');
            bool next_sep = (next == '/' || next == '\\' || next == '\0');
            if (prev_sep && next_sep) {
                return false;
            }
        }
    }
    return true;
}

static int
spa_read_fd_all(int fd, size_t size, char** out_buf, size_t* out_len)
{
    *out_buf = NULL;
    *out_len = 0;
    if (size == 0) {
        return -1;
    }
    char* buf = malloc(size);
    if (!buf) {
        return -1;
    }
    size_t total = 0;
    while (total < size) {
        int64_t n = csilk_read_fd(fd, buf + total, size - total);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            free(buf);
            return -1;
        }
        if (n == 0) {
            break;
        }
        total += (size_t)n;
    }
    if (total == 0) {
        free(buf);
        return -1;
    }
    *out_buf = buf;
    *out_len = total;
    return 0;
}

CSILK_INTERNAL int
_csilk_spa_read_index_file(const char* doc_root, char** out_buf, size_t* out_len)
{
    *out_buf = NULL;
    *out_len = 0;
    if (!spa_path_is_safe(doc_root)) {
        return -1;
    }
    char path[CSILK_PATH_MAX];
    int  n = snprintf(path, sizeof(path), "%s/index.html", doc_root);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        return -1;
    }
    int fd = csilk_open_fd(path, O_RDONLY | CSILK_O_BINARY, 0);
    if (fd < 0) {
        return -1;
    }
    csilk_stat_t st;
    if (csilk_fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (size_t)st.st_size > CSILK_SPA_MAX_CACHE_BYTES) {
        csilk_close_fd(fd);
        return -1;
    }
    int rc = spa_read_fd_all(fd, (size_t)st.st_size, out_buf, out_len);
    csilk_close_fd(fd);
    return rc;
}

static void
spa_work_cb(csilk_io_work_t* req)
{
    spa_work_data_t* data = (spa_work_data_t*)req->data;
    if (!data) {
        return;
    }
    data->status_code = CSILK_STATUS_NOT_FOUND;

    char path[CSILK_PATH_MAX];
    int  n = snprintf(path, sizeof(path), "%s/index.html", data->doc_root);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        return;
    }

    int fd = csilk_open_fd(path, O_RDONLY | CSILK_O_BINARY, 0);
    if (fd < 0) {
        return;
    }

    csilk_stat_t st;
    if (csilk_fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) {
        csilk_close_fd(fd);
        return;
    }

    if (data->allow_sendfile) {
        data->fd = fd;
        data->total_size = (size_t)st.st_size;
        data->status_code = CSILK_STATUS_OK;
        return;
    }

    if ((size_t)st.st_size > CSILK_SPA_MAX_CACHE_BYTES) {
        csilk_close_fd(fd);
        return;
    }
    if (spa_read_fd_all(fd, (size_t)st.st_size, &data->body, &data->body_len) == 0) {
        data->status_code = CSILK_STATUS_OK;
    }
    csilk_close_fd(fd);
}

static void
spa_after_work_cb(csilk_io_work_t* req, int status)
{
    spa_work_data_t* data = (spa_work_data_t*)req->data;
    if (!data) {
        return;
    }
    csilk_async_token_t token = data->token;
    csilk_ctx_t*        c = token.ctx;
    req->data = c;

    bool valid = (status >= 0) && csilk_async_token_validate(&token) &&
                 !atomic_load_explicit(&c->stream_closed, memory_order_acquire);
    if (!valid) {
        if (data->fd >= 0) {
            csilk_close_fd(data->fd);
        }
        free(data->body);
        free(data);
        csilk_ctx_release_async(&token);
        return;
    }

    if (data->status_code == CSILK_STATUS_OK) {
        if (data->fd >= 0) {
            csilk_ctx_set_header(c, "Content-Type", "text/html");
            csilk_status(c, CSILK_STATUS_OK);
            csilk_ctx_set_file_response(c, data->fd, 0, data->total_size);
            data->fd = -1;
        } else if (data->body) {
            csilk_ctx_set_header(c, "Content-Type", "text/html");
            csilk_status(c, CSILK_STATUS_OK);
            csilk_ctx_set_response_body_ex(c, data->body, data->body_len, CSILK_OWN_HEAP);
            data->body = NULL;
        } else {
            csilk_string(c, CSILK_STATUS_NOT_FOUND, "Not Found");
        }
    } else {
        if (data->fd >= 0) {
            csilk_close_fd(data->fd);
            data->fd = -1;
        }
        free(data->body);
        data->body = NULL;
        csilk_string(c, CSILK_STATUS_NOT_FOUND, "Not Found");
    }

    _csilk_send_response(c);
    free(data);
    csilk_ctx_release_async(&token);
}

/** @brief Built-in SPA (Single Page Application) fallback handler. */
static void
spa_fallback_handler(csilk_ctx_t* c)
{
    const char* method = csilk_ctx_get_method(c);
    if (!method || strcmp(method, "GET") != 0) {
        csilk_string(c, CSILK_STATUS_NOT_FOUND, "Not Found");
        return;
    }
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    csilk_server_t* server =
        (client && client->server) ? client->server : (csilk_server_t*)c->server;
    if (!server) {
        csilk_string(c, CSILK_STATUS_NOT_FOUND, "Not Found");
        return;
    }

    char doc_root_copy[CSILK_PATH_MAX];
    csilk_mutex_lock(&server->config_mutex);
    if (server->spa_index_buf && server->spa_index_len > 0) {
        size_t            len = server->spa_index_len;
        csilk_ownership_t ownership = c->arena ? CSILK_OWN_ARENA : CSILK_OWN_HEAP;
        char*             body = c->arena ? csilk_arena_alloc(c->arena, len) : malloc(len);
        if (body) {
            memcpy(body, server->spa_index_buf, len);
        }
        csilk_mutex_unlock(&server->config_mutex);
        if (!body) {
            csilk_string(c, CSILK_STATUS_INTERNAL_SERVER_ERROR, "");
            return;
        }
        csilk_response_body_release(c);
        c->response.body = body;
        c->response.body_len = len;
        c->response.body_capacity = 0;
        c->response.body_ownership = ownership;
        csilk_ctx_set_header(c, "Content-Type", "text/html");
        csilk_status(c, CSILK_STATUS_OK);
        return;
    }
    if (!server->spa_doc_root || !spa_path_is_safe(server->spa_doc_root)) {
        csilk_mutex_unlock(&server->config_mutex);
        csilk_string(c, CSILK_STATUS_NOT_FOUND, "Not Found");
        return;
    }
    int rn = snprintf(doc_root_copy, sizeof(doc_root_copy), "%s", server->spa_doc_root);
    csilk_mutex_unlock(&server->config_mutex);
    if (rn < 0 || (size_t)rn >= sizeof(doc_root_copy)) {
        csilk_string(c, CSILK_STATUS_NOT_FOUND, "Not Found");
        return;
    }

    csilk_io_loop_t* loop = _csilk_ctx_loop(c);
    if (!loop) {
        csilk_string(c, CSILK_STATUS_NOT_FOUND, "Not Found");
        return;
    }

    spa_work_data_t* data = calloc(1, sizeof(spa_work_data_t));
    if (!data) {
        csilk_string(c, CSILK_STATUS_INTERNAL_SERVER_ERROR, "");
        return;
    }
    data->fd = -1;
    data->status_code = CSILK_STATUS_NOT_FOUND;
    data->allow_sendfile = (client && !client->ssl && client->protocol == CSILK_PROTO_HTTP1);
    snprintf(data->doc_root, sizeof(data->doc_root), "%s", doc_root_copy);

    csilk_ctx_set_async(c, 1);
    data->token = csilk_ctx_acquire_async(c);
    csilk_io_work_t* req = _csilk_get_work_req(c);
    req->data = data;

    int rc = csilk_io_queue_work(loop, req, spa_work_cb, spa_after_work_cb);
    if (rc != 0) {
        CSILK_LOG_E("SPA fallback: failed to queue async read: %d", rc);
        csilk_async_token_t tok = data->token;
        req->data = c;
        free(data);
        csilk_string(c, CSILK_STATUS_INTERNAL_SERVER_ERROR, "");
        _csilk_send_response(c);
        csilk_ctx_release_async(&tok);
    }
}

/** @brief Enable SPA fallback: all unmatched GET requests serve index.html.
 *
 * Rejects path traversal / control characters, pre-reads index.html into an
 * in-memory cache when available, and updates spa_doc_root / spa_index_buf /
 * not_found_handler under config_mutex.
 */
void
csilk_server_set_spa_fallback(csilk_server_t* server, const char* doc_root)
{
    if (!server || !doc_root) {
        return;
    }
    if (!spa_path_is_safe(doc_root)) {
        CSILK_LOG_W("SPA fallback: rejected unsafe doc_root path");
        return;
    }
    char* new_root = strdup(doc_root);
    if (!new_root) {
        return;
    }
    char*  new_buf = NULL;
    size_t new_len = 0;
    (void)_csilk_spa_read_index_file(doc_root, &new_buf, &new_len);

    csilk_mutex_lock(&server->config_mutex);
    char* old_root = server->spa_doc_root;
    char* old_buf = server->spa_index_buf;
    server->spa_doc_root = new_root;
    server->spa_index_buf = new_buf;
    server->spa_index_len = new_len;
    server->not_found_handler = spa_fallback_handler;
    csilk_mutex_unlock(&server->config_mutex);

    free(old_root);
    free(old_buf);
}
