#pragma once
/**
 * @file sys_io_backend.h
 * @brief libuv backend implementation for the portable I/O API.
 * Included only from sys_io.h when CSILK_USE_URING is NOT defined.
 * @copyright MIT License
 */

#ifndef _WIN32
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif
#include <pthread.h>
#endif
#include <stdlib.h>
#include <uv.h>
/** @brief Event loop type (libuv loop). */
typedef uv_loop_t csilk_io_loop_t;
/** @brief Generic handle type (libuv handle). */
typedef uv_handle_t csilk_io_handle_t;
/** @brief Stream handle type (libuv stream). */
typedef uv_stream_t csilk_io_stream_t;
/** @brief TCP/stream connection handle (libuv tcp handle). */
typedef uv_tcp_t csilk_io_tcp_t;
/** @brief Timer handle (libuv timer handle). */
typedef uv_timer_t csilk_io_timer_t;
/** @brief Async wake-up handle (libuv async handle). */
typedef uv_async_t csilk_io_async_t;
/** @brief Signal handle (libuv signal handle). */
typedef uv_signal_t csilk_io_signal_t;
/** @brief Work (thread-pool job) handle (libuv work handle). */
typedef uv_work_t csilk_io_work_t;
/** @brief Write request type (libuv write request). */
typedef uv_write_t csilk_io_write_t;
/** @brief OS file-descriptor type (libuv os fd). */
typedef uv_os_fd_t csilk_io_os_fd_t;
/** @brief File handle type (libuv file descriptor). */
typedef uv_file csilk_io_file_t;

/** @brief Alias of uv_buf_t. */
#define csilk_io_buf_t uv_buf_t
/** @brief Alias of uv_buf_init. */
#define csilk_io_buf_init uv_buf_init
/** @brief Alias of uv_write. */
#define csilk_io_write uv_write
/** @brief Alias of uv_close. */
#define csilk_io_close uv_close

/** @brief Alias of uv_hrtime. */
#define csilk_io_hrtime uv_hrtime
/** @brief Alias of uv_sleep. */
#define csilk_io_sleep uv_sleep

/** @brief Filesystem-event handle (libuv fs-event handle). */
typedef uv_fs_event_t csilk_io_fs_event_t;
/** @brief Timer callback type (libuv timer callback). */
typedef uv_timer_cb csilk_io_timer_cb;

/** @brief UDP datagram handle (libuv udp handle). */
typedef uv_udp_t csilk_io_udp_t;
/** @brief UDP send request (libuv udp send request). */
typedef uv_udp_send_t csilk_io_udp_send_t;

/** @brief UDP receive callback.
 * @param[in,out] handle UDP handle that received the datagram.
 * @param[in] nread 0 when the underlying read failed; bytes received otherwise.
 * @param[in] buf  Buffer containing the datagram payload (valid only on return).
 * @param[in] addr Remote address of the sender.
 */
typedef void (*csilk_io_udp_recv_cb)(csilk_io_udp_t*        handle,
                                     size_t                 nread,
                                     const csilk_io_buf_t*  buf,
                                     const struct sockaddr* addr);

/**
 * @brief Adapter context for csilk_io_udp_recv_start under the libuv backend.
 *
 * libuv's `uv_udp_recv_start` allocates the receive buffer via a caller-provided
 * `uv_alloc_cb` and invokes a `uv_udp_recv_cb` with a different signature than
 * `csilk_io_udp_recv_cb`. This context carries the user callback; the internal
 * bridge function (`_csilk_udp_recv_bridge`) forwards to `ctx->user_cb` with a
 * properly constructed `csilk_io_buf_t`.
 *
 * The caller MUST keep the context alive for the lifetime of the UDP recv
 * subscription, and must NULL out `user_cb` before the handle closes.
 */
struct csilk_io_udp_recv_ctx_s {
    csilk_io_udp_recv_cb user_cb; /**< User callback to invoke on datagram arrival. */
};
typedef struct csilk_io_udp_recv_ctx_s csilk_io_udp_recv_ctx_t;

/** @brief libuv UDP alloc callback that backs csilk_io_udp_recv_start. */
static inline void
_csilk_udp_alloc_bridge(uv_handle_t* handle, size_t suggested, uv_buf_t* buf)
{
    (void)handle;
    (void)suggested;
    /* Each UDP datagram is small; libuv's suggested size is bounded. */
    buf->base = (char*)calloc(1, suggested + 1);
    buf->len = suggested ? suggested : 65536;
}

