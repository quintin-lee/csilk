/**
 * @file ctx_internal.h
 * @brief Internal layout of csilk_ctx_s — the central per-request data
 * structure.
 *
 * This header defines the actual memory layout of the request context struct.
 * It is included ONLY by internal framework code (src/core/). External handlers
 * receive an opaque csilk_ctx_t* and interact through the public API in
 * csilk.h.
 *
 * The context is the single most important data structure in csilk. It is
 * created per-connection, reused across keep-alive requests via
 * csilk_ctx_cleanup(), and carries:
 *   - Parsed HTTP request data (method, path, headers, body, query)
 *   - HTTP response data (status, headers, body)
 *   - URL path parameters captured during routing
 *   - Handler chain state (index, abort flag)
 *   - Error recovery (setjmp/longjmp buffer for middleware recovery)
 *   - Arena allocator for request-scoped memory
 *   - WebSocket/SSE mode flags and callbacks
 *   - Pluggable driver pointers (storage, crypto, cipher)
 *   - Zero-copy file serving state (sendfile fd/offset/size)
 *   - Per-request UUID for tracing
 *
 * @copyright MIT License
 */

#ifndef CSILK_CONTEXT_INTERNAL_H
#define CSILK_CONTEXT_INTERNAL_H

#include "internal/internal.h"
#include "internal/header_map_types.h"

#ifndef CSILK_READ_BUF_EMBEDDED
#define CSILK_READ_BUF_EMBEDDED 4
#endif

/**
 * @brief Parsed HTTP request — holds all data extracted from the incoming
 *        HTTP request line and headers.
 *
 * Populated by the HTTP/1.1 (llhttp) or HTTP/2 (nghttp2) parser during
 * request finalization.  String fields are arena-allocated and valid until
 * csilk_ctx_cleanup().  request.path is the ONLY exception: it is a
 * The three header maps are large (64-bucket chains ≈ 512 B each) and are
 * placed at the tail so the scalar request core stays compact.
 */

/** @brief Size-class limits and tier definitions for HTTP body cache. */
#define CSILK_BODY_POOL_64KB (64 * 1024)
#define CSILK_BODY_POOL_128KB (128 * 1024)
#define CSILK_BODY_POOL_256KB (256 * 1024)
#define CSILK_BODY_POOL_512KB (524288)
#define CSILK_BODY_POOL_1MB (1048576)

#define CSILK_BODY_POOL_TIER_COUNT 5
#define CSILK_BODY_POOL_MAX_SIZE CSILK_BODY_POOL_1MB
#define CSILK_BODY_POOL_MAX_PER_TIER 8

typedef struct {
    void*  buffers[CSILK_BODY_POOL_MAX_PER_TIER];
    size_t count;
} csilk_body_tier_t;

typedef struct {
    csilk_body_tier_t tiers[CSILK_BODY_POOL_TIER_COUNT];
} csilk_body_pool_t;

/**
 * @brief Mutable HTTP request received from the client.
 *
 * Header maps dominate the struct size (3 maps x 512B buckets = 1536B) and are
 * therefore placed at the tail of the struct so the scalar request core
 * above them stays compact and cache-friendly on the parse/handler hot path.
 */
struct csilk_request_s {
    char*  method;        /**< HTTP method string (e.g., "GET", "POST", "PUT").
                               Arena-allocated copy of the request method. */
    char*  path;          /**< Decoded URL path (e.g., "/users/42").
                               Percent-encoding removed, query string stripped.
                               Malloc'd by csilk_split_url() — freed in cleanup. */
    char*  body;          /**< Raw request body data. */
    size_t body_len;      /**< Byte length of @p body. */
    size_t body_capacity; /**< Allocated buffer capacity (for size-class pool). */
    csilk_ownership_t
        body_ownership; /**< Deterministic ownership state (NONE, BORROWED, ARENA, HEAP, POOL, TRANSFER). */

    /* --- Header & KV maps (large; kept at the tail — see struct comment) --- */
    csilk_header_map_t headers;      /**< Request headers (key → value) stored in a
                                     fixed-size chained hash table.
                                     Case-insensitive lookup via djb2
                                     hash + strcasecmp. */
    csilk_kv_map_t     query_params; /**< URL query-string parameters parsed
                                      from the "?" portion of the request
                                      URL. Populated by csilk_parse_query(). */
    csilk_kv_map_t     form_params;  /**< Form-urlencoded body parameters parsed
                                    from application/x-www-form-urlencoded
                                    body. Populated by
                                    csilk_parse_form_urlencoded(). */
};
typedef struct csilk_request_s csilk_request_t;

