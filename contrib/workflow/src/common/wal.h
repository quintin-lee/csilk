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

/**
 * @brief Scan callback return codes for _csilk_wf_wal_scan() / _csilk_wf_wal_scan_path().
 *
 *   0  -> record valid; scanner continues from the next offset
 *   1  -> clean EOF reached; stop without truncation
 *  -1  -> corrupt/truncated tail encountered; stop and mark need_truncate
 *  -2  -> fatal error (e.g., OOM); abort scan immediately
 */
typedef int (*_csilk_wf_wal_scan_cb_t)(int fd, uint64_t offset, uint64_t* next_offset, void* ctx);

/** @brief Opaque handle for an async group-commit WAL writer thread. */
typedef struct _csilk_wf_wal_async_s _csilk_wf_wal_async_t;

/* ── Low-level checksum, I/O & durability helpers ───────────────────────── */
CSILK_INTERNAL uint32_t _csilk_wf_wal_crc32(uint32_t crc, const void* data, size_t len);
CSILK_INTERNAL uint32_t _csilk_wf_wal_fnv1a_init(void);
CSILK_INTERNAL uint32_t _csilk_wf_wal_fnv1a_update(uint32_t hash, const void* data, size_t len);
CSILK_INTERNAL int      _csilk_wf_wal_write_all(int fd, const void* buf, size_t len);
CSILK_INTERNAL int      _csilk_wf_wal_writev_all(int fd, const struct iovec* iov, int iovcnt);
CSILK_INTERNAL int      _csilk_wf_wal_read_all(int fd, void* buf, size_t len);
CSILK_INTERNAL int      _csilk_wf_wal_fsync_fd(int fd);
CSILK_INTERNAL int      _csilk_wf_wal_fsync_dir(const char* file_path);
CSILK_INTERNAL int      _csilk_wf_wal_mkdir_p(const char* dir);
CSILK_INTERNAL int      _csilk_wf_wal_write_atomic(const char* path, const void* data, size_t len);
CSILK_INTERNAL uint64_t _csilk_wf_wal_now_ms(void);

CSILK_INTERNAL int _csilk_wf_wal_scan_fd(int                     fd,
                                         uint64_t*               out_valid_offset,
                                         int*                    out_need_truncate,
                                         _csilk_wf_wal_scan_cb_t cb,
                                         void*                   ctx);
CSILK_INTERNAL int _csilk_wf_wal_scan_path(const char* path, _csilk_wf_wal_scan_cb_t cb, void* ctx);

/* ── Shared async group-commit WAL writer ───────────────────────────────── */
CSILK_INTERNAL _csilk_wf_wal_async_t* _csilk_wf_wal_async_new(uint32_t batch_wait_ms);
CSILK_INTERNAL void                   _csilk_wf_wal_async_free(_csilk_wf_wal_async_t* writer);
CSILK_INTERNAL int
_csilk_wf_wal_async_enqueue_fd(_csilk_wf_wal_async_t* writer, int fd, void* frame_buf, size_t len);
CSILK_INTERNAL int  _csilk_wf_wal_async_enqueue_path(_csilk_wf_wal_async_t* writer,
                                                     const char*            path,
                                                     void*                  frame_buf,
                                                     size_t                 len);
CSILK_INTERNAL void _csilk_wf_wal_async_flush(_csilk_wf_wal_async_t* writer);

#endif /* CSILK_COMMON_WAL_H */
