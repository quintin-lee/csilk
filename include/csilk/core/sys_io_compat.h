#pragma once
/**
 * @file sys_io_compat.h
 * @brief Advanced I/O adapters (async, work queue, fs, rusage) for both backends.
 * Included only from sys_io.h. @copyright MIT License
 */

#ifndef CSILK_USE_URING
/**
 * @brief Async wake-up callback type.
 * @param[in,out] handle The async handle that was signalled.
 */
typedef void (*csilk_io_async_cb)(csilk_io_async_t* handle);
/**
 * @brief Initialize an async handle that can wake the loop from another thread.
 * @param[in,out] loop Loop that will own the handle.
 * @param[in,out] async Async handle to initialize.
 * @param[in] async_cb Callback invoked when the handle is signalled.
 * @return 0 on success, or a libuv error code.
 */
static inline int
csilk_io_async_init(csilk_io_loop_t* loop, csilk_io_async_t* async, csilk_io_async_cb async_cb)
{
    return uv_async_init(loop, async, async_cb);
}
/**
 * @brief Signal an async handle, waking its loop.
 * @param[in,out] async Async handle to signal.
 * @return 0 on success, or a libuv error code.
 */
static inline int
csilk_io_async_send(csilk_io_async_t* async)
{
    return uv_async_send(async);
}
#else
/**
 * @brief Initialize an async handle backed by an eventfd.
 * @param[in,out] loop Loop that will own the handle.
 * @param[in,out] async Async handle to initialize.
 * @param[in] async_cb Callback invoked when the handle is signalled.
 * @return 0 on success, or a negative error code.
 */
int csilk_io_async_init(csilk_io_loop_t* loop, csilk_io_async_t* async, csilk_io_async_cb async_cb);

/**
 * @brief Signal an async handle, waking its loop.
 * @param[in,out] async Async handle to signal.
 * @return 0 on success.
 */
int csilk_io_async_send(csilk_io_async_t* async);
#endif

#ifndef CSILK_USE_URING
/**
 * @brief Work callback type, run on a thread-pool worker.
 * @param[in,out] req The work request being executed.
 */
typedef void (*csilk_io_work_cb)(csilk_io_work_t* req);
/**
 * @brief Completion callback type, run on the loop thread after work finishes.
 * @param[in,out] req The work request that completed.
 * @param[in] status 0 on success, or a negative error code.
 */
typedef void (*csilk_io_after_work_cb)(csilk_io_work_t* req, int status);
/**
 * @brief Queue a function to run on the libuv thread pool.
 * @param[in,out] loop Loop that runs the completion callback.
 * @param[in,out] req Work request (owned by caller until after-work callback).
 * @param[in] work_cb Function executed on a worker thread.
 * @param[in] after_work_cb Function executed on the loop thread afterwards.
 * @return 0 on success, or a libuv error code.
 */
static inline int
csilk_io_queue_work(csilk_io_loop_t*       loop,
                    csilk_io_work_t*       req,
                    csilk_io_work_cb       work_cb,
                    csilk_io_after_work_cb after_work_cb)
{
    return uv_queue_work(loop, req, work_cb, after_work_cb);
}
#else
/**
 * @brief Work callback type, run on a thread-pool worker.
 * @param[in,out] req The work request being executed.
 */
typedef void (*csilk_io_work_cb)(csilk_io_work_t* req);
/**
 * @brief Completion callback type, run after work finishes.
 * @param[in,out] req The work request that completed.
 * @param[in] status 0 on success, or a negative error code.
 */
typedef void (*csilk_io_after_work_cb)(csilk_io_work_t* req, int status);

/**
 * @brief Internal uring worker-queue entry point.
 * @param[in,out] req Work request.
 * @param[in] work_cb Function executed on a worker thread.
 * @param[in] after_work_cb Function executed after work finishes.
 * @return 0 on success, or a negative error code.
 */