/**
 * @brief Mutable HTTP response.
 *
 * Like csilk_request_s, the large header map is kept at the tail so the
 * scalar response core (status/body/body_len) is compact on the handler
 * and response-serialization hot path.
 */
struct csilk_response_s {
    int         status;
    const char* body;
    size_t      body_len;
    size_t      body_capacity; /**< Allocated buffer capacity (for size-class pool). */
    csilk_ownership_t
        body_ownership; /**< Deterministic ownership state (NONE, BORROWED, ARENA, HEAP, POOL, TRANSFER). */

    csilk_header_map_t headers; /**< Response headers (large; kept at the tail). */
};
typedef struct csilk_response_s csilk_response_t;

/**
 * @brief A single URL path parameter.
 */
struct csilk_param_s {
    char* key;
    char* value;
};
typedef struct csilk_param_s csilk_param_t;

/**
 * @brief Method-specific handler mapping with OpenAPI metadata and permission
 *        info.
 *
 * Each entry in this linked list represents one HTTP method + handler chain
 * registered at a specific route path. In addition to the handler function
 * array, it carries optional metadata used by:
 *   - OpenAPI spec generation (input_type, output_type, summary, description)
 *   - Permission/ACL checks (perm_required, perm_resource)
 */
struct csilk_method_handler_s {
    char*            method;        /**< HTTP method string (e.g., "GET", "POST"). */
    csilk_handler_t* handlers;      /**< NULL-terminated array of compiled handler function
                                    pointers for this method (including prepended global middlewares). */
    size_t           handler_count; /**< Number of handlers in the compiled chain. */
    csilk_handler_t* raw_handlers; /**< NULL-terminated array of uncompiled route/group handlers. */
    size_t           raw_handler_count;  /**< Number of uncompiled route/group handlers. */
    struct csilk_method_handler_s* next; /**< Next method handler in this node's
                                             linked list. */

    /** Metadata for OpenAPI spec generation */
    char*       path;        /**< URL path pattern (e.g., "/users/:id"). */
    const char* input_type;  /**< Registered type name for request body binding
                              (read by T2 openapi spec generation). */
    const char* output_type; /**< Registered type name for response generation
                              (read by T2 openapi spec generation). */
    const char* summary;     /**< Short summary of the operation. */
    const char* description; /**< Detailed description of the operation. */

    /** Permission metadata for interface-level access control */
    const char* perm_required; /**< Permission required for this route (e.g.,
                                "read", "write"), or NULL if no check. */
    const char* perm_resource; /**< Resource pattern for permission check (e.g.,
                                "users:*"), or NULL. */
};
typedef struct csilk_method_handler_s csilk_method_handler_t;

/**
 * @brief A single key-value item in the context's custom storage linked list.
 *
 * Items are allocated from the request arena and form a singly-linked list
 * accessible via csilk_set()/csilk_get(). When a storage driver is set on the
 * context, it takes precedence over this simple linked list.
 */
typedef struct csilk_storage_item_s {
    char* key;                         /**< Item key name (arena-allocated). */
    void* value;                       /**< Opaque pointer to user data. */
    void (*free_fn)(void*);            /**< Optional destructor callback. */
    struct csilk_storage_item_s* next; /**< Next item in the linked list (NULL if
                                         tail). */
} csilk_storage_item_t;

/**
 * @brief Deferred cleanup callback — registered via csilk_ctx_defer().
 *
 * Forms a singly-linked list of cleanup functions that are executed
 * by csilk_ctx_defer_free() when the context is cleaned up or when
 * a longjmp panic occurs.  Nodes are arena-allocated so they are
 * automatically reclaimed by csilk_arena_reset() without individual
 * free calls.
 *
 * Use this to protect heap allocations, file descriptors, and mutex
 * locks held by handlers that may call csilk_panic() — the deferred
 * callbacks run even if the normal handler chain is aborted.
 */
