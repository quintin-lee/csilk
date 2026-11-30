#pragma once
/**
 * @file csilk/core/sys_io.h
 * @brief Portable async I/O abstraction over io_uring or libuv.
 *
 * When CSILK_USE_URING is defined, this header exposes a libuv-style API
 * implemented on top of Linux io_uring.  Otherwise it is a thin set of
 * typedefs, macros and inline wrappers around the equivalent libuv types
 * and functions, so callers can write backend-agnostic async I/O code.
 *
 * @copyright MIT License
 */

#ifdef CSILK_USE_URING

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <liburing.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <sys/eventfd.h>
#ifdef __linux__
#include <sys/sendfile.h>
#endif

/** @brief A single I/O buffer (base pointer + length). */
typedef struct {
    char*  base; /**< Buffer base pointer. */
    size_t len;  /**< Buffer length in bytes. */
} csilk_io_buf_t;

/**
 * @brief Construct a csilk_io_buf_t from a base pointer and length.
 * @param[in] base Buffer base pointer.
 * @param[in] len Buffer length in bytes.
 * @return Initialized buffer descriptor (by value).
 */
static inline csilk_io_buf_t
csilk_io_buf_init(char* base, unsigned int len)
{
    csilk_io_buf_t buf;
    buf.base = base;
    buf.len = len;
    return buf;
}

/** @brief Loop control flags and state. */
#define CSILK_IO_HANDLE_CLOSING 0x01
#define CSILK_IO_HANDLE_ACTIVE 0x02

typedef enum {
    CSILK_IO_HANDLE_UNKNOWN = 0,
    CSILK_IO_HANDLE_TCP,
    CSILK_IO_HANDLE_UDP,
    CSILK_IO_HANDLE_TIMER,
    CSILK_IO_HANDLE_ASYNC,
    CSILK_IO_HANDLE_SIGNAL,
    CSILK_IO_HANDLE_FS_EVENT,
    CSILK_IO_HANDLE_POLL
} csilk_io_handle_type_t;

typedef struct uring_op_context_s uring_op_context_t;

/** @brief Opaque event loop type (io_uring instance with loop control). */
typedef struct csilk_io_loop_s {
    struct io_uring     ring;
    int                 stop_flag;
    int                 active_handles;
    int                 running;
    uring_op_context_t* op_pool;
    uint32_t*           op_free_stack;
    uint32_t            op_free_head;
    uint32_t            op_pool_capacity;

    /* --- Shared provided buffer ring for multishot UDP recvmsg ---
     * Set up lazily by the first csilk_io_udp_recv_start() call on this
     * loop.  All UDP handles on the loop share buf_group 0.  Each slot
     * holds one datagram (payload + io_uring_recvmsg_out header). */
    struct io_uring_buf_ring* udp_buf_ring; /**< NULL until first use. */
    int                       udp_nbufs;    /**< Number of slots in the ring. */
    int                       udp_bufsz;    /**< Bytes per slot. */
    void*                     udp_storage;  /**< calloc'd payload backing the ring. */
} csilk_io_loop_t;

typedef struct csilk_io_handle_s csilk_io_handle_t;
typedef void (*csilk_io_close_cb)(csilk_io_handle_t* handle);

#define CSILK_IO_HANDLE_FIELDS                                                                     \
    void*                  data;                                                                   \
    csilk_io_loop_t*       loop;                                                                   \
    int                    fd;                                                                     \
    int                    flags;                                                                  \
    csilk_io_handle_type_t type;                                                                   \
    csilk_io_close_cb      close_cb;                                                               \
    uint64_t               generation;

/** @brief Generic handle with per-handle user data and owning loop. */
struct csilk_io_handle_s {
    CSILK_IO_HANDLE_FIELDS
};

typedef int                   csilk_io_os_sock_t;
typedef struct csilk_io_tcp_s csilk_io_tcp_t;
typedef csilk_io_tcp_t        csilk_io_stream_t;