extern int _csilk_uring_queue_work(csilk_io_work_t*       req,
                                   csilk_io_work_cb       work_cb,
                                   csilk_io_after_work_cb after_work_cb);

/**
 * @brief Queue a function to run on the uring worker pool.
 * @param[in,out] loop Loop that runs the completion callback (unused).
 * @param[in,out] req Work request (owned by caller until after-work callback).
 * @param[in] work_cb Function executed on a worker thread.
 * @param[in] after_work_cb Function executed after work finishes.
 * @return 0 on success, or a negative error code.
 */
static inline int
csilk_io_queue_work(csilk_io_loop_t*       loop,
                    csilk_io_work_t*       req,
                    csilk_io_work_cb       work_cb,
                    csilk_io_after_work_cb after_work_cb)
{
    (void)loop;
    return _csilk_uring_queue_work(req, work_cb, after_work_cb);
}
#endif

#ifndef CSILK_USE_URING
/** @brief Filesystem request type (libuv fs request). */
typedef uv_fs_t csilk_io_fs_t;

/** @brief File handle type (libuv file descriptor). */
typedef uv_file csilk_io_file_t;

/** @brief Alias of uv_close. */
#define csilk_io_close uv_close
/** @brief Generic handle type (libuv handle). */
typedef uv_handle_t csilk_io_handle_t;
/** @brief Close callback type (libuv close callback). */
typedef uv_close_cb csilk_io_close_cb;

/** @brief Alias of uv_resident_set_memory. */
#define csilk_io_resident_set_memory uv_resident_set_memory
/** @brief Resource-usage snapshot type (libuv rusage). */
typedef uv_rusage_t csilk_io_rusage_t;
/** @brief Alias of uv_getrusage. */
#define csilk_io_getrusage uv_getrusage
/** @brief Alias of uv_strerror. */
static inline const char*
_csilk_uv_strerror(int err)
{
    return err == 0 ? "Success" : uv_strerror(err);
}
#define csilk_io_strerror _csilk_uv_strerror

/** @brief Alias of uv_is_closing. */
#define csilk_io_is_closing uv_is_closing
/** @brief Alias of uv_fileno. */
#define csilk_io_fileno uv_fileno
/** @brief OS file-descriptor type (libuv os fd). */
typedef uv_os_fd_t csilk_io_os_fd_t;

/** @brief Alias of uv_write. */
#define csilk_io_write uv_write
/** @brief Write request type (libuv write request). */
typedef uv_write_t csilk_io_write_t;
/** @brief Stream handle type (libuv stream). */
typedef uv_stream_t csilk_io_stream_t;
/** @brief Write completion callback type (libuv write callback). */
typedef uv_write_cb csilk_io_write_cb;

/** @brief Alias of uv_buf_t. */
#define csilk_io_buf_t uv_buf_t
/** @brief Alias of uv_buf_init. */
#define csilk_io_buf_init uv_buf_init

/** @brief File stat structure type (libuv stat). */
#define csilk_io_stat_t uv_stat_t
/** @brief Alias of uv_fs_fstat. */
#define csilk_io_fs_fstat uv_fs_fstat

/** @brief Alias of uv_fs_open. */
#define csilk_io_fs_open uv_fs_open
/** @brief Alias of uv_fs_close. */
#define csilk_io_fs_close uv_fs_close
/** @brief Alias of uv_fs_read. */
#define csilk_io_fs_read uv_fs_read
/** @brief Alias of uv_fs_write. */
#define csilk_io_fs_write uv_fs_write
/** @brief Alias of uv_fs_fsync. */
#define csilk_io_fs_fsync uv_fs_fsync
/** @brief Alias of uv_fs_sendfile. */
#define csilk_io_fs_sendfile uv_fs_sendfile
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/uio.h>
/** @brief Filesystem request carrying a result, stat, and user data. */
typedef struct {
    ssize_t     result;  /**< Result/error of the last fs operation. */
    struct stat statbuf; /**< Stat buffer populated by fstat. */
    void*       data;    /**< Opaque user data. */
} csilk_io_fs_t;
/**
 * @brief Open a file synchronously via the kernel (used by the uring backend).
 * @param[in,out] loop Loop that owns the request (unused).
 * @param[in,out] req Request to populate with the result.
 * @param[in] path Path to open.
 * @param[in] flags POSIX open flags.
 * @param[in] mode Permission bits for newly created files.
 * @param[in] cb Unused callback parameter (kept for API compatibility).
 * @return The resulting file descriptor (or negative errno).
 */
