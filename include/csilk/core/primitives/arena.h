#pragma once
/**
 * @file arena.h
 * @brief Arena (bump) allocator public API.
 *
 * Base-layer primitive with no dependency on the server / request context.
 * Previously declared in csilk/core/server/server.h, which still includes
 * this header for source compatibility.
 *
 * @copyright MIT License
 */

#include <stddef.h>

#include "csilk/core/types.h"

/**
 * @brief Create a new arena allocator.
 *
 * The arena allocates memory in fixed-size chunks and hands out bump-allocated
 * blocks.  When the current chunk is exhausted a new one is allocated.
 *
 * @param default_chunk_size  Initial chunk size in bytes.  Pass 0 for a
 *                            sensible default (typically 4–8 KB).
 * @return Pointer to the new arena, or NULL if malloc fails.
 */
csilk_arena_t* csilk_arena_new(size_t default_chunk_size);

/**
 * @brief Allocate memory from an arena (uninitialized bump allocation).
 *
 * The returned memory is valid until csilk_arena_free, csilk_arena_reset, or
 * csilk_ctx_cleanup.  No individual free() is required. Note that memory
 * returned is NOT guaranteed to be zero-initialised when chunks are reused.
 * Use csilk_arena_calloc() if zero-initialisation is required.
 *
 * @param arena  The arena allocator.
 * @param size   Number of bytes to allocate.
 * @return Pointer to the allocated block (always suitably aligned), or NULL
 *         if the allocation failed.
 */
void* csilk_arena_alloc(csilk_arena_t* arena, size_t size);

/**
 * @brief Allocate zero-initialised memory for an array from an arena.
 *
 * Allocates @p count * @p size bytes from the arena and sets all bytes to 0.
 *
 * @param arena The arena allocator.
 * @param count Number of elements.
 * @param size  Size of each element in bytes.
 * @return Pointer to the zero-initialised block, or NULL on allocation failure / overflow.
 */
void* csilk_arena_calloc(csilk_arena_t* arena, size_t count, size_t size);

/**
 * @brief Duplicate a NUL-terminated string using the arena allocator.
 *
 * @param arena  The arena allocator.
 * @param s      Source string to duplicate.  Must be NUL-terminated.
 * @return A copy of @p s allocated from @p arena, or NULL on allocation
 *         failure.  If @p s is NULL the behaviour is undefined.
 */
char* csilk_arena_strdup(csilk_arena_t* arena, const char* s);

/**
 * @brief Duplicate @p n bytes of a string using the arena allocator.
 *
 * @param arena  The arena allocator.
 * @param s      Source string to duplicate.
 * @param n      Number of bytes to copy.
 * @return A copy of @p n bytes of @p s allocated from @p arena, or NULL on
 *         allocation failure.  If @p s is NULL the behaviour is undefined.
 */
char* csilk_arena_strndup(csilk_arena_t* arena, const char* s, size_t n);

/**
 * @brief Free all memory chunks owned by the arena.
 *
 * After this call the arena pointer is invalid and must not be used again.
 *
 * @param arena  The arena allocator to destroy.
 */
void csilk_arena_free(csilk_arena_t* arena);

/**
 * @brief Reset the arena without freeing its chunks.
 *
 * The arena can be reused after a reset — subsequent allocations reuse
 * the existing chunk memory.  Useful for pooling arenas across requests
 * to reduce malloc pressure.
 *
 * @param arena  The arena allocator to reset.
 */
void csilk_arena_reset(csilk_arena_t* arena);

/**
 * @brief Enable or disable 64-byte alignment for an arena.
 *
 * When enabled, all subsequent allocations from this arena will be aligned
 * to a 64-byte boundary (cache line).  This is useful for preventing false
 * sharing in high-concurrency environments but increases memory overhead.
 *
 * @param arena   The arena allocator.
 * @param enabled Non-zero to enable 64-byte alignment, 0 for default 8-byte.
 */
void csilk_arena_set_alignment(csilk_arena_t* arena, int enabled);

/** @brief Get arena allocator usage statistics.
 *  @param arena            The arena allocator.
 *  @param[out] total_size  Pointer to receive total allocated bytes (may be NULL).
 *  @param[out] total_used  Pointer to receive bytes actually used (may be NULL). */
void csilk_arena_get_stats(csilk_arena_t* arena, size_t* total_size, size_t* total_used);

/** @brief Check whether a pointer was allocated from this arena.
 *  @param arena  The arena allocator.
 *  @param ptr    Pointer to test.
 *  @return 1 if ptr is contained within arena chunks, 0 otherwise. */
int csilk_arena_contains(const csilk_arena_t* arena, const void* ptr);

/** @brief Set maximum total allocated bytes for this arena.
 *  @param arena     The arena allocator.
 *  @param max_bytes Maximum allowed bytes (0 = unlimited).
 *  @return 0 on success, -1 if arena is NULL. */
int csilk_arena_set_max_bytes(csilk_arena_t* arena, size_t max_bytes);
