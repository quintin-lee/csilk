/**
 * @file wal.h
 * @brief Single shared Write-Ahead Log (WAL) durability, framing, scan, and
 *        async group-commit primitive for csilk modules (MQ, Raft, Workflow).
 * @copyright MIT License
 */

#ifndef CSILK_COMMON_WAL_H
#define CSILK_COMMON_WAL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <sys/uio.h>

#include "csilk/core/types.h"
#include "csilk/messaging/wal_uring.h"

/** @brief Sync durability policy for synchronous WAL handles. */
typedef enum {
    _CSILK_RAFT_WAL_SYNC_ALWAYS = 0,
    _CSILK_RAFT_WAL_SYNC_BATCH = 1,
    _CSILK_RAFT_WAL_SYNC_INTERVAL_MS = 2,
} _csilk_raft_wal_sync_policy_t;

/**
 * @brief Scan callback return codes for _csilk_raft_wal_scan() / _csilk_raft_wal_scan_path().
 *
 *   0  -> record valid; scanner continues from the next offset
 *   1  -> clean EOF reached; stop without truncation
 *  -1  -> corrupt/truncated tail encountered; stop and mark need_truncate
 *  -2  -> fatal error (e.g., OOM); abort scan immediately
 */
typedef int (*_csilk_raft_wal_scan_cb_t)(int fd, uint64_t offset, uint64_t* next_offset, void* ctx);

/** @brief Synchronous / io_uring-accelerated WAL file handle. */
typedef struct {
    int                           fd;
    uint64_t                      file_size;
    size_t                        pending_sync_entries;
    uint64_t                      last_sync_ms;
    uint64_t                      sync_count;
    _csilk_raft_wal_sync_policy_t sync_policy;
    size_t                        sync_batch_size;
    uint32_t                      sync_interval_ms;
    csilk_wal_ring_t*             ring;
} _csilk_raft_wal_t;

/** @brief Opaque handle for an async group-commit WAL writer thread. */
typedef struct _csilk_raft_wal_async_s _csilk_raft_wal_async_t;

/* ── Low-level checksum, I/O & durability helpers ───────────────────────── */
CSILK_INTERNAL uint32_t _csilk_raft_wal_crc32(uint32_t crc, const void* data, size_t len);
CSILK_INTERNAL uint32_t _csilk_raft_wal_fnv1a_init(void);
CSILK_INTERNAL uint32_t _csilk_raft_wal_fnv1a_update(uint32_t hash, const void* data, size_t len);
CSILK_INTERNAL int      _csilk_raft_wal_write_all(int fd, const void* buf, size_t len);
CSILK_INTERNAL int      _csilk_raft_wal_writev_all(int fd, const struct iovec* iov, int iovcnt);
CSILK_INTERNAL int      _csilk_raft_wal_read_all(int fd, void* buf, size_t len);
CSILK_INTERNAL int      _csilk_raft_wal_fsync_fd(int fd);
CSILK_INTERNAL int      _csilk_raft_wal_fsync_dir(const char* file_path);
CSILK_INTERNAL int      _csilk_raft_wal_mkdir_p(const char* dir);
CSILK_INTERNAL int _csilk_raft_wal_write_atomic(const char* path, const void* data, size_t len);
CSILK_INTERNAL uint64_t _csilk_raft_wal_now_ms(void);

/* ── Synchronous / io_uring WAL handle operations ───────────────────────── */
CSILK_INTERNAL void _csilk_raft_wal_handle_init(_csilk_raft_wal_t*            wal,
                                                _csilk_raft_wal_sync_policy_t sync_policy,
                                                size_t                        sync_batch_size,
                                                uint32_t                      sync_interval_ms);
CSILK_INTERNAL int  _csilk_raft_wal_open(_csilk_raft_wal_t* wal, const char* path, int use_uring);
CSILK_INTERNAL void _csilk_raft_wal_close(_csilk_raft_wal_t* wal);
CSILK_INTERNAL int  _csilk_raft_wal_append_iov_fd(
     csilk_wal_ring_t* ring, int fd, off_t offset, const struct iovec* iov, int iovcnt);
CSILK_INTERNAL int _csilk_raft_wal_append_iov(_csilk_raft_wal_t*  wal,
                                              const struct iovec* iov,
                                              int                 iovcnt,
                                              size_t              total_bytes,
                                              uint64_t*           out_offset);
CSILK_INTERNAL int _csilk_raft_wal_sync(_csilk_raft_wal_t* wal);
CSILK_INTERNAL int _csilk_raft_wal_maybe_sync(_csilk_raft_wal_t* wal, uint64_t now_ms);
CSILK_INTERNAL int _csilk_raft_wal_truncate(_csilk_raft_wal_t* wal, uint64_t new_size);
CSILK_INTERNAL int _csilk_raft_wal_scan_fd(int                       fd,
                                           uint64_t*                 out_valid_offset,
                                           int*                      out_need_truncate,
                                           _csilk_raft_wal_scan_cb_t cb,
                                           void*                     ctx);
CSILK_INTERNAL int
_csilk_raft_wal_scan_path(const char* path, _csilk_raft_wal_scan_cb_t cb, void* ctx);

/* ── Shared async group-commit WAL writer ───────────────────────────────── */
CSILK_INTERNAL _csilk_raft_wal_async_t* _csilk_raft_wal_async_new(uint32_t batch_wait_ms);
CSILK_INTERNAL void                     _csilk_raft_wal_async_free(_csilk_raft_wal_async_t* writer);
CSILK_INTERNAL int  _csilk_raft_wal_async_enqueue_fd(_csilk_raft_wal_async_t* writer,
                                                     int                      fd,
                                                     void*                    frame_buf,
                                                     size_t                   len);
CSILK_INTERNAL int  _csilk_raft_wal_async_enqueue_path(_csilk_raft_wal_async_t* writer,
                                                       const char*              path,
                                                       void*                    frame_buf,
                                                       size_t                   len);
CSILK_INTERNAL void _csilk_raft_wal_async_flush(_csilk_raft_wal_async_t* writer);

#endif /* CSILK_COMMON_WAL_H */
