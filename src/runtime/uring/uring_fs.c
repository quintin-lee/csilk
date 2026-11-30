/**
 * @file uring_fs.c
 * @brief Filesystem I/O helpers for the io_uring backend.
 *
 * Provides a zero-copy sendfile path used to stream a file descriptor's
 * contents to a socket, chunked to keep the TCP window well-fed and to avoid
 * blocking on a full socket buffer. Degrades to a stub that returns -1 on
 * platforms without sendfile(2).
 *
 * @copyright MIT License
 */

#include "csilk/core/sys_io.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __linux__
#include <poll.h>
#include <sys/inotify.h>
#include <sys/sendfile.h>
#endif
#ifdef CSILK_USE_URING
#include "runtime/uring/uring_internal.h"
#endif

/**
 * @brief Send file contents to a socket using sendfile, with a completion cb.
 * @param[in] loop       Event loop (unused; kept for API symmetry).
 * @param[in] req        FS request; its result field receives bytes sent.
 * @param[in] out_fd     Destination socket/file descriptor.
 * @param[in] in_fd      Source file descriptor to read from.
 * @param[in] in_offset  Starting byte offset within in_fd.
 * @param[in] length     Total number of bytes to transfer.
 * @param[in] cb         Optional callback invoked with req on success/zero-len.
 * @return 0 if at least one byte was sent and the callback (if any) fired, -1
 *         on error or zero progress; length==0 short-circuits to 0.
 * @note Transfers in 2 MB chunks and retries on EAGAIN/EINTR. On Linux uses
 *       sendfile(2); on other platforms always returns -1.
 */
int
csilk_io_fs_sendfile(csilk_io_loop_t* loop,
                     csilk_io_fs_t*   req,
                     int              out_fd,
                     int              in_fd,
                     int64_t          in_offset,
                     size_t           length,
                     void*            cb)
{
    (void)loop;
#ifdef __linux__
    if (req == NULL) {
        return -1;
    }
    if (length == 0) {
        req->result = 0;
        if (cb) {
            void (*callback)(csilk_io_fs_t*) = (void (*)(csilk_io_fs_t*))cb;
            callback(req);
        }
        return 0;
    }

    off_t        offset = in_offset;
    ssize_t      total_sent = 0;
    size_t       remaining = length;
    const size_t CHUNK_SIZE = 2 * 1024 * 1024; // 2MB chunking for optimal TCP windowing

    while (remaining > 0) {
        size_t  to_send = (remaining > CHUNK_SIZE) ? CHUNK_SIZE : remaining;
        ssize_t sent = sendfile(out_fd, in_fd, &offset, to_send);
        if (sent > 0) {
            total_sent += sent;
            remaining -= (size_t)sent;
        } else if (sent < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                struct pollfd pfd = {.fd = out_fd, .events = POLLOUT, .revents = 0};
                int           pr = poll(&pfd, 1, 100);
                if (pr > 0 && (pfd.revents & POLLOUT)) {
                    continue;
                }
            }
            break;
        } else {
            /* EOF reached prematurely */
            break;
        }
    }

    req->result = total_sent;
    if (total_sent > 0) {
        if (cb) {
            void (*callback)(csilk_io_fs_t*) = (void (*)(csilk_io_fs_t*))cb;
            callback(req);
        }
        return 0;
    }
    return -1;
#else
    (void)req;
    (void)out_fd;
    (void)in_fd;
    (void)in_offset;
    (void)length;
    (void)cb;
    return -1;
#endif
}

int
csilk_io_fs_event_init(csilk_io_loop_t* loop, csilk_io_fs_event_t* handle)
{
    if (!handle) {
        return -1;
    }
    memset(handle, 0, sizeof(*handle));
    handle->type = CSILK_IO_HANDLE_FS_EVENT;
#ifdef CSILK_USE_URING
    handle->loop = loop ? loop : csilk_io_default_loop();
#else
    handle->loop = loop;
#endif
    handle->fd = -1;
    handle->generation = 1;
    return 0;
}

int
csilk_io_fs_event_start(csilk_io_fs_event_t* handle,
                        csilk_io_fs_event_cb cb,
                        const char*          path,
                        unsigned int         flags)
{
    (void)flags;
    if (!handle || !path || path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
#if defined(__linux__) && defined(CSILK_USE_URING)
    if (handle->flags & CSILK_IO_HANDLE_ACTIVE) {
        csilk_io_fs_event_stop(handle);
    }
    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (ifd < 0) {
        return -1;
    }
    uint32_t mask = IN_MODIFY | IN_ATTRIB | IN_CLOSE_WRITE | IN_MOVED_TO | IN_MOVED_FROM |
                    IN_CREATE | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF;
    if (inotify_add_watch(ifd, path, mask) < 0) {
        int saved_errno = errno;
        close(ifd);
        errno = saved_errno;
        return -1;
    }
    char* path_copy = strdup(path);
    if (!path_copy) {
        int saved_errno = errno;
        close(ifd);
        errno = saved_errno;
        return -1;
    }

    csilk_io_loop_t* loop = handle->loop ? handle->loop : csilk_io_default_loop();
    handle->loop = loop;
    handle->fd = ifd;
    handle->cb = cb;
    handle->path = path_copy;
    handle->flags |= CSILK_IO_HANDLE_ACTIVE;
    handle->generation++;

    if (loop) {
        loop->active_handles++;
        struct io_uring_sqe* sqe = uring_get_sqe_or_submit(&loop->ring);
        if (sqe) {
            io_uring_prep_poll_add(sqe, ifd, POLLIN);
            io_uring_sqe_set_data64(
                sqe, uring_encode_handle_data(URING_OP_FS_EVENT, (csilk_io_handle_t*)handle));
            io_uring_submit(&loop->ring);
        }
    }
    return 0;
#else
    (void)cb;
    errno = ENOTSUP;
    return -1;
#endif
}

int
csilk_io_fs_event_stop(csilk_io_fs_event_t* handle)
{
    if (!handle) {
        return -1;
    }
#ifdef CSILK_USE_URING
    if (handle->flags & CSILK_IO_HANDLE_ACTIVE) {
        handle->flags &= ~CSILK_IO_HANDLE_ACTIVE;
        if (handle->loop && handle->loop->active_handles > 0) {
            handle->loop->active_handles--;
        }
    }
    handle->generation++;
    if (handle->fd >= 0) {
        close(handle->fd);
        handle->fd = -1;
    }
#endif
    if (handle->path) {
        free(handle->path);
        handle->path = NULL;
    }
    handle->cb = NULL;
    return 0;
}