/** @brief libuv UDP recv bridge that adapts `uv_udp_recv_cb` → `csilk_io_udp_recv_cb`. */
static void _csilk_udp_recv_bridge(uv_udp_t*              handle,
                                   ssize_t                nread,
                                   const uv_buf_t*        buf,
                                   const struct sockaddr* addr,
                                   unsigned int           flags);

/** @brief Initialize a UDP handle on the libuv loop. */
static inline int
_csilk_udp_init(csilk_io_loop_t* loop, csilk_io_udp_t* handle)
{
    return uv_udp_init(loop, handle);
}
/** @brief Open an existing UDP socket onto a libuv handle. */
static inline int
_csilk_udp_open(csilk_io_udp_t* handle, uv_os_sock_t sock)
{
    return uv_udp_open(handle, sock);
}
/** @brief Bind a libuv UDP handle to an address. */
static inline int
_csilk_udp_bind(csilk_io_udp_t* handle, const struct sockaddr* addr)
{
    return uv_udp_bind(handle, addr, 0);
}
/**
 * @brief Begin datagram polling on a libuv UDP handle.
 * @param[in,out] handle UDP handle (must have been opened or bound).
 * @param[in] ctx User-allocated adapter context; `ctx->user_cb` is invoked on each datagram.
 * @return 0 on success, or a libuv error code.
 */
static inline int
_csilk_udp_recv_start(csilk_io_udp_t* handle, csilk_io_udp_recv_ctx_t* ctx)
{
    if (!handle || !ctx || !ctx->user_cb) {
        return -1;
    }
    handle->data = ctx;
    return uv_udp_recv_start(handle, _csilk_udp_alloc_bridge, _csilk_udp_recv_bridge);
}
/** @brief Stop datagram polling on a libuv UDP handle. */
static inline int
_csilk_udp_recv_stop(csilk_io_udp_t* handle)
{
    return uv_udp_recv_stop(handle);
}
/** @brief Send a datagram on a libuv UDP handle. */
static inline int
_csilk_udp_send(csilk_io_udp_t*        handle,
                csilk_io_udp_send_t*   req,
                const csilk_io_buf_t   bufs[],
                unsigned int           nbufs,
                const struct sockaddr* addr)
{
    return uv_udp_send(req, handle, bufs, nbufs, addr, NULL);
}
/** @brief Close a libuv UDP handle. */
static inline void
_csilk_udp_close(csilk_io_udp_t* handle, uv_close_cb cb)
{
    uv_close((uv_handle_t*)handle, cb);
}

#define csilk_io_udp_init(loop, handle) _csilk_udp_init(loop, handle)
#define csilk_io_udp_open(handle, sock) _csilk_udp_open(handle, sock)
#define csilk_io_udp_bind(handle, addr) _csilk_udp_bind(handle, addr)
#define csilk_io_udp_recv_stop(handle) _csilk_udp_recv_stop(handle)
#define csilk_io_udp_close(handle) _csilk_udp_close((handle), 0)
#define csilk_io_udp_recv_start_raw(handle, alloc_cb, recv_cb)                                     \
    uv_udp_recv_start((handle), (alloc_cb), (recv_cb))

/** @brief libuv UDP recv bridge (definition). */
static void
_csilk_udp_recv_bridge(uv_udp_t*              handle,
                       ssize_t                nread,
                       const uv_buf_t*        buf,
                       const struct sockaddr* addr,
                       unsigned int           flags)
{
    csilk_io_udp_recv_ctx_t* ctx = (csilk_io_udp_recv_ctx_t*)(handle->data);
    if (!ctx || !ctx->user_cb) {
        return;
    }
    if (nread < 0) {
        csilk_io_buf_t empty = csilk_io_buf_init(NULL, 0);
        ctx->user_cb((csilk_io_udp_t*)handle, 0, &empty, NULL);
        return;
    }
    csilk_io_buf_t csbuf;
    csbuf.base = buf->base;
    csbuf.len = (size_t)nread;
    ctx->user_cb((csilk_io_udp_t*)handle, (size_t)nread, &csbuf, addr);
    (void)flags;
    if (buf && buf->base) {
        free(buf->base);
    }
}
/** @brief Filesystem-event callback type (libuv fs-event callback). */
typedef uv_fs_event_cb csilk_io_fs_event_cb;