typedef void (*csilk_io_connection_cb)(csilk_io_stream_t* server, int status);
typedef void (*csilk_io_alloc_cb)(csilk_io_handle_t* handle,
                                  size_t             suggested_size,
                                  csilk_io_buf_t*    buf);
typedef void (*csilk_io_read_cb)(csilk_io_stream_t*    stream,
                                 ssize_t               nread,
                                 const csilk_io_buf_t* buf);

/** @brief A TCP/stream connection handle. */
struct csilk_io_tcp_s {
    CSILK_IO_HANDLE_FIELDS
    csilk_io_connection_cb connection_cb;
    csilk_io_alloc_cb      alloc_cb;
    csilk_io_read_cb       read_cb;
    int                    reading;
    csilk_io_buf_t         recv_buf;
};

/** @brief Write request passed to csilk_io_write. */
typedef struct csilk_io_write_req {
    void*           data;   /**< Opaque user data. */
    void*           cb;     /**< User callback pointer. */
    csilk_io_tcp_t* handle; /**< Stream handle the write targets. */
} csilk_io_write_t;

/**
 * @brief Write completion callback type.
 * @param[in,out] req The write request that completed.
 * @param[in] status 0 on success, or a negative error code.
 */
typedef void (*csilk_io_write_cb)(csilk_io_write_t* req, int status);

/**
 * @brief Close a handle asynchronously.
 * @param[in,out] handle Handle to close.
 * @param[in] cb Callback invoked when closing completes.
 */
void csilk_io_close(csilk_io_handle_t* handle, csilk_io_close_cb cb);

/** @brief Async I/O operation type. */
typedef enum {
    CSILK_IO_OP_NONE = 0,
    CSILK_IO_OP_ACCEPT,
    CSILK_IO_OP_READ,
    CSILK_IO_OP_WRITE,
    CSILK_IO_OP_CONNECT,
    CSILK_IO_OP_TIMER,
    CSILK_IO_OP_CLOSE,
    CSILK_IO_OP_FS,
    CSILK_IO_OP_CANCEL
} csilk_io_op_type_t;

/** @brief Async I/O operation lifecycle state. */
typedef enum {
    CSILK_IO_OP_STATE_CREATED = 0,
    CSILK_IO_OP_STATE_SUBMITTED,
    CSILK_IO_OP_STATE_COMPLETED,
    CSILK_IO_OP_STATE_CANCEL_REQUESTED,
    CSILK_IO_OP_STATE_CANCELLED,
    CSILK_IO_OP_STATE_RETIRED
} csilk_io_op_state_t;

/** @brief Opaque async operation handle. */
typedef struct csilk_io_op_s csilk_io_op_t;

/** @brief Operation completion callback.
 *  @param  op   Completed operation.
 *  @param  status 0 on success, negative error on failure. */
typedef void (*csilk_io_op_complete_fn)(csilk_io_op_t* op, int status);

/** @brief Operation cancellation callback.
 *  @param  op  Operation being cancelled. */
typedef void (*csilk_io_op_cancel_fn)(csilk_io_op_t* op);

/** @brief Explicit async I/O operation with ownership, lifetime, and stale guards.
 *  The owner pointer is set at submit time; the generation is checked on completion
 *  to detect retired/recycled targets. State transitions are enforced atomically:
 *  CREATED -> SUBMITTED -> COMPLETED/CANCEL_REQUESTED -> CANCELLED -> RETIRED. */
struct csilk_io_op_s {
    csilk_io_op_type_t           type;
    void*                        owner;
    uint64_t                     generation;
    _Atomic(csilk_io_op_state_t) state;
    void*                        user_data;
    csilk_io_op_complete_fn      complete;
    csilk_io_op_cancel_fn        cancel;
};

/** @brief Initialize an operation object. */
static inline int
csilk_io_op_init(csilk_io_op_t* op, csilk_io_op_type_t type, void* owner, uint64_t generation)
{
    if (!op) {
        return -1;
    }
    op->type = type;
    op->owner = owner;
    op->generation = generation;
    atomic_init(&op->state, CSILK_IO_OP_STATE_CREATED);
    op->user_data = NULL;
    op->complete = NULL;
    op->cancel = NULL;
    return 0;
}

