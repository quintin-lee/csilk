/**
 * @file ctx_async.c
 * @brief Managed asynchronous operation lifecycle, timeout management, and generation safety.
 */

#include <stdatomic.h>
#include <stddef.h>
#include <stdlib.h>
#include "csilk/core/ctx/async.h"
#include "csilk/core/sync.h"
#include "internal/internal.h"
#include "csilk/core/ctx/response.h"
#include "internal/srv_impl.h"
#include "internal/srv_internal.h"
#include "internal/ctx_internal.h"

typedef struct csilk_async_op_priv_s {
    csilk_async_op_t              pub; /* MUST remain first member */
    struct csilk_async_op_priv_s* ctx_prev;
    struct csilk_async_op_priv_s* ctx_next;
    _Atomic int                   in_ctx_list;
} csilk_async_op_priv_t;

static_assert(offsetof(csilk_async_op_priv_t, pub) == 0,
              "csilk_async_op_priv_t.pub must be at offset 0");

typedef struct {
    csilk_async_op_t* op;
    void*             result;
} csilk_async_dispatch_payload_t;

static inline void
_csilk_async_ops_lock(csilk_ctx_t* c)
{
    while (atomic_exchange_explicit(&c->async_ops_lock, 1, memory_order_acquire) != 0) {
        csilk_thread_yield();
    }
}

static inline void
_csilk_async_ops_unlock(csilk_ctx_t* c)
{
    atomic_store_explicit(&c->async_ops_lock, 0, memory_order_release);
}

static void
_csilk_async_op_link_ctx(csilk_ctx_t* c, csilk_async_op_priv_t* priv)
{
    if (!c || !priv) {
        return;
    }
    _csilk_async_ops_lock(c);
    csilk_async_op_priv_t* head = (csilk_async_op_priv_t*)c->async_ops_head;
    priv->ctx_prev = NULL;
    priv->ctx_next = head;
    if (head) {
        head->ctx_prev = priv;
    }
    c->async_ops_head = priv;
    atomic_store_explicit(&priv->in_ctx_list, 1, memory_order_release);
    atomic_fetch_add_explicit(&c->async_ops_count, 1, memory_order_relaxed);
    _csilk_async_ops_unlock(c);
}

static void
_csilk_async_op_unlink_ctx(csilk_async_op_t* op)
{
    if (!op) {
        return;
    }
    csilk_async_op_priv_t* priv = (csilk_async_op_priv_t*)op;
    if (atomic_load_explicit(&priv->in_ctx_list, memory_order_acquire) == 0) {
        return;
    }
    csilk_ctx_t* c = op->ctx;
    if (!c) {
        return;
    }
    _csilk_async_ops_lock(c);
    if (atomic_load_explicit(&priv->in_ctx_list, memory_order_relaxed) != 0) {
        if (priv->ctx_prev) {
            priv->ctx_prev->ctx_next = priv->ctx_next;
        } else if (c->async_ops_head == priv) {
            c->async_ops_head = priv->ctx_next;
        }
        if (priv->ctx_next) {
            priv->ctx_next->ctx_prev = priv->ctx_prev;
        }
        priv->ctx_prev = NULL;
        priv->ctx_next = NULL;
        atomic_store_explicit(&priv->in_ctx_list, 0, memory_order_release);
        atomic_fetch_sub_explicit(&c->async_ops_count, 1, memory_order_relaxed);
    }
    _csilk_async_ops_unlock(c);
}

static void
_csilk_async_op_unref(csilk_async_op_t* op)
{
    if (!op) {
        return;
    }
    if (atomic_fetch_sub_explicit(&op->ref_count, 1, memory_order_acq_rel) > 1) {
        return;
    }

    /* ref_count reached 0 — release stream and connection references and free op */
    csilk_ctx_t*    c = op->ctx;
    csilk_client_t* client = c ? (csilk_client_t*)c->_internal_client : NULL;
    _csilk_stream_unref(c);
    if (client) {
        _csilk_client_unref(client);
    }
    free(op);
}

