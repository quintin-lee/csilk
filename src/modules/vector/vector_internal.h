/**
 * @file vector_internal.h
 * @brief Internal header for SIMD vector distance kernels and HNSW graph structures.
 * @copyright MIT License
 */

#ifndef CSILK_VECTOR_INTERNAL_H
#define CSILK_VECTOR_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include "csilk/core/sync.h"
#include "csilk/core/types.h"

typedef float (*csilk_simd_dist_fn)(const float* a, const float* b, size_t dim);

/** @brief Allocate an aligned buffer (see _csilk_aligned_alloc()). */
CSILK_INTERNAL void* _csilk_aligned_alloc(size_t alignment, size_t size);
/** @brief Free an aligned buffer (see _csilk_aligned_free()). */
CSILK_INTERNAL void _csilk_aligned_free(void* ptr);

/** @brief Cosine distance kernel (1 - cos similarity). */
CSILK_INTERNAL float _csilk_simd_cosine_distance(const float* a, const float* b, size_t dim);
/** @brief Squared L2 distance kernel. */
CSILK_INTERNAL float _csilk_simd_l2_distance(const float* a, const float* b, size_t dim);
/** @brief Negative dot-product kernel. */
CSILK_INTERNAL float _csilk_simd_dot_product(const float* a, const float* b, size_t dim);

typedef struct csilk_hnsw_node_s {
    uint32_t   id;
    char*      doc_id;
    float*     vector;
    int        level;
    uint32_t** neighbors;
    uint16_t*  neighbor_count;
} csilk_hnsw_node_t;

typedef struct {
    csilk_hnsw_node_t** nodes;
    size_t              node_count;
    size_t              node_capacity;
    uint32_t            enter_node_id;
    int                 max_level;
    size_t              dim;
    int                 metric;
    size_t              M;
    size_t              ef_construction;
    size_t              ef_search;
    csilk_simd_dist_fn  dist_fn;
    uint64_t            rng_state;
    csilk_mutex_t       mutex;
    void*               mmap_base;
    size_t              mmap_size;
    int                 is_mmap;
} csilk_hnsw_index_t;

/** @brief Create a new empty HNSW index. */
CSILK_INTERNAL csilk_hnsw_index_t* _csilk_hnsw_index_new(size_t dim, int metric);
/** @brief Free an HNSW index and all its nodes. */
CSILK_INTERNAL void _csilk_hnsw_index_free(csilk_hnsw_index_t* index);
/** @brief Insert a vector into the index under a document id. */
CSILK_INTERNAL int
_csilk_hnsw_insert(csilk_hnsw_index_t* index, const char* doc_id, const float* vector);
/** @brief Approximate nearest-neighbour search using the HNSW graph. */
CSILK_INTERNAL int _csilk_hnsw_search(csilk_hnsw_index_t* index,
                                      const float*        query_vector,
                                      size_t              top_k,
                                      char***             out_doc_ids,
                                      float**             out_scores,
                                      size_t*             out_count);

/** @brief Save HNSW index to a binary snapshot file.
 * @param index Pointer to index to serialize.
 * @param filepath Path to destination file.
 * @return 0 on success, -1 on I/O or parameter error. */
CSILK_INTERNAL int _csilk_hnsw_save(const csilk_hnsw_index_t* index, const char* filepath);

/** @brief Load HNSW index from a binary snapshot file into mutable heap.
 * @param filepath Path to snapshot file.
 * @return Allocated index instance, or NULL on error. */
CSILK_INTERNAL csilk_hnsw_index_t* _csilk_hnsw_load(const char* filepath);

/** @brief Open an existing HNSW index file using zero-copy mmap.
 * @param filepath Path to snapshot file.
 * @return Mapped index instance, or NULL on error. */
CSILK_INTERNAL csilk_hnsw_index_t* _csilk_hnsw_mmap_open(const char* filepath);

enum { HNSW_MAX_LEVEL = 16 };
#define HNSW_MAX_DIM 65536u
#define HNSW_MAX_NODES 1048576u
#define HNSW_MAX_M 512u
#define HNSW_MAX_DOC_LEN 4096u

static inline size_t
_csilk_hnsw_layer_cap(const csilk_hnsw_index_t* index, int level)
{
    return level == 0 ? (index->M * 2) : index->M;
}

CSILK_INTERNAL void _csilk_hnsw_free_node(csilk_hnsw_node_t* n);

#endif /* CSILK_VECTOR_INTERNAL_H */