/** @brief Mark operation as submitted. */
static inline int
csilk_io_op_submit(csilk_io_op_t* op)
{
    if (!op) {
        return -1;
    }
    csilk_io_op_state_t expected = CSILK_IO_OP_STATE_CREATED;
    if (atomic_compare_exchange_strong_explicit(&op->state,
                                                &expected,
                                                CSILK_IO_OP_STATE_SUBMITTED,
                                                memory_order_acq_rel,
                                                memory_order_relaxed)) {
        return 0;
    }
    return -1;
}

/** @brief Mark operation completed if still submitted. */
static inline int
csilk_io_op_complete(csilk_io_op_t* op, int status)
{
    if (!op) {
        return -1;
    }
    csilk_io_op_state_t expected = CSILK_IO_OP_STATE_SUBMITTED;
    if (atomic_compare_exchange_strong_explicit(&op->state,
                                                &expected,
                                                CSILK_IO_OP_STATE_COMPLETED,
                                                memory_order_acq_rel,
                                                memory_order_relaxed)) {
        if (op->complete) {
            op->complete(op, status);
        }
        return 0;
    }
    return -1;
}

/** @brief Request cancellation if still submitted. */
static inline int
csilk_io_op_cancel(csilk_io_op_t* op)
{
    if (!op) {
        return -1;
    }
    csilk_io_op_state_t expected = CSILK_IO_OP_STATE_SUBMITTED;
    if (atomic_compare_exchange_strong_explicit(&op->state,
                                                &expected,
                                                CSILK_IO_OP_STATE_CANCEL_REQUESTED,
                                                memory_order_acq_rel,
                                                memory_order_relaxed)) {
        if (op->cancel) {
            op->cancel(op);
        }
        return 0;
    }
    return -1;
}

/** @brief Retire operation from any terminal state. */
static inline int
csilk_io_op_retire(csilk_io_op_t* op)
{
    if (!op) {
        return -1;
    }
    csilk_io_op_state_t current = atomic_load_explicit(&op->state, memory_order_acquire);
    if (current == CSILK_IO_OP_STATE_COMPLETED || current == CSILK_IO_OP_STATE_CANCELLED) {
        atomic_store_explicit(&op->state, CSILK_IO_OP_STATE_RETIRED, memory_order_release);
        return 0;
    }
    return -1;
}

/** @brief Return true if operation is stale relative to current owner generation. */
static inline int
csilk_io_op_is_stale(const csilk_io_op_t* op, uint64_t current_generation)
{
    return op && op->generation != current_generation;
}
/**
 * @brief Close a handle asynchronously.
 * @param[in,out] handle Handle to close.
 * @param[in] cb Callback invoked when closing completes.
 */
void csilk_io_close(csilk_io_handle_t* handle, csilk_io_close_cb cb);

/** @brief OS file-descriptor type (int under io_uring). */
typedef int csilk_io_os_fd_t;
/** @brief File handle type (int file descriptor under io_uring). */
typedef int csilk_io_file_t;

/**
 * @brief Return a human-readable description of an I/O error.
 * @param[in] err Error code (currently ignored).
 * @return Static string "liburing error".
 */
static inline const char*
csilk_io_strerror(int err)
{
    if (err < 0) {
        err = -err;
    }
    if (err == 0) {
        return "Success";
    }
    return strerror(err);
}
/**
 * @brief Check whether a handle is closing or closed.
 * @param[in] handle Handle to query.
 * @return Non-zero if the handle is closing, 0 otherwise.
 */
static inline int
csilk_io_is_closing(const csilk_io_handle_t* handle)
{
    return (handle && (handle->flags & CSILK_IO_HANDLE_CLOSING)) ? 1 : 0;
}

/**
 * @brief Retrieve the underlying OS file descriptor of a handle.
 * @param[in] handle Handle to query.
 * @param[out] fd Receives the file descriptor.
 * @return 0 on success, or a negative error code.
 */
