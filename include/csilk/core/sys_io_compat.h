#pragma once
/**
 * @file sys_io_compat.h
 * @brief Advanced I/O adapters (async, work queue, fs, rusage) for libuv.
 * Included only from sys_io.h. @copyright MIT License
 */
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
/** @brief Alias of uv_fs_req_cleanup. */
#define csilk_io_fs_req_cleanup uv_fs_req_cleanup
/** @brief Alias of uv_default_loop. */
#define csilk_io_default_loop uv_default_loop
/** @brief Alias of uv_resident_set_memory. */
#define csilk_io_resident_set_memory uv_resident_set_memory
/** @brief Resource-usage snapshot type (libuv rusage). */
typedef uv_rusage_t csilk_io_rusage_t;
/** @brief Alias of uv_getrusage. */
#define csilk_io_getrusage uv_getrusage