static inline int
csilk_io_fs_open(
    csilk_io_loop_t* loop, csilk_io_fs_t* req, const char* path, int flags, int mode, void* cb)
{
    req->result = open(path, flags, mode);
    return req->result;
}
/**
 * @brief Close a file descriptor.
 * @param[in,out] loop Loop that owns the request (unused).
 * @param[in,out] req Request to populate with the result.
 * @param[in] fd File descriptor to close.
 * @param[in] cb Unused callback parameter (kept for API compatibility).
 * @return 0 on success, or a negative errno.
 */
static inline int
csilk_io_fs_close(csilk_io_loop_t* loop, csilk_io_fs_t* req, int fd, void* cb)
{
    req->result = close(fd);
    return req->result;
}
/**
 * @brief Read from a file descriptor into @p nbufs buffers at @p offset.
 * @param[in,out] loop Loop that owns the request (unused).
 * @param[in,out] req Request to populate with the result.
 * @param[in] fd File descriptor to read from.
 * @param[in] bufs Array of I/O buffers to fill.
 * @param[in] nbufs Number of buffers.
 * @param[in] offset Byte offset (negative = current position via preadv semantics).
 * @param[in] cb Unused callback parameter (kept for API compatibility).
 * @return Number of bytes read, or a negative errno.
 */
static inline int
csilk_io_fs_read(csilk_io_loop_t*     loop,
                 csilk_io_fs_t*       req,
                 int                  fd,
                 const csilk_io_buf_t bufs[],
                 unsigned int         nbufs,
                 int64_t              offset,
                 void*                cb)
{
    req->result = preadv(fd, (const struct iovec*)bufs, nbufs, offset);
    return req->result;
}
/**
 * @brief Write @p nbufs buffers to a file descriptor at @p offset.
 * @param[in,out] loop Loop that owns the request (unused).
 * @param[in,out] req Request to populate with the result.
 * @param[in] fd File descriptor to write to.
 * @param[in] bufs Array of I/O buffers to write.
 * @param[in] nbufs Number of buffers.
 * @param[in] offset Byte offset (-1 = current position).
 * @param[in] cb Unused callback parameter (kept for API compatibility).
 * @return Number of bytes written, or a negative errno.
 */
static inline int
csilk_io_fs_write(csilk_io_loop_t*     loop,
                  csilk_io_fs_t*       req,
                  int                  fd,
                  const csilk_io_buf_t bufs[],
                  unsigned int         nbufs,
                  int64_t              offset,
                  void*                cb)
{
    if (offset == -1) {
        req->result = writev(fd, (const struct iovec*)bufs, nbufs);
    } else {
        req->result = pwritev(fd, (const struct iovec*)bufs, nbufs, offset);
    }
    return req->result;
}
/**
 * @brief Flush a file descriptor's data to stable storage.
 * @param[in,out] loop Loop that owns the request (unused).
 * @param[in,out] req Request to populate with the result.
 * @param[in] fd File descriptor to sync.
 * @param[in] cb Unused callback parameter (kept for API compatibility).
 * @return 0 on success, or a negative errno.
 */
static inline int
csilk_io_fs_fsync(csilk_io_loop_t* loop, csilk_io_fs_t* req, int fd, void* cb)
{
    req->result = fsync(fd);
    return req->result;
}