typedef struct csilk_defer_item_s {
    void (*fn)(void* arg);           /**< Cleanup function to invoke. */
    void*                      arg;  /**< Argument forwarded to @p fn. */
    struct csilk_defer_item_s* next; /**< Next item (LIFO order). */
} csilk_defer_item_t;

/**
 * @brief Main Request Context — holds all state for the current HTTP
 *        request/response cycle.
 *
 * ## Lifecycle
 *
 * 1. **Allocation**: Created once per TCP connection in `on_connection()`.
 * 2. **Reset**: `csilk_ctx_cleanup()` is called after each request completes,
 *    which resets arena memory, clears headers/params/body, and resets flags.
 *    The underlying TCP connection and SSL session are preserved.
 * 3. **Reuse**: For keep-alive connections, the same context handles multiple
 *    requests sequentially.
 * 4. **Free**: When the connection closes, the arena is freed and the client
 *    struct (containing the context) is returned to the server's free pool.
 *
 * ## Thread Safety
 *
 * A single context is NEVER accessed from multiple threads simultaneously.
 * The I/O event loop ensures serialized access per connection. Async
 * operations (uv_queue_work) run on the thread pool but access to the context
 * is synchronized via the event-loop callback pattern.
 *
 * ## Memory Layout (hot / cold split)
 *
 * The struct is ordered by access frequency so the per-request hot path
 * (parser, router, handler chain, response send) touches a small cache
 * footprint:
 *
 * - **HOT** — first: dispatch/handler-chain state, arena, request/response
 *   scalar cores, protocol flags. All fit within the first few cache lines.
 * - **Large slabs in the middle**: the four 512-byte header maps and the
 *   embedded URL-params array — needed by every request, but accessed in
 *   bursts (parse / serialize) rather than per-handler-call.
 * - **COLD last**: connection-scoped configuration shared by every request —
 *   pluggable drivers, watermark config, work_req, stream linkage, request_id.
 *
 * This is a single flat struct: no pointer indirection was introduced to
 * split it. Every field keeps its name, so all `c->field` access sites are
 * unchanged.
 */
/**
 * @brief Scope containing all per-request state (reset on every request).
 */
typedef struct csilk_request_scope_s {
    int                 handler_index;
    _Atomic int         aborted;
    int                 panicked;
    int                 params_count;
    csilk_handler_t*    handlers;
    size_t              handler_count;
    csilk_defer_item_t* defer_head;
    csilk_arena_t*      arena;
    csilk_request_t     request;
    csilk_response_t    response;
    int                 is_async;
    int                 response_started;
    int                 is_websocket;
    int                 is_sse;
    void (*on_ws_message)(struct csilk_ctx_s* c, const uint8_t* payload, size_t len, int opcode);
    void (*on_ws_send)(struct csilk_ctx_s* c, const uint8_t* payload, size_t len, int opcode);
    csilk_param_t           params[CSILK_MAX_PARAMS];
    csilk_storage_item_t*   storage_head;
    csilk_method_handler_t* current_handler;
    char                    request_id[CSILK_UUID_BUF_SIZE];
    uint64_t                request_seq;
    void*                   async_ops_head;
    _Atomic uint32_t        async_ops_count;
    _Atomic uint8_t         async_ops_lock;
    void*                   body_stream_cb;
    void*                   body_stream_udata;
    uint8_t                 body_stream_active;
    uint8_t                 body_stream_finalized;
    uint8_t                 request_finalized;
} csilk_request_scope_t;

/**
 * @brief State shared across requests for the lifetime of a physical TCP/TLS connection.
 */
typedef struct csilk_conn_scope_s {
    struct csilk_server_s* server;
    void*                  _internal_client;
    csilk_rcu_token_t      router_token;
    _Atomic int            conn_closed;
    size_t                 write_high_water_mark;
    size_t                 write_low_water_mark;
    size_t                 max_write_buffer_size;
    int                    write_paused;
    void (*on_drain)(struct csilk_ctx_s* c, void* user_data);
    void*                   on_drain_data;
    int                     file_fd;
    size_t                  file_offset;
    size_t                  file_size;
    char**                  read_buffers;
    int                     read_buffers_count;
    int                     read_buffers_capacity;
    char*                   read_buffers_embedded[CSILK_READ_BUF_EMBEDDED];
    size_t*                 read_buf_sizes;
    size_t                  read_buf_sizes_embedded[CSILK_READ_BUF_EMBEDDED];
    csilk_storage_driver_t* storage_driver;
    csilk_crypto_driver_t*  crypto_driver;
    csilk_cipher_driver_t*  cipher_driver;
    uint8_t*                ws_buf;
    size_t                  ws_buf_len;
    size_t                  ws_buf_cap;
    size_t                  ws_buf_off;
    uint8_t*                ws_frag_buf;
    size_t                  ws_frag_len;
    size_t                  ws_frag_cap;
    uint8_t                 ws_frag_opcode;
} csilk_conn_scope_t;