/** @brief Loop run mode (libuv run mode). */
typedef uv_run_mode csilk_io_run_mode;
/** @brief Alias of UV_RUN_DEFAULT. */
#define CSILK_IO_RUN_DEFAULT UV_RUN_DEFAULT
/** @brief Alias of UV_RUN_ONCE. */
#define CSILK_IO_RUN_ONCE UV_RUN_ONCE
/** @brief Alias of UV_RUN_NOWAIT. */
#define CSILK_IO_RUN_NOWAIT UV_RUN_NOWAIT

/**
 * @brief Run the event loop until it is stopped or has no active work.
 * @param[in,out] loop Loop to run.
 * @param[in] mode Run mode (default, once, or non-blocking).
 * @return 0 when the loop exits, or a negative error code.
 */
static inline int
csilk_io_run(csilk_io_loop_t* loop, csilk_io_run_mode mode)
{
    return uv_run(loop, mode);
}

/**
 * @brief Check whether the event loop has active handles or pending requests.
 */
static inline int
csilk_io_loop_alive(const csilk_io_loop_t* loop)
{
    return uv_loop_alive(loop);
}

/**
 * @brief Initialize a timer handle on a loop.
 * @param[in,out] loop Loop that will own the timer.
 * @param[in,out] handle Timer handle to initialize.
 * @return 0 on success, or a libuv error code.
 */
static inline int
csilk_io_timer_init(csilk_io_loop_t* loop, csilk_io_timer_t* handle)
{
    return uv_timer_init(loop, handle);
}

/**
 * @brief Start (or restart) a timer.
 * @param[in,out] handle Timer handle.
 * @param[in] cb Callback invoked on each expiration.
 * @param[in] timeout Milliseconds until the first expiration.
 * @param[in] repeat Milliseconds between subsequent expirations (0 = one-shot).
 * @return 0 on success, or a libuv error code.
 */
static inline int
csilk_io_timer_start(csilk_io_timer_t* handle,
                     csilk_io_timer_cb cb,
                     uint64_t          timeout,
                     uint64_t          repeat)
{
    return uv_timer_start(handle, cb, timeout, repeat);
}

/**
 * @brief Stop a timer.
 * @param[in,out] handle Timer handle to stop.
 * @return 0 on success, or a libuv error code.
 */
static inline int
csilk_io_timer_stop(csilk_io_timer_t* handle)
{
    return uv_timer_stop(handle);
}

static inline int
csilk_io_timer_again(csilk_io_timer_t* handle)
{
    return uv_timer_again(handle);
}

static inline int
csilk_io_loop_init(csilk_io_loop_t* loop)
{
    return uv_loop_init(loop);
}

static inline int
csilk_io_loop_close(csilk_io_loop_t* loop)
{
    return uv_loop_close(loop);
}

static inline void
csilk_io_stop(csilk_io_loop_t* loop)
{
    uv_stop(loop);
}

static inline uint64_t
csilk_io_now(const csilk_io_loop_t* loop)
{
    return uv_now(loop);
}

static inline void
csilk_io_update_time(csilk_io_loop_t* loop)
{
    uv_update_time(loop);
}

typedef uv_os_sock_t     csilk_io_os_sock_t;
typedef uv_connection_cb csilk_io_connection_cb;
typedef uv_alloc_cb      csilk_io_alloc_cb;
typedef uv_read_cb       csilk_io_read_cb;
typedef uv_signal_cb     csilk_io_signal_cb;
typedef uv_poll_t        csilk_io_poll_t;
typedef void (*csilk_io_poll_cb)(csilk_io_poll_t* handle, int status, int events);

#define CSILK_IO_READABLE UV_READABLE
#define CSILK_IO_WRITABLE UV_WRITABLE
#define CSILK_IO_DISCONNECT UV_DISCONNECT

static inline int
csilk_io_poll_init(csilk_io_loop_t* loop, csilk_io_poll_t* handle, int fd)
{
    return uv_poll_init(loop, handle, fd);
}

static inline int
csilk_io_poll_init_socket(csilk_io_loop_t* loop, csilk_io_poll_t* handle, csilk_io_os_sock_t socket)
{
    return uv_poll_init_socket(loop, handle, socket);
}

static inline int
csilk_io_poll_start(csilk_io_poll_t* handle, int events, csilk_io_poll_cb cb)
{
    return uv_poll_start(handle, events, (uv_poll_cb)cb);
}

static inline int
csilk_io_poll_stop(csilk_io_poll_t* handle)
{
    return uv_poll_stop(handle);
}

