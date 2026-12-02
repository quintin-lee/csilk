#pragma once
/**
 * @file wal.h
 * @brief Public SPI for the csilk_mq async group-commit WAL and checksum helpers.
 *
 * Exposes CSILK_CAP_WAL_ASYNC_OPS via csilk_plugin_get_capability() so
 * downstream packages (e.g., consensus or workflow layers) can reuse the
 * group-commit WAL writer and FNV-1a checksum helpers without depending on
 * csilk_mq internal headers.
 *
 * @copyright MIT License
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** @brief Standard capability key published by csilk_mq (csilk_wal_async_ops_t). */
#define CSILK_CAP_WAL_ASYNC_OPS "csilk.mq.wal_async_ops"

/** @brief Opaque handle for an async group-commit WAL writer thread. */
typedef struct _csilk_wal_async_s csilk_wal_async_t;

#ifndef CSILK_WAL_ASYNC_OPS_DEFINED
#define CSILK_WAL_ASYNC_OPS_DEFINED
/**
 * @brief Async group-commit WAL operations table published via CSILK_CAP_WAL_ASYNC_OPS.
 */
typedef struct {
    /** @brief Return initial FNV-1a 32-bit offset basis. */
    uint32_t (*fnv1a_init)(void);
    /** @brief Update an FNV-1a 32-bit hash over @p data[0..len). */
    uint32_t (*fnv1a_update)(uint32_t hash, const void* data, size_t len);
    /** @brief Start an async group-commit WAL writer with @p batch_wait_ms window. */
    csilk_wal_async_t* (*async_new)(uint32_t batch_wait_ms);
    /** @brief Stop, flush, and free an async WAL writer. */
    void (*async_free)(csilk_wal_async_t* writer);
    /** @brief Enqueue an owned heap @p frame_buf of @p len bytes for write to @p fd. */
    int (*async_enqueue_fd)(csilk_wal_async_t* writer, int fd, void* frame_buf, size_t len);
    /** @brief Flush all queued WAL frames to disk synchronously. */
    void (*async_flush)(csilk_wal_async_t* writer);
} csilk_wal_async_ops_t;
#endif

#ifdef __cplusplus
}
#endif