#include <sys/stat.h>
/** @brief File stat structure type (struct stat). */
typedef struct stat csilk_io_stat_t;

/**
 * @brief Populate @p req->statbuf with the stat of @p fd.
 * @param[in,out] loop Loop that owns the request (unused).
 * @param[in,out] req Request whose statbuf is filled.
 * @param[in] fd File descriptor to stat.
 * @param[in] cb Unused callback parameter (kept for API compatibility).
 * @return 0 on success, or a negative errno.
 */
static inline int
csilk_io_fs_fstat(csilk_io_loop_t* loop, csilk_io_fs_t* req, int fd, void* cb)
{
    req->result = fstat(fd, &req->statbuf);
    return req->result;
}

/**
 * @brief Copy data from @p in_fd to @p out_fd using sendfile.
 * @param[in,out] loop Loop that owns the request (unused).
 * @param[in,out] req Request to populate with the result.
 * @param[in] out_fd Destination file descriptor.
 * @param[in] in_fd Source file descriptor.
 * @param[in] in_offset Offset into the source (negative = current position).
 * @param[in] length Number of bytes to transfer.
 * @param[in] cb Unused callback parameter (kept for API compatibility).
 * @return Number of bytes transferred, or a negative errno.
 */
int csilk_io_fs_sendfile(csilk_io_loop_t* loop,
                         csilk_io_fs_t*   req,
                         int              out_fd,
                         int              in_fd,
                         int64_t          in_offset,
                         size_t           length,
                         void*            cb);

#endif

#ifndef CSILK_USE_URING
/** @brief Alias of uv_fs_req_cleanup. */
#define csilk_io_fs_req_cleanup uv_fs_req_cleanup
#else
/**
 * @brief Release any resources held by a filesystem request.
 * @param[in,out] req Request to clean up (no-op under io_uring).
 */
static inline void
csilk_io_fs_req_cleanup(csilk_io_fs_t* req)
{
}
#endif

#ifndef CSILK_USE_URING
/** @brief Alias of uv_default_loop. */
#define csilk_io_default_loop uv_default_loop
/** @brief Alias of uv_resident_set_memory. */
#define csilk_io_resident_set_memory uv_resident_set_memory
/** @brief Resource-usage snapshot type (libuv rusage). */
typedef uv_rusage_t csilk_io_rusage_t;
/** @brief Alias of uv_getrusage. */
#define csilk_io_getrusage uv_getrusage
#else
/**
 * @brief Return the process-wide default loop.
 * @return Pointer to the default loop instance.
 */
csilk_io_loop_t* csilk_io_default_loop(void);
#include <sys/resource.h>
/** @brief Resource-usage snapshot type (struct rusage). */
typedef struct rusage csilk_io_rusage_t;
/**
 * @brief Query the resident set size of the current process.
 * @param[out] rss Receives the RSS in bytes (set to 0 under io_uring).
 * @return 0 on success (always succeeds under io_uring).
 */
static inline int
csilk_io_resident_set_memory(size_t* rss)
{
    if (!rss) {
        return -1;
    }
    FILE* f = fopen("/proc/self/statm", "r");
    if (!f) {
        *rss = 0;
        return 0;
    }
    long pages = 0, resident = 0;
    if (fscanf(f, "%ld %ld", &pages, &resident) == 2) {
        long page_size = sysconf(_SC_PAGESIZE);
        *rss = (size_t)(resident * (page_size > 0 ? page_size : 4096));
    } else {
        *rss = 0;
    }
    fclose(f);
    return 0;
}
/**
 * @brief Retrieve resource usage for the current process.
 * @param[out] rusage Receives the rusage snapshot.
 * @return 0 on success, or a negative errno.
 */
static inline int
csilk_io_getrusage(csilk_io_rusage_t* rusage)
{
    return getrusage(RUSAGE_SELF, rusage);
}
#endif