#define csilk_io_is_active uv_is_active
static inline const char*
_csilk_uv_err_name(int err)
{
    return err == 0 ? "OK" : uv_err_name(err);
}
#define csilk_io_err_name _csilk_uv_err_name

static inline int
csilk_io_tcp_init(csilk_io_loop_t* loop, csilk_io_tcp_t* handle)
{
    return uv_tcp_init(loop, handle);
}

static inline int
csilk_io_tcp_open(csilk_io_tcp_t* handle, csilk_io_os_sock_t sock)
{
    return uv_tcp_open(handle, sock);
}

static inline int
csilk_io_tcp_bind(csilk_io_tcp_t* handle, const struct sockaddr* addr, unsigned int flags)
{
    return uv_tcp_bind(handle, addr, flags);
}

static inline int
csilk_io_listen(csilk_io_stream_t* stream, int backlog, csilk_io_connection_cb cb)
{
    return uv_listen(stream, backlog, cb);
}

static inline int
csilk_io_accept(csilk_io_stream_t* server, csilk_io_stream_t* client)
{
    return uv_accept(server, client);
}

static inline int
csilk_io_tcp_nodelay(csilk_io_tcp_t* handle, int enable)
{
    return uv_tcp_nodelay(handle, enable);
}

static inline int
csilk_io_tcp_keepalive(csilk_io_tcp_t* handle, int enable, unsigned int delay)
{
    return uv_tcp_keepalive(handle, enable, delay);
}

static inline int
csilk_io_tcp_getpeername(const csilk_io_tcp_t* handle, struct sockaddr* name, int* namelen)
{
    return uv_tcp_getpeername((const uv_tcp_t*)handle, name, namelen);
}

static inline int
csilk_io_tcp_getsockname(const csilk_io_tcp_t* handle, struct sockaddr* name, int* namelen)
{
    return uv_tcp_getsockname((const uv_tcp_t*)handle, name, namelen);
}

static inline int
csilk_io_ip4_addr(const char* ip, int port, struct sockaddr_in* addr)
{
    return uv_ip4_addr(ip, port, addr);
}

static inline int
csilk_io_ip4_name(const struct sockaddr_in* src, char* dst, size_t size)
{
    return uv_ip4_name(src, dst, size);
}

static inline int
csilk_io_ip6_name(const struct sockaddr_in6* src, char* dst, size_t size)
{
    return uv_ip6_name(src, dst, size);
}

static inline int
csilk_io_read_start(csilk_io_stream_t* stream, csilk_io_alloc_cb alloc_cb, csilk_io_read_cb read_cb)
{
    return uv_read_start(stream, alloc_cb, read_cb);
}

static inline int
csilk_io_read_stop(csilk_io_stream_t* stream)
{
    return uv_read_stop(stream);
}

static inline int
csilk_io_signal_init(csilk_io_loop_t* loop, csilk_io_signal_t* handle)
{
    return uv_signal_init(loop, handle);
}

static inline int
csilk_io_signal_start(csilk_io_signal_t* handle, csilk_io_signal_cb cb, int signum)
{
    return uv_signal_start(handle, cb, signum);
}

static inline int
csilk_io_signal_stop(csilk_io_signal_t* handle)
{
    return uv_signal_stop(handle);
}

/**
 * @brief Initialize a filesystem-event handle on a loop.
 * @param[in,out] loop Loop that will own the handle.
 * @param[in,out] handle Handle to initialize.
 * @return 0 on success, or a libuv error code.
 */
static inline int
csilk_io_fs_event_init(csilk_io_loop_t* loop, csilk_io_fs_event_t* handle)
{
    return uv_fs_event_init(loop, handle);
}

/**
 * @brief Start watching a path for filesystem events.
 * @param[in,out] handle Handle to start.
 * @param[in] cb Callback invoked on events.
 * @param[in] path Path to watch.
 * @param[in] flags Backend-specific watch flags.
 * @return 0 on success, or a libuv error code.
 */
static inline int
csilk_io_fs_event_start(csilk_io_fs_event_t* handle,
                        csilk_io_fs_event_cb cb,
                        const char*          path,
                        unsigned int         flags)
{
    return uv_fs_event_start(handle, cb, path, flags);
}

/**
 * @brief Stop watching filesystem events.
 * @param[in,out] handle Handle to stop.
 * @return 0 on success, or a libuv error code.
 */
static inline int
csilk_io_fs_event_stop(csilk_io_fs_event_t* handle)
{
    return uv_fs_event_stop(handle);
}