/**
 * @brief Lifecycle states for multiplexed HTTP/2 streams.
 */
typedef enum {
    CSILK_STREAM_STATE_INIT = 0,    /**< Newly allocated / uninitialized stream */
    CSILK_STREAM_STATE_ACTIVE = 1,  /**< Active in hash map, receiving/sending frames */
    CSILK_STREAM_STATE_CLOSING = 2, /**< Marked closing (e.g. RST_STREAM received) */
    CSILK_STREAM_STATE_CLOSED =
        3, /**< Removed from active hash map, awaiting async op completion */
    CSILK_STREAM_STATE_RECYCLED = 4 /**< Physically cleaned, in free_list pool */
} csilk_stream_state_t;

/**
 * @brief State specific to a multiplexed HTTP/2 stream.
 */
typedef struct csilk_stream_scope_s {
    int32_t              stream_id;
    struct csilk_ctx_s*  next_stream;
    csilk_client_t*      h2_stream_owner;
    csilk_io_work_t      work_req;
    _Atomic int32_t      stream_ref;
    _Atomic int          stream_closed;
    _Atomic int          stream_destroy_pending;
    uint64_t             stream_gen;
    csilk_stream_state_t stream_state;
    uint8_t              headers_received;
    uint8_t              end_stream_received;
    uint8_t              request_dispatched;
    uint8_t              request_cancelled;
    uint32_t             h2_header_count;
    size_t               h2_header_bytes;
    size_t               h2_body_offset;
    void*                h2_stream_ext;
} csilk_stream_scope_t;

struct csilk_ctx_s {
    /* ═══════════════════════════════════════════════════════════════════
     * 1. REQUEST SCOPE — reset between requests (Arena, Handler, Rsp)
     * ═══════════════════════════════════════════════════════════════════ */
    union {
        csilk_request_scope_t request_scope;
        struct {
            int                 handler_index;
            _Atomic int         aborted;
            int                 panicked;
            int                 params_count;
            csilk_handler_t*    handlers;
            size_t              handler_count;
            csilk_defer_item_t* defer_head;
            csilk_arena_t*      arena;
            csilk_request_t     request;
            csilk_response_t    response;
            int                 is_async;
            int                 response_started;
            int                 is_websocket;
            int                 is_sse;
            void (*on_ws_message)(struct csilk_ctx_s* c,
                                  const uint8_t*      payload,
                                  size_t              len,
                                  int                 opcode);
            void (*on_ws_send)(struct csilk_ctx_s* c,
                               const uint8_t*      payload,
                               size_t              len,
                               int                 opcode);
            csilk_param_t           params[CSILK_MAX_PARAMS];
            csilk_storage_item_t*   storage_head;
            csilk_method_handler_t* current_handler;
            char                    request_id[CSILK_UUID_BUF_SIZE];
            uint64_t                request_seq;
            void*                   async_ops_head;
            _Atomic uint32_t        async_ops_count;
            _Atomic uint8_t         async_ops_lock;
            void*                   body_stream_cb;
            void*                   body_stream_udata;
            uint8_t                 body_stream_active;
            uint8_t                 body_stream_finalized;
            uint8_t                 request_finalized;
        };
    };

