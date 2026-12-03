/**
 * @file mq_wal_async.h
 * @brief Write-Ahead Log (WAL) hashing and async group-commit helper for csilk_mq.
 * @copyright MIT License
 */

#ifndef CSILK_MQ_WAL_ASYNC_H
#define CSILK_MQ_WAL_ASYNC_H

#include <stddef.h>
#include <stdint.h>

#include "csilk/core/types.h"

/** @brief Opaque handle for an async group-commit WAL writer thread. */
typedef struct _csilk_wal_async_s _csilk_wal_async_t;

/* ── Checksum helpers ───────────────────────────────────────────────────── */
CSILK_INTERNAL uint32_t _csilk_wal_fnv1a_init(void);
CSILK_INTERNAL uint32_t _csilk_wal_fnv1a_update(uint32_t hash, const void* data, size_t len);

/* ── Async group-commit WAL writer ──────────────────────────────────────── */
CSILK_INTERNAL _csilk_wal_async_t* _csilk_wal_async_new(uint32_t batch_wait_ms);
CSILK_INTERNAL void                _csilk_wal_async_free(_csilk_wal_async_t* writer);
CSILK_INTERNAL int
_csilk_wal_async_enqueue_fd(_csilk_wal_async_t* writer, int fd, void* frame_buf, size_t len);
/** @brief Flush all queued frames; returns 0, or -1 if any write/fsync failed. */
CSILK_INTERNAL int  _csilk_wal_async_flush_ex(_csilk_wal_async_t* writer);
CSILK_INTERNAL void _csilk_wal_async_flush(_csilk_wal_async_t* writer);

#endif /* CSILK_MQ_WAL_ASYNC_H */