static void
_csilk_async_timer_close_cb(csilk_io_handle_t* handle)
{
    csilk_async_op_t* op = (csilk_async_op_t*)handle->data;
    if (op) {
        _csilk_async_op_unref(op);
    }
}

static void
_csilk_async_op_disarm_timer(csilk_async_op_t* op)
{
    if (!op || !op->timer_armed) {
        return;
    }
    op->timer_armed = 0;
    csilk_io_timer_stop(&op->timer);
    if (!op->timer_closed) {
        op->timer_closed = 1;
        csilk_io_close((csilk_io_handle_t*)&op->timer, _csilk_async_timer_close_cb);
    }
}

static inline int
_csilk_async_op_ctx_valid_owner(const csilk_async_op_t* op,
                                const csilk_ctx_t*      c,
                                const csilk_client_t*   client)
{
    if (!c) {
        return 0;
    }
    if (atomic_load_explicit(&c->aborted, memory_order_acquire) ||
        atomic_load_explicit(&c->conn_closed, memory_order_acquire) ||
        atomic_load_explicit(&c->stream_closed, memory_order_acquire)) {
        return 0;
    }
    if (!client) {
        return 1;
    }
    csilk_conn_state_t st = _csilk_conn_get_state(client);
    return st != CSILK_CONN_CLOSING && st != CSILK_CONN_CLOSED &&
           client->generation == op->generation && c->request_seq == op->request_seq &&
           (c->h2_stream_owner == NULL || c->stream_gen == op->stream_gen);
}

static void
_csilk_async_timer_cb(csilk_io_timer_t* handle)
{
    csilk_async_op_t* op = (csilk_async_op_t*)handle->data;
    if (!op) {
        return;
    }

    int expected = 0;
    if (!atomic_compare_exchange_strong_explicit(
            &op->completed, &expected, 0x1, memory_order_acq_rel, memory_order_relaxed)) {
        _csilk_async_op_unlink_ctx(op);
        _csilk_async_op_disarm_timer(op);
        return; /* Already completed or cancelled */
    }

    _csilk_async_op_unlink_ctx(op);

    csilk_ctx_t*    c = op->ctx;
    csilk_client_t* client = c ? (csilk_client_t*)c->_internal_client : NULL;

    /* Verify anti-ABA generation validity, request sequence, stream/conn not closed */
    if (_csilk_async_op_ctx_valid_owner(op, c, client)) {
        if (op->on_timeout) {
            op->on_timeout(c);
        } else {
            csilk_status(c, CSILK_STATUS_GATEWAY_TIMEOUT);
            csilk_string(c, CSILK_STATUS_GATEWAY_TIMEOUT, "Gateway Timeout");
            _csilk_send_response(c);
        }
    }

    /* Release only the timer's reference; caller retains its handle ref until
     * csilk_async_op_complete() or csilk_async_op_cancel(). */
    _csilk_async_op_disarm_timer(op);
}

csilk_async_op_t*
csilk_async_op_begin(csilk_ctx_t*           c,
                     uint64_t               timeout_ms,
                     csilk_async_cb         on_complete,
                     csilk_async_timeout_cb on_timeout,
                     void*                  user_data)
{
    if (!c || atomic_load_explicit(&c->aborted, memory_order_acquire)) {
        return NULL;
    }

    csilk_async_op_priv_t* priv = (csilk_async_op_priv_t*)calloc(1, sizeof(csilk_async_op_priv_t));
    if (!priv) {
        return NULL;
    }
    atomic_init(&priv->in_ctx_list, 0);
    csilk_async_op_t* op = &priv->pub;

    op->ctx = c;
    op->on_complete = on_complete;
    op->on_timeout = on_timeout;
    op->user_data = user_data;
    op->request_seq = c->request_seq;
    op->stream_gen = c->stream_gen;
    atomic_init(&op->completed, 0);
    atomic_init(&op->ref_count, 1); /* User reference */

    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (client) {
        op->generation = client->generation;
        _csilk_client_ref(client);
    }
    _csilk_stream_ref(c);

    c->is_async = 1;

    if (timeout_ms > 0) {
        csilk_io_loop_t* loop = _csilk_ctx_loop(c);
        if (loop) {
            csilk_io_timer_init(loop, &op->timer);
            op->timer.data = op;
            atomic_fetch_add_explicit(
                &op->ref_count, 1, memory_order_relaxed); /* Timer reference */
            op->timer_armed = 1;
            csilk_io_timer_start(&op->timer, _csilk_async_timer_cb, timeout_ms, 0);
        }
    }

    _csilk_async_op_link_ctx(c, priv);

    return op;
}