static inline int
csilk_io_fileno(const csilk_io_handle_t* handle, csilk_io_os_fd_t* fd)
{
    if (!handle || !fd || handle->fd < 0) {
        return -1;
    }
    *fd = handle->fd;
    return 0;
}

/**
 * @brief Queue a write of @p nbufs buffers to a stream.
 * @param[in,out] req Write request (owned by caller until callback).
 * @param[in,out] handle Stream to write to.
 * @param[in] bufs Array of buffers to write.
 * @param[in] nbufs Number of buffers in @p bufs.
 * @param[in] cb Completion callback.
 * @return 0 on success, or a negative error code.
 */
int csilk_io_write(csilk_io_write_t*    req,
                   csilk_io_stream_t*   handle,
                   const csilk_io_buf_t bufs[],
                   unsigned int         nbufs,
                   csilk_io_write_cb    cb);

// Forward declaration so csilk_io_timer_cb can use the pointer type.
typedef struct csilk_io_timer_s csilk_io_timer_t;

// Timer callback type (similar to uv_timer_cb)
/**
 * @brief Timer expiration callback type.
 * @param[in,out] handle The timer handle that fired.
 */
typedef void (*csilk_io_timer_cb)(csilk_io_timer_t* handle);

/** @brief Explicit timer operation wrapper for io_uring timer completions/cancels. */
typedef struct csilk_io_timer_op_s {
    csilk_io_op_t     op;
    csilk_io_timer_t* handle;
} csilk_io_timer_op_t;

/** @brief Timer handle. */
struct csilk_io_timer_s {
    CSILK_IO_HANDLE_FIELDS
    csilk_io_timer_cb    cb;   /**< Timer callback (set by csilk_io_timer_start). */
    uint64_t             timeout;
    uint64_t             repeat;
    struct io_uring*     ring; /**< io_uring ring (alias of &loop->ring). */
    csilk_io_timer_op_t* op;   /**< Active op wrapper, or NULL when not started. */
};

/** @brief UDP receive callback.
 * @param[in,out] handle UDP handle that received the datagram.
 * @param[in] nread 0 when the underlying read failed; bytes received otherwise.
 * @param[in] buf  Buffer containing the datagram payload (valid only on return).
 * @param[in] addr Remote address of the sender (may be NULL when nread == 0).
 */
typedef struct csilk_io_udp_s csilk_io_udp_t;
typedef void (*csilk_io_udp_recv_cb)(csilk_io_udp_t*        handle,
                                     size_t                 nread,
                                     const csilk_io_buf_t*  buf,
                                     const struct sockaddr* addr);

/** @brief UDP datagram handle (io_uring: raw socket + provided-buffer-ring
 * multishot recvmsg).
 *
 * Each handle owns a non-blocking datagram socket.  Receive is driven by a
 * single IORING_OP_RECVMSG multishot SQE armed once at csilk_io_udp_recv_start()
 * and re-armed by the CQE dispatcher whenever the kernel stops the multishot
 * stream (cqe->flags & IORING_CQE_F_MORE == 0).  Datagrams are written by the
 * kernel directly into the loop's shared provided-buffer-ring; the user-facing
 * payload is copied into handle->recv_buf before the receive callback fires,
 * so the callback can safely run while the kernel is still in flight.
 *
 * The remote address of the most recently received datagram is cached in
 * `remote_storage` / `remote_len` for csilk_io_udp_send() convenience. */
struct csilk_io_udp_s {
    CSILK_IO_HANDLE_FIELDS
    csilk_io_udp_recv_cb cb;         /**< Receive callback (set by csilk_io_udp_recv_start). */
    csilk_io_timer_t     recv_timer; /**< Timer handle used to poll the socket (legacy fallback). */
    int                  recv_started;    /**< 1 when the poll timer / multishot recv is armed. */
    char                 recv_buf[65536]; /**< Copy destination for user-facing datagram payload. */
    struct sockaddr_storage remote_storage; /**< Dual-stack remote address (IPv4/IPv6). */
    union {
        struct sockaddr_in  v4;
        struct sockaddr_in6 v6;
    } remote;       /**< Remote address of last received datagram. */
    int remote_len; /**< Length of `remote` for sendto (0 when unset). */
    /*
     * The msghdr template must live in stable storage because the kernel
     * reads it at CQE completion time, not at SQE submission time.
     * We keep it here (handle-embedded) so it remains valid across the
     * entire multishot lifetime of the handle.
     */
    struct msghdr msg; /**< Stable msghdr for the in-flight multishot SQE. */
};

