/**
 * @file header_map_types.h
 * @brief Concrete layouts of the header / key-value hash maps.
 *
 * Split out of ctx_internal.h so the base layer (src/base/header_map.c)
 * can implement the maps without seeing the csilk_ctx_s layout.  Map
 * writers take an explicit csilk_arena_t*; see base/header_map.h.
 *
 * @copyright MIT License
 */

#ifndef CSILK_HEADER_MAP_TYPES_H
#define CSILK_HEADER_MAP_TYPES_H

#include "internal/internal.h"

/**
 * @brief A single HTTP header stored as a node in a chained hash table.
 */
struct csilk_header_s {
    char*                  key;
    char*                  value;
    size_t                 key_len;
    size_t                 value_len;
    uint32_t               hash;
    csilk_header_id_t      id;
    struct csilk_header_s* next;
};
typedef struct csilk_header_s csilk_header_t;

#ifndef CSILK_HEADER_BUCKETS
#define CSILK_HEADER_BUCKETS 16
#endif

#ifndef CSILK_KV_BUCKETS
#define CSILK_KV_BUCKETS 16
#endif

/**
 * @brief A lightweight chained hash table for query and form key-value pairs (no interned header slots).
 */
struct csilk_kv_map_s {
    csilk_header_t* buckets
        [CSILK_KV_BUCKETS]; /**< Chained hash buckets for key-value entries (16 slots = 128B) */
    uint8_t used;           /**< Set to 1 by map writers; lets cleanup skip zeroing */
};
typedef struct csilk_kv_map_s csilk_kv_map_t;

/**
 * @brief A fixed-size chained hash table with direct O(1) slots for interned HTTP headers.
 *
 * Nodes, keys and values are ALL arena-allocated by the map writers
 * (map_set_view/map_set/map_add in header_map.c), so csilk_arena_reset()
 * reclaims everything — cleanup only needs to clear the bucket head
 * pointers of maps that were actually written this request.
 */
struct csilk_header_map_s {
    csilk_header_t* known[CSILK_HDR_MAX_KNOWN]; /**< O(1) direct slot array for interned headers */
    csilk_header_t*
             buckets[CSILK_HEADER_BUCKETS]; /**< Chained hash buckets for all / custom headers */
    uint16_t count;                         /**< Number of header entries in map */
    uint8_t  used; /**< Set to 1 by map writers; lets cleanup skip zeroing */
};
typedef struct csilk_header_map_s csilk_header_map_t;

#endif /* CSILK_HEADER_MAP_TYPES_H */