static void
_csilk_async_cancel_dispatch_cb(void* arg)
{
    csilk_async_op_t* op = (csilk_async_op_t*)arg;
    if (!op) {
        return;
    }
    _csilk_async_op_unlink_ctx(op);
    _csilk_async_op_disarm_timer(op);
    _csilk_async_op_unref(op);
}

static void
_csilk_async_complete_dispatch_cb(void* arg)
{
    csilk_async_dispatch_payload_t* p = (csilk_async_dispatch_payload_t*)arg;
    if (!p) {
        return;
    }

    csilk_async_op_t* op = p->op;
    void*             result = p->result;
    free(p);

    if (!op) {
        return;
    }

    csilk_ctx_t*    c = op->ctx;
    csilk_client_t* client = c ? (csilk_client_t*)c->_internal_client : NULL;

    _csilk_async_op_unlink_ctx(op);
    _csilk_async_op_disarm_timer(op);

    /* Verify anti-ABA generation validity, request sequence, stream/conn not closed */
    if (_csilk_async_op_ctx_valid_owner(op, c, client)) {
        if (op->on_complete) {
            op->on_complete(c, result);
        }
    }

    /* Release dispatch reference */
    _csilk_async_op_unref(op);
}

int
csilk_async_op_complete(csilk_async_op_t* op, void* result)
{
    if (!op || !op->ctx) {
        return -1;
    }

    int prev = atomic_fetch_or_explicit(&op->completed, 0x3, memory_order_acq_rel);
    if ((prev & 0x2) != 0) {
        return -1; /* Caller handle already released */
    }
    if ((prev & 0x1) != 0) {
        /* Timeout or abort already fired; consume caller's handle reference cleanly. */
        _csilk_async_op_unlink_ctx(op);
        _csilk_async_op_unref(op);
        return -1;
    }

    csilk_ctx_t*    c = op->ctx;
    csilk_client_t* client = c ? (csilk_client_t*)c->_internal_client : NULL;

    /* If on owner worker thread or standalone mock context without worker pool, execute inline */
    if (!client || !client->owner_pool || _csilk_is_owner_worker_thread(client->owner_pool)) {
        _csilk_async_op_unlink_ctx(op);
        _csilk_async_op_disarm_timer(op);
        if (_csilk_async_op_ctx_valid_owner(op, c, client)) {
            if (op->on_complete) {
                op->on_complete(c, result);
            }
        }
        _csilk_async_op_unref(op); /* Release caller's reference */
        return 0;
    }

    csilk_async_dispatch_payload_t* payload =
        (csilk_async_dispatch_payload_t*)malloc(sizeof(csilk_async_dispatch_payload_t));
    if (!payload) {
        /* Never disarm/close loop timer from a non-owner thread. */
        _csilk_async_op_unlink_ctx(op);
        _csilk_async_op_unref(op);
        return -1;
    }
    payload->op = op;
    payload->result = result;

    if (_csilk_dispatch_try(op->ctx, _csilk_async_complete_dispatch_cb, payload) < 0) {
        free(payload);
        /* Never disarm/close loop timer from a non-owner thread. */
        _csilk_async_op_unlink_ctx(op);
        _csilk_async_op_unref(op);
        return -1;
    }

    /* Dispatched successfully: ownership of op reference transferred to callback */
    return 0;
}