typedef struct csilk_io_udp_s csilk_io_udp_t;

/**
 * @brief Initialize a UDP datagram handle on the loop.
 * @param[in,out] loop Event loop that owns the handle.
 * @param[in,out] handle UDP handle to initialize.
 * @return 0 on success, or a negative error code.
 */
int csilk_io_udp_init(csilk_io_loop_t* loop, csilk_io_udp_t* handle);
/**
 * @brief Open an existing UDP socket onto a handle.
 * @param[in,out] handle UDP handle.
 * @param[in] sock Pre-created datagram file descriptor.
 * @return 0 on success, or a negative error code.
 */
int csilk_io_udp_open(csilk_io_udp_t* handle, csilk_io_os_sock_t sock);
/**
 * @brief Bind the handle's socket to an address.
 * @param[in,out] handle UDP handle.
 * @param[in] addr Target address (AF_INET or AF_INET6).
 * @return 0 on success, or a negative error code.
 */
int csilk_io_udp_bind(csilk_io_udp_t* handle, const struct sockaddr* addr);
/**
 * @brief Begin level-triggered datagram polling on the handle.
 * @param[in,out] handle UDP handle (must have been opened or bound).
 * @param[in] cb Receive callback invoked from the loop thread on each datagram.
 * @return 0 on success, or a negative error code.
 */
int csilk_io_udp_recv_start(csilk_io_udp_t* handle, csilk_io_udp_recv_cb cb);
/**
 * @brief Send a datagram synchronously.
 * @param[in,out] handle UDP handle.
 * @param[in] req Unused (kept for API uniformity with the libuv backend; pass NULL).
 * @param[in] bufs Array of datagram fragments to send via sendmsg.
 * @param[in] nbufs Number of fragments in @p bufs.
 * @param[in] addr Destination address (NULL = last received address).
 * @return Number of bytes sent, or a negative error code.
 */
int csilk_io_udp_send(csilk_io_udp_t*        handle,
                      void*                  req,
                      const csilk_io_buf_t   bufs[],
                      unsigned int           nbufs,
                      const struct sockaddr* addr);
/**
 * @brief Stop datagram polling on the handle.
 * @param[in,out] handle UDP handle.
 * @return 0 on success, or a negative error code.
 */
int csilk_io_udp_recv_stop(csilk_io_udp_t* handle);
/**
 * @brief Close the UDP handle and release its socket.
 * @param[in,out] handle UDP handle.
 * @return 0 on success, or a negative error code.
 */
int                             csilk_io_udp_close(csilk_io_udp_t* handle);
typedef struct csilk_io_async_s csilk_io_async_t;

typedef void (*csilk_io_async_cb)(csilk_io_async_t* handle);

/** @brief Async (cross-thread wake-up) handle. */
struct csilk_io_async_s {
    CSILK_IO_HANDLE_FIELDS
    csilk_io_async_cb cb; /**< Callback invoked when signalled. */
    _Atomic(int)
        event_fd; /**< eventfd used to signal the loop (alias of fd). Atomically accessed to avoid TSan data races between send/close threads. */
};

typedef struct csilk_io_signal_s csilk_io_signal_t;
typedef void (*csilk_io_signal_cb)(csilk_io_signal_t* handle, int signum);

/** @brief Signal (POSIX signal) handle. */
struct csilk_io_signal_s {
    CSILK_IO_HANDLE_FIELDS
    csilk_io_signal_cb cb;
    int                signal_fd; /**< Signal file descriptor (alias of fd). */
    int                signum;
};