    /* ═══════════════════════════════════════════════════════════════════
     * 2. CONNECTION STATE — persists across keep-alive requests
     * ═══════════════════════════════════════════════════════════════════ */
    union {
        csilk_conn_scope_t conn_scope;
        struct {
            struct csilk_server_s* server;
            void*                  _internal_client;
            csilk_rcu_token_t      router_token;
            _Atomic int            conn_closed;
            size_t                 write_high_water_mark;
            size_t                 write_low_water_mark;
            size_t                 max_write_buffer_size;
            int                    write_paused;
            void (*on_drain)(struct csilk_ctx_s* c, void* user_data);
            void*                   on_drain_data;
            int                     file_fd;
            size_t                  file_offset;
            size_t                  file_size;
            char**                  read_buffers;
            int                     read_buffers_count;
            int                     read_buffers_capacity;
            char*                   read_buffers_embedded[CSILK_READ_BUF_EMBEDDED];
            size_t*                 read_buf_sizes;
            size_t                  read_buf_sizes_embedded[CSILK_READ_BUF_EMBEDDED];
            csilk_storage_driver_t* storage_driver;
            csilk_crypto_driver_t*  crypto_driver;
            csilk_cipher_driver_t*  cipher_driver;
            uint8_t*                ws_buf;
            size_t                  ws_buf_len;
            size_t                  ws_buf_cap;
            size_t                  ws_buf_off;
            uint8_t*                ws_frag_buf;
            size_t                  ws_frag_len;
            size_t                  ws_frag_cap;
            uint8_t                 ws_frag_opcode;
        };
    };

    /* ═══════════════════════════════════════════════════════════════════
     * 3. STREAM STATE — multiplexed HTTP/2 stream metadata
     * ═══════════════════════════════════════════════════════════════════ */
    union {
        csilk_stream_scope_t stream_scope;
        struct {
            int32_t              stream_id;
            struct csilk_ctx_s*  next_stream;
            csilk_client_t*      h2_stream_owner;
            csilk_io_work_t      work_req;
            _Atomic int32_t      stream_ref;
            _Atomic int          stream_closed;
            _Atomic int          stream_destroy_pending;
            _Atomic int          stream_destroy_queued;
            uint64_t             stream_gen;
            csilk_stream_state_t stream_state;
            uint8_t              headers_received;
            uint8_t              end_stream_received;
            uint8_t              request_dispatched;
            uint8_t              request_cancelled;
            uint32_t             h2_header_count;
            size_t               h2_header_bytes;
            size_t               h2_body_offset;
            void*                h2_stream_ext;
        };
    };
};

/** @brief Internal context initialiser. */
CSILK_INTERNAL void _csilk_ctx_init(csilk_ctx_t* c, struct csilk_server_s* s, void* client);

/** @brief Specialized stream-scoped context initialiser for HTTP/2 multiplexing. */
CSILK_INTERNAL void
_csilk_stream_ctx_init(csilk_ctx_t* c, csilk_client_t* client, int32_t stream_id);

/** @brief Increment reference count of an HTTP/2 stream context. */
CSILK_INTERNAL void _csilk_stream_ref(csilk_ctx_t* c);

/** @brief Decrement reference count of an HTTP/2 stream context, recycling or freeing when zero. */
CSILK_INTERNAL void _csilk_stream_unref(csilk_ctx_t* c);

/** @brief Register a raw read buffer with the context for zero-copy view lifetime management. */
CSILK_INTERNAL int _csilk_ctx_register_read_buffer(csilk_ctx_t* c, char* base);

/** @brief Register a pool-backed read buffer, tracking its size for pool return on cleanup. */
CSILK_INTERNAL int _csilk_ctx_register_pooled_read_buffer(csilk_ctx_t* c, char* base, size_t size);

/** @brief Return/free all registered zero-copy read buffers and reset the tracking list. */
CSILK_INTERNAL void _csilk_ctx_release_read_buffers(csilk_ctx_t* c);

/* === Async/Multi-Worker Loop Support === */
CSILK_INTERNAL csilk_io_loop_t* _csilk_ctx_loop(csilk_ctx_t* c);
CSILK_INTERNAL void             _csilk_ctx_async_ref_incr(csilk_ctx_t* c);
CSILK_INTERNAL void             _csilk_ctx_async_ref_decr(csilk_ctx_t* c);
CSILK_INTERNAL csilk_io_work_t* _csilk_get_work_req(csilk_ctx_t* c);

/** @brief Cancel all pending csilk_async_op_t operations attached to a context. */
CSILK_INTERNAL void _csilk_ctx_cancel_async_ops(csilk_ctx_t* c);

#endif /* CSILK_CONTEXT_INTERNAL_H */