int
csilk_async_op_cancel(csilk_async_op_t* op)
{
    if (!op) {
        return -1;
    }

    int prev = atomic_fetch_or_explicit(&op->completed, 0x3, memory_order_acq_rel);
    if ((prev & 0x2) != 0) {
        return -1;
    }
    if ((prev & 0x1) != 0) {
        _csilk_async_op_unlink_ctx(op);
        _csilk_async_op_unref(op);
        return -1;
    }

    csilk_ctx_t*    c = op->ctx;
    csilk_client_t* client = c ? (csilk_client_t*)c->_internal_client : NULL;

    /* If on owner worker thread or standalone mock context without worker pool, execute inline */
    if (!client || !client->owner_pool || _csilk_is_owner_worker_thread(client->owner_pool)) {
        _csilk_async_op_unlink_ctx(op);
        _csilk_async_op_disarm_timer(op);
        _csilk_async_op_unref(op); /* Release caller's reference */
        return 0;
    }

    /* Cross-thread: transfer caller's reference to dispatched timer disarm task */
    if (_csilk_dispatch_try(op->ctx, _csilk_async_cancel_dispatch_cb, op) < 0) {
        /* Never disarm/close loop timer from a non-owner thread. */
        _csilk_async_op_unlink_ctx(op);
        _csilk_async_op_unref(op);
    }
    return 0;
}

CSILK_INTERNAL void
_csilk_ctx_cancel_async_ops(csilk_ctx_t* c)
{
    if (!c || atomic_load_explicit(&c->async_ops_count, memory_order_acquire) == 0) {
        return;
    }

    while (1) {
        _csilk_async_ops_lock(c);
        csilk_async_op_priv_t* priv = (csilk_async_op_priv_t*)c->async_ops_head;
        if (!priv) {
            _csilk_async_ops_unlock(c);
            break;
        }
        c->async_ops_head = priv->ctx_next;
        if (priv->ctx_next) {
            priv->ctx_next->ctx_prev = NULL;
        }
        priv->ctx_prev = NULL;
        priv->ctx_next = NULL;
        atomic_store_explicit(&priv->in_ctx_list, 0, memory_order_release);
        atomic_fetch_sub_explicit(&c->async_ops_count, 1, memory_order_relaxed);

        csilk_async_op_t* op = &priv->pub;
        /* Mark cancelled bit (0x1) while keeping caller's handle reference (0x2) intact. */
        atomic_fetch_or_explicit(&op->completed, 0x1, memory_order_acq_rel);
        atomic_fetch_add_explicit(&op->ref_count, 1, memory_order_relaxed);
        _csilk_async_ops_unlock(c);

        csilk_client_t* client = (csilk_client_t*)c->_internal_client;
        if (!client || !client->owner_pool || _csilk_is_owner_worker_thread(client->owner_pool)) {
            _csilk_async_op_disarm_timer(op);
            _csilk_async_op_unref(op);
        } else if (_csilk_dispatch_try(c, _csilk_async_cancel_dispatch_cb, op) < 0) {
            /* Never disarm/close loop timer from a non-owner thread. */
            _csilk_async_op_unref(op);
        }
    }
}

int
csilk_async_op_is_alive(const csilk_async_op_t* op)
{
    if (!op || !op->ctx) {
        return 0;
    }
    if (atomic_load_explicit(&op->completed, memory_order_acquire) != 0) {
        return 0;
    }
    const csilk_ctx_t* c = op->ctx;
    if (atomic_load_explicit(&c->aborted, memory_order_acquire) ||
        atomic_load_explicit(&c->conn_closed, memory_order_acquire) ||
        atomic_load_explicit(&c->stream_closed, memory_order_acquire)) {
        return 0;
    }
    const csilk_client_t* client = (const csilk_client_t*)c->_internal_client;
    if (client) {
        if (client->generation != op->generation || c->request_seq != op->request_seq) {
            return 0;
        }
        if (c->h2_stream_owner != NULL && c->stream_gen != op->stream_gen) {
            return 0;
        }
    }
    return 1;
}