typedef struct csilk_io_fs_event_s csilk_io_fs_event_t;

/**
 * @brief Filesystem event callback type.
 * @param[in,out] handle The fs-event handle.
 * @param[in] filename Name of the changed path (may be NULL).
 * @param[in] events Bitmask of events that occurred.
 * @param[in] status 0 on success, or a negative error code.
 */
typedef void (*csilk_io_fs_event_cb)(csilk_io_fs_event_t* handle,
                                     const char*          filename,
                                     int                  events,
                                     int                  status);

/** @brief Filesystem event (inotify-style) handle. */
struct csilk_io_fs_event_s {
    CSILK_IO_HANDLE_FIELDS
    csilk_io_fs_event_cb cb;
    char*                path;
};

/** @brief Generic work (thread-pool job) handle. */
typedef struct {
    void* data; /**< Opaque user data. */
} csilk_io_work_t;

typedef struct csilk_io_poll_s csilk_io_poll_t;
typedef void (*csilk_io_poll_cb)(csilk_io_poll_t* handle, int status, int events);

#define CSILK_IO_READABLE 0x01
#define CSILK_IO_WRITABLE 0x02
#define CSILK_IO_DISCONNECT 0x04

struct csilk_io_poll_s {
    CSILK_IO_HANDLE_FIELDS
    csilk_io_poll_cb cb;
    int              events;
};

int csilk_io_poll_init(csilk_io_loop_t* loop, csilk_io_poll_t* handle, int fd);
int csilk_io_poll_init_socket(csilk_io_loop_t*   loop,
                              csilk_io_poll_t*   handle,
                              csilk_io_os_sock_t socket);
int csilk_io_poll_start(csilk_io_poll_t* handle, int events, csilk_io_poll_cb cb);
int csilk_io_poll_stop(csilk_io_poll_t* handle);

#include <time.h>
#include <unistd.h>
/**
 * @brief Return the current monotonic time in nanoseconds.
 * @return Nanoseconds since an arbitrary monotonic epoch.
 */
static inline uint64_t
csilk_io_hrtime(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + ts.tv_nsec;
}
/**
 * @brief Sleep the calling thread for @p ms milliseconds.
 * @param[in] ms Milliseconds to sleep.
 */
static inline void
csilk_io_sleep(unsigned int ms)
{
    usleep(ms * 1000);
}

/** @brief Loop run modes, controlling how long csilk_io_run blocks. */
typedef enum { CSILK_IO_RUN_DEFAULT = 0, CSILK_IO_RUN_ONCE, CSILK_IO_RUN_NOWAIT } csilk_io_run_mode;

/**
 * @brief Run the event loop until it is stopped or has no active work.
 * @param[in,out] loop Loop to run.
 * @param[in] mode Run mode (default, once, or non-blocking).
 * @return 0 when the loop exits, or a negative error code.
 */
int csilk_io_run(csilk_io_loop_t* loop, csilk_io_run_mode mode);

/**
 * @brief Check whether the event loop has active handles or pending requests.
 */
static inline int
csilk_io_loop_alive(const csilk_io_loop_t* loop)
{
    return loop ? loop->active_handles > 0 : 0;
}

/**
 * @brief Initialize a timer handle on a loop.
 * @param[in,out] loop Loop that will own the timer.
 * @param[in,out] handle Timer handle to initialize.
 * @return 0 on success, or a negative error code.
 */
int csilk_io_timer_init(csilk_io_loop_t* loop, csilk_io_timer_t* handle);
/**
 * @brief Start (or restart) a timer.
 * @param[in,out] handle Timer handle.
 * @param[in] cb Callback invoked on each expiration.
 * @param[in] timeout Milliseconds until the first expiration.
 * @param[in] repeat Milliseconds between subsequent expirations (0 = one-shot).
 * @return 0 on success, or a negative error code.
 */
int csilk_io_timer_start(csilk_io_timer_t* handle,
                         csilk_io_timer_cb cb,
                         uint64_t          timeout,
                         uint64_t          repeat);
/**
 * @brief Stop a timer (further expirations are suppressed).
 * @param[in,out] handle Timer handle to stop.
 * @return 0 on success, or a negative error code.
 */
int csilk_io_timer_stop(csilk_io_timer_t* handle);

/**
 * @brief Initialize a filesystem-event handle on a loop.
 * @param[in,out] loop Loop that will own the handle.
 * @param[in,out] handle Handle to initialize.
 * @return 0 on success, or a negative error code.
 */
int csilk_io_fs_event_init(csilk_io_loop_t* loop, csilk_io_fs_event_t* handle);
/**
 * @brief Start watching a path for filesystem events.
 * @param[in,out] handle Handle to start.
 * @param[in] cb Callback invoked on events.
 * @param[in] path Path to watch.
 * @param[in] flags Backend-specific watch flags.
 * @return 0 on success, or a negative error code.
 */
int csilk_io_fs_event_start(csilk_io_fs_event_t* handle,
                            csilk_io_fs_event_cb cb,
                            const char*          path,
                            unsigned int         flags);
/**
 * @brief Stop watching filesystem events.
 * @param[in,out] handle Handle to stop.
 * @return 0 on success, or a negative error code.
 */
int csilk_io_fs_event_stop(csilk_io_fs_event_t* handle);

int      csilk_io_loop_init(csilk_io_loop_t* loop);
int      csilk_io_loop_close(csilk_io_loop_t* loop);
void     csilk_io_stop(csilk_io_loop_t* loop);
uint64_t csilk_io_now(const csilk_io_loop_t* loop);
void     csilk_io_update_time(csilk_io_loop_t* loop);

static inline int
csilk_io_is_active(const csilk_io_handle_t* handle)
{
    return (handle && (handle->flags & CSILK_IO_HANDLE_ACTIVE)) ? 1 : 0;
}

int csilk_io_tcp_init(csilk_io_loop_t* loop, csilk_io_tcp_t* handle);
int csilk_io_tcp_open(csilk_io_tcp_t* handle, csilk_io_os_sock_t sock);
int csilk_io_tcp_bind(csilk_io_tcp_t* handle, const struct sockaddr* addr, unsigned int flags);
int csilk_io_listen(csilk_io_stream_t* stream, int backlog, csilk_io_connection_cb cb);
int csilk_io_accept(csilk_io_stream_t* server, csilk_io_stream_t* client);
int csilk_io_tcp_nodelay(csilk_io_tcp_t* handle, int enable);
int csilk_io_tcp_keepalive(csilk_io_tcp_t* handle, int enable, unsigned int delay);
int csilk_io_tcp_getpeername(const csilk_io_tcp_t* handle, struct sockaddr* name, int* namelen);
int csilk_io_tcp_getsockname(const csilk_io_tcp_t* handle, struct sockaddr* name, int* namelen);
int csilk_io_ip4_addr(const char* ip, int port, struct sockaddr_in* addr);
int csilk_io_ip4_name(const struct sockaddr_in* src, char* dst, size_t size);
int csilk_io_ip6_name(const struct sockaddr_in6* src, char* dst, size_t size);

int csilk_io_read_start(csilk_io_stream_t* stream,
                        csilk_io_alloc_cb  alloc_cb,
                        csilk_io_read_cb   read_cb);
int csilk_io_read_stop(csilk_io_stream_t* stream);

int csilk_io_timer_again(csilk_io_timer_t* handle);

int csilk_io_signal_init(csilk_io_loop_t* loop, csilk_io_signal_t* handle);
int csilk_io_signal_start(csilk_io_signal_t* handle, csilk_io_signal_cb cb, int signum);
int csilk_io_signal_stop(csilk_io_signal_t* handle);

static inline const char*
csilk_io_err_name(int err)
{
    if (err < 0) {
        err = -err;
    }
    if (err == 0) {
        return "OK";
    }
    return strerror(err);
}

#else
#include "csilk/core/sys_io_backend.h"

#endif

#include "csilk/core/sys_io_compat.h"
