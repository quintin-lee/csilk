/**
 * @file srv_internal.h
 * @brief Internal layout of csilk_server_s and csilk_client_s.
 *
 * This header defines the memory layout of the server and client structures.
 * It is included by src/core/server.c and other internal framework code
 * that needs access to the server's internal state (e.g., MQ, loop, hooks).
 *
 * @copyright MIT License
 */

#ifndef CSILK_SERVER_INTERNAL_H
#define CSILK_SERVER_INTERNAL_H

/* Forward declarations for OpenSSL types — full definition from <openssl/ssl.h>
 * is only needed in tls.c, connection.c, and http1.c. */
typedef struct ssl_st     SSL;
typedef struct ssl_ctx_st SSL_CTX;
typedef struct bio_st     BIO;
struct nghttp2_session;

#include <stdatomic.h>
#include <stddef.h>
#include <csilk/core/sys_io.h>
#ifdef CSILK_POOL_STATS
#include "internal/pool_stats.h"
#define CSILK_POOL_STAT_GET(kind, hit) csilk_pool_stats_record_get((kind), (hit))
#define CSILK_POOL_STAT_ALLOC(kind) csilk_pool_stats_record_alloc((kind))
#define CSILK_POOL_STAT_FREE(kind) csilk_pool_stats_record_free((kind))
#define CSILK_POOL_STAT_RETAINED(kind, count) csilk_pool_stats_set_retained((kind), (count))
#else
#define CSILK_POOL_STAT_GET(kind, hit) ((void)0)
#define CSILK_POOL_STAT_ALLOC(kind) ((void)0)
#define CSILK_POOL_STAT_FREE(kind) ((void)0)
#define CSILK_POOL_STAT_RETAINED(kind, count) ((void)0)
#endif

#include "csilk/csilk.h"
#include "csilk/core/sync.h"
#include "base/lfqueue.h"
#include "internal/ctx_internal.h"
#include "internal/module_spi.h"
#include "internal/obs_registry.h"

/** @brief Default idle timeout in milliseconds. */
enum { CSILK_DEFAULT_IDLE_TIMEOUT = 5000 };
/** @brief Default maximum request body size in bytes. */
enum { CSILK_DEFAULT_MAX_BODY_SIZE = 1024UL * 1024UL };
/** @brief Default maximum request header size in bytes. */
enum { CSILK_DEFAULT_MAX_HEADER_SIZE = 64UL * 1024UL };
/** @brief Default maximum URL length in bytes. */
enum { CSILK_DEFAULT_MAX_URL_SIZE = 8192 };
/** @brief Default TCP listen backlog. */
enum { CSILK_DEFAULT_LISTEN_BACKLOG = 128 };
/** @brief Client connection object pool capacity.
 *
 * Controls the maximum number of idle client objects cached for reuse.
 * When pool is exhausted, new clients are allocated from heap and returned
 * to pool on connection close. Increase for high-concurrency scenarios. */
enum { CSILK_CLIENT_POOL_SIZE = 32 };

/** @brief Read buffer pool: three tiers for different request sizes.
 *  Buffers are per-worker (thread-local), pre-allocated at startup,
 *  and returned to the pool after each use. */
enum {
    CSILK_READ_BUF_TIER_COUNT = 3,
    CSILK_READ_BUF_4KB = 4096,
    CSILK_READ_BUF_16KB = 16384,
    CSILK_READ_BUF_64KB = 65536,
    CSILK_READ_BUF_POOL_SIZE = 64 /**< Per-tier pool depth. */
};

/** @brief Immutable contiguous array of lifecycle hook handlers. */
typedef struct csilk_hook_array_s {
    size_t count;
    void*  handlers[];
} csilk_hook_array_t;

/** @brief Protocol type for a client connection. */
typedef enum {
    CSILK_PROTO_UNKNOWN,
    CSILK_PROTO_HTTP1,
    CSILK_PROTO_HTTP2,
    CSILK_PROTO_HTTP3
} csilk_protocol_t;

/** @brief Connection lifecycle states. */
typedef enum {
    CSILK_CONN_INIT = 0,
    CSILK_CONN_ACCEPTED,
    CSILK_CONN_TLS,
    CSILK_CONN_READING,
    CSILK_CONN_PROCESSING,
    CSILK_CONN_WRITING,
    CSILK_CONN_STREAMING,
    CSILK_CONN_CLOSING,
    CSILK_CONN_CLOSED
} csilk_conn_state_t;

/** @brief Task node for cross-thread dispatching. */
typedef struct csilk_dispatch_task_s {
    csilk_lfq_node_t lfq_node; /**< Lock-free queue node (must be first). */
    void (*cb)(void* arg);
    void*           arg;
    csilk_client_t* client;    /**< Associated client connection for lifetime safety. */
} csilk_dispatch_task_t;

/** @brief Payload for worker stop async notification. */
typedef struct {
    csilk_io_loop_t* loop;
    csilk_io_tcp_t*  listen_handle;
    csilk_server_t*  server;
    int              worker_index;
} worker_stop_data_t;

/**
 * @brief Per-worker connection pool and event-loop state.
 *
 * In multi-worker mode (SO_REUSEPORT), each worker thread gets its own pool.
 * This eliminates the global pool_mutex contention — pool_get and pool_put
 * are purely thread-local operations with zero locking overhead.  The main
 * event-loop thread uses pool index 0; worker threads use indices 1..N-1.
 *
 * For single-worker mode (worker_threads <= 1), only pool[0] is used and
 * the pool works identically to the old shared-pool model.
 */
typedef struct CSILK_CACHE_ALIGNED {
    csilk_server_t*  server;        /**< Owning server instance. */
    csilk_io_loop_t  loop;          /**< This worker's I/O event loop (libuv or io_uring). */
    csilk_io_loop_t* loop_ptr;      /**< Pointer to the active loop. */
    csilk_io_tcp_t   server_handle; /**< Worker-local listen handle. */
    csilk_client_t*  client_pool[CSILK_CLIENT_POOL_SIZE]; /**< Worker-local free list. */
    _Atomic(int)
        client_pool_count; /**< Owner-worker pool count; read cross-thread for stats/shutdown. */
    _Atomic(int)       active_connections; /**< Owner-worker count; read cross-thread for stats. */
    csilk_io_async_t   stop_async;         /**< Async for graceful worker stop. */
    worker_stop_data_t stop_data;          /**< Heap-stable stop payload for stop_async. */
    int                worker_index;       /**< 0 = main loop, 1+ = worker threads. */
    csilk_arena_t*     arena_pool[CSILK_CLIENT_POOL_SIZE]; /**< Pre-allocated arena pool. */
    _Atomic(int)
          arena_pool_count; /**< Owner-worker pool count; read cross-thread during shutdown. */
    void* read_buf_tiers[CSILK_READ_BUF_TIER_COUNT][CSILK_READ_BUF_POOL_SIZE];
    /**< Per-tier read buffer pool. */
    _Atomic(int) read_buf_counts[CSILK_READ_BUF_TIER_COUNT];
    /**< Owner-worker counts; read cross-thread during shutdown and diagnostics. */
    csilk_io_async_t dispatch_async;  /**< Cross-thread task dispatch async handle. */
    csilk_lfqueue_t  dispatch_queue;  /**< Lock-free MPSC dispatch queue. */
    _Atomic(bool)    dispatch_active; /**< True while dispatch_async is initialized and open. */
    csilk_client_t*  active_clients;  /**< Head of worker-local active connections list. */
    void*            thread_pool;     /**< io_uring thread pool (NULL in libuv mode). */
    csilk_io_udp_t   h3_udp_handle;   /**< Worker-local UDP listen handle for HTTP/3. */
    bool             h3_udp_active;   /**< True if h3_udp_handle is bound and receiving. */
    void*            h3_transport;    /**< Worker-local csilk_h3_transport_t instance. */
} worker_pool_t;

#define CSILK_RELOAD_MAX_READERS 256

/**
 * @brief Per-reader epoch tracking slot sized to a 64-byte cache line.
 *
 * Fields are ordered strictly by descending alignment (8B -> 4B -> 1B) so
 * there is zero internal padding and no alignas(64) that would raise
 * alignof(csilk_server_t) above max_align_t for calloc-allocated servers.
 */
#define CSILK_RCU_SLOT_FIELDS_SIZE                                                                 \
    (sizeof(_Atomic(uint64_t)) + sizeof(uint64_t) + sizeof(_Atomic(uintptr_t)) +                   \
     sizeof(_Atomic(struct csilk_rcu_slot_s*)) + sizeof(struct csilk_reload_mgr_s*) +              \
     sizeof(_Atomic(uint32_t)) + sizeof(bool))

typedef struct csilk_rcu_slot_s {
    _Atomic(uint64_t)                 active_epoch;  /**< 0 = inactive, >0 = epoch when entered */
    uint64_t                          server_gen;    /**< Unique server generation stamp */
    _Atomic(uintptr_t)                owner_tid;     /**< Owner thread ID (0 = unowned/free) */
    _Atomic(struct csilk_rcu_slot_s*) next_overflow; /**< Next dynamic overflow slot link */
    struct csilk_reload_mgr_s*        owner_mgr;     /**< Owning reload manager pointer */
    _Atomic(uint32_t)                 nesting_depth; /**< Reentrant depth */
    bool                              is_dynamic;    /**< True if allocated on heap for overflow */
    char _pad[64 - CSILK_RCU_SLOT_FIELDS_SIZE];      /**< Pad to 64-byte cache line */
} csilk_rcu_slot_t;

static_assert(sizeof(csilk_rcu_slot_t) == 64, "csilk_rcu_slot_t must be 64 bytes");

/**
 * @brief Node in the retired router list awaiting grace period completion.
 */
typedef struct csilk_retired_router_s {
    csilk_router_t* router;        /**< Router instance to be freed. */
    void*           dl_handle;     /**< dlopen() handle to dlclose (if dynamic). */
    char*           tmp_path;      /**< Temp file path to unlink (if any). */
    uint64_t        retired_epoch; /**< Epoch when retired. */
    _Atomic(struct csilk_retired_router_s*) retired_next; /**< Singly linked retired list. */
} csilk_retired_router_t;

/**
 * @brief RCU / EBR Manager for atomic router publishing and safe reclamation.
 */
typedef struct csilk_reload_mgr_s {
    _Atomic(uint64_t) global_epoch;  /**< Monotonically increasing epoch (starts at 1). */
    _Atomic(uint32_t) reclaim_lock;  /**< Lock-free reclamation mutual exclusion lock. */
    _Atomic(uint32_t) retired_count; /**< Count of retired routers. */
    _Atomic(csilk_retired_router_t*) retired_head; /**< Singly-linked list of retired routers. */
    _Atomic(uint64_t)                server_gen;   /**< Unique process-wide server generation ID. */
    bool server_gen_active; /**< True while server_gen is registered in g_rcu_active_buckets. */
    struct csilk_reload_mgr_s* reg_prev; /**< Intrusive registry bucket previous link. */
    struct csilk_reload_mgr_s* reg_next; /**< Intrusive registry bucket next link. */
    _Atomic(csilk_rcu_slot_t*)
                     overflow_head; /**< Lock-free linked list of dynamic overflow slots (>256). */
    char             _pad_rcu_hdr[64]; /**< Isolate epoch/lock metadata from reader_slots[0]. */
    csilk_rcu_slot_t reader_slots[CSILK_RELOAD_MAX_READERS]; /**< Epoch slots. */
} csilk_reload_mgr_t;

/**
 * @brief Dynamic runtime configuration with atomic scalar accessors.
 *
 * Separates immutable startup options from mutable runtime settings to ensure
 * zero data races and zero lock contention during live configuration updates.
 */
typedef struct csilk_runtime_config_s {
    _Atomic(unsigned int) idle_timeout_ms;
    _Atomic(unsigned int) read_timeout_ms;
    _Atomic(unsigned int) write_timeout_ms;
    _Atomic(unsigned int) request_timeout_ms;
    _Atomic(size_t)       max_body_size;
    _Atomic(size_t)       max_header_size;
    _Atomic(size_t)       max_url_size;
    _Atomic(size_t)       max_headers_count;
    _Atomic(int)          max_connections;
    _Atomic(int)          enable_simd;
    _Atomic(int)          h2_push_enable;
    _Atomic(int)          h2_max_push_per_request;
    _Atomic(size_t)       backpressure_max_queue_depth;
    _Atomic(unsigned int) backpressure_max_latency_us;
} csilk_runtime_config_t;

#ifndef CSILK_H3_RESPONSE_OPS_DEFINED
#define CSILK_H3_RESPONSE_OPS_DEFINED
/**
 * @brief Transport operations table for HTTP/3 streaming responses.
 *
 * Registered at runtime by the optional HTTP/3 module so Web Core
 * (response.c) can dispatch CSILK_PROTO_HTTP3 without compile-time
 * coupling or CSILK_HAS_HTTP3 guards.
 */
typedef struct {
    int (*write)(csilk_ctx_t* c, const uint8_t* data, size_t len);
    void (*end)(csilk_ctx_t* c);
    size_t (*get_write_queue_size)(csilk_ctx_t* c);
    int (*is_writable)(csilk_ctx_t* c);
} csilk_h3_response_ops_t;
#endif

/**
 * @brief HTTP runtime operations table registered by csilk_http.
 *
 * Allows csilk_runtime (e.g. io_uring backend) to manage async context leases
 * and return pooled read buffers without upward link dependencies on csilk_http.
 */
typedef struct {
    void (*ref_incr)(csilk_ctx_t* c);
    void (*ref_decr)(csilk_ctx_t* c);
    void (*put_read_buf)(worker_pool_t* wp, char* base, size_t size);
} csilk_ctx_async_ref_ops_t;

/**
 * @brief HTTP/3 (QUIC) transport state, consolidated on the server.
 *
 * Holds the H3/QUIC fields that were previously scattered as independent
 * members of csilk_server_s. Lazily allocated when HTTP/3 is enabled and
 * freed at server teardown. Worker-local transports live on worker_pool_t.
 */
typedef struct {
    int   port;      /**< Configured HTTP/3 UDP port (e.g. 443), 0 = disabled. */
    void* transport; /**< Shared csilk_h3_transport_t* (main loop; NULL until enabled). */
    void* ssl_ctx;   /**< Shared OpenSSL SSL_CTX* for QUIC across workers. */
    int (*worker_init)(csilk_server_t* server, void* wp, csilk_io_loop_t* loop);
    void (*worker_stop)(void* wp);
    void (*send_response)(csilk_ctx_t* c);
    void (*conn_close)(csilk_client_t* client);
} csilk_h3_state_t;

/** @brief Maximum keyed subsystem extension slots on csilk_server_t. */
enum { CSILK_SERVER_MAX_EXTS = 16 };

/** @brief Keyed per-server subsystem extension slot. */
typedef struct {
    const char* key;
    void*       value;
} csilk_server_ext_t;

/**
 * @brief Main Server structure — represents the core HTTP server instance.
 *
 * Manages the I/O event loop (libuv or io_uring), HTTP listener, configuration, global
 * middleware chain, hook registrations, and client connection pooling.
 * Thread-safe for multi-threaded operation via atomic counters and mutexes.
 */
struct csilk_server_s {
    csilk_io_loop_t*         loop;           /**< I/O event loop (libuv or io_uring). */
    int                      loop_owned;     /**< 1 if loop was allocated by server_new. */
    _Atomic(csilk_router_t*) router;         /**< Associated router instance (atomic pointer). */
    csilk_reload_mgr_t       reload_mgr;     /**< Safe hot reload & EBR manager. */
    void*                    hot_reload_ctx; /**< Hot reload file watcher context. */
    csilk_io_tcp_t           server_handle;  /**< TCP server handle. */
    csilk_io_signal_t        sig_handle;     /**< SIGINT signal handler. */
    csilk_io_async_t         async_handle;   /**< Async handle for cross-thread wakeup. */
    alignas(max_align_t) unsigned char h1_settings_storage
        [256]; /**< Opaque storage for llhttp_settings_t (see http1_internal.h). */
    csilk_server_config_t  config;              /**< Immutable startup base configuration. */
    csilk_runtime_config_t runtime_config;      /**< Atomic dynamic runtime settings. */
    _Atomic int            trust_proxy_headers; /**< Trust X-Forwarded-For/X-Real-IP (opt-in). */
    csilk_handler_t        middlewares[32];     /**< Global middlewares. */
    int                    middleware_count;    /**< Number of global middlewares. */
    atomic_int             max_connections;     /**< Max concurrent connections (0=unlimited). */
    char             _pad_active_conn_pre[64];  /**< Isolate hot atomic from read-mostly fields. */
    atomic_int       active_connections;        /**< Current connection count (atomic). */
    char             _pad_active_conn_post[64]; /**< Isolate hot atomic from worker_tids. */
    csilk_thread_t*  worker_tids;               /**< Worker thread IDs (NULL if single-thread). */
    int              worker_count;              /**< Number of worker threads created. */
    csilk_barrier_t* worker_barrier;            /**< Barrier for worker thread startup sync. */
    worker_pool_t*
        worker_pools;      /**< Per-worker pools (size = worker_threads, index 0 = main loop). */
    int worker_pool_count; /**< Number of worker pools (= worker_threads). */
    csilk_handler_t         not_found_handler; /**< Custom 404 handler (NULL = default). */
    char*                   spa_doc_root;      /**< SPA fallback doc root (NULL = disabled). */
    char*                   spa_index_buf; /**< Pre-read SPA index.html cache (NULL if uncached). */
    size_t                  spa_index_len; /**< Byte length of spa_index_buf. */
    csilk_storage_driver_t* storage_driver;   /**< Context storage driver. */
    csilk_crypto_driver_t*  crypto_driver;    /**< Crypto algorithm driver. */
    csilk_cipher_driver_t*  cipher_driver;    /**< Cipher algorithm driver. */
    SSL_CTX*                ssl_ctx;          /**< OpenSSL context. */
    _Atomic int             tls_enabled;      /**< Non-zero while TLS context is active. */
    csilk_mutex_t           tls_mutex;        /**< Guards ssl_ctx ref-acquire & atomic swap. */
    csilk_mutex_t           tls_reload_mutex; /**< Serializes TLS reload & SNI mutations. */
    void*                   tls_state;        /**< Owned TLS paths & SNI registry (tls_reload.c). */
    _Atomic(csilk_hook_array_t*) hooks[CSILK_HOOK_COUNT]; /**< Registered immutable hook arrays. */
    csilk_mutex_t                hook_mutex;  /**< Protects hook registration/removal CoW. */
    csilk_hook_array_t** retired_hook_arrays; /**< Unpublished arrays awaiting a safe free. */
    size_t               retired_hook_count;  /**< Number of entries in retired_hook_arrays. */
    size_t               retired_hook_cap;    /**< Allocated capacity of retired_hook_arrays. */
    csilk_mutex_t        config_mutex;        /**< Protects runtime config updates. */
    csilk_h3_state_t*    h3_state; /**< Consolidated HTTP/3/QUIC state (NULL unless H3 enabled). */
    void*                app; /**< Back-reference to owning csilk_app_t (NULL for bare servers). */
    csilk_server_ext_t   exts[CSILK_SERVER_MAX_EXTS]; /**< Keyed per-server extensions. */
    size_t               ext_count;
    csilk_server_teardown_fn teardown_cbs[CSILK_SERVER_MAX_EXTS]; /**< Teardown callbacks (LIFO). */
    size_t                   teardown_cb_count;
    void (*ws_parse_cb)(csilk_ctx_t* c, const uint8_t* data, size_t len);
    void (*ws_close_cb)(csilk_ctx_t* c, uint16_t code, const char* reason);
    int (*sse_send_cb)(csilk_ctx_t* c, const char* event, const char* data);
};

#define CSILK_H2_INLINE_BUCKETS 16
#ifndef CSILK_H2_STREAM_POOL_MAX
#define CSILK_H2_STREAM_POOL_MAX 64
#endif

/**
 * @brief Adaptive hash table and pool for multiplexed HTTP/2 streams on a client connection.
 */
typedef struct csilk_h2_stream_map_s {
    csilk_ctx_t** buckets;  /**< Active bucket array (inline or heap). */
    uint32_t      capacity; /**< Total bucket capacity (power of 2). */
    uint32_t      mask;     /**< Mask for fast modulo (capacity - 1). */
    uint32_t      count;    /**< Current active stream count. */
    csilk_ctx_t*  inline_buckets[CSILK_H2_INLINE_BUCKETS]; /**< Embedded fast-path buckets. */
    csilk_ctx_t*  free_list;  /**< Pool of idle recycled stream contexts. */
    uint32_t      pool_count; /**< Current number of pooled contexts. */
    uint32_t      pool_max;   /**< Maximum number of pooled contexts. */
} csilk_h2_stream_map_t;

/** Max concurrent in-flight write lengths tracked per client (drain accounting). */
#define CSILK_WQ_LEN_RING 32
/** Inline fast-path outbound write buffer size (covers typical HTTP/1.1 & small TLS responses). */
enum { CSILK_PRIMARY_WRITE_BUF_SIZE = 2048 };

/** @brief Client connection structure — represents a single TCP connection.
 *
 * Holds the I/O stream handle (libuv or io_uring), HTTP parser state, timers for keep-alive
 * and timeouts, TLS context (if HTTPS), and the request/response context.
 * Clients are pooled and reused for performance.
 */
struct csilk_client_s {
    uint64_t                    generation;
    _Atomic(csilk_conn_state_t) state; /**< Connection lifecycle state machine.
                                    *
                                    * Atomic: read with acquire, written
                                    * owner-side but CAS-destroyed from
                                    * worker-recycle tasks, so plain loads
                                    * would race (C23 type-punning UB). All
                                    * access goes through _csilk_conn_get_state()
                                    * / _csilk_conn_set_state(). */

    csilk_io_tcp_t handle;             /**< I/O stream handle (libuv or io_uring). */

    csilk_io_timer_t timer;            /**< Connection idle (keep-alive) timer. */
    csilk_io_timer_t read_timer;       /**< Read timeout timer. */
    csilk_io_timer_t write_timer;      /**< Write timeout timer. */
    csilk_io_timer_t request_timer;    /**< Request timeout timer. */
    _Atomic int      ref_count;        /**< Unified connection reference count. */
    _Atomic int      pending_io;       /**< In-flight I/O operations and closing timer handles. */
    int              read_paused;
    unsigned         read_active : 1;
    unsigned         keep_alive : 1;   /**< Cached keep-alive decision from
                   * _csilk_send_response, used by on_write_done
                   * because llhttp clears F_CONNECTION_CLOSE
                   * after on_message_complete returns. */
    unsigned         primary_write_in_flight : 1; /**< Whether primary_write_req is in flight */
    unsigned         close_after_write : 1;       /**< Defer close until pending writes complete */
    int              pending_writes;              /**< Active async write requests in flight */
    csilk_io_write_t primary_write_req;           /**< Pre-allocated inline primary write handle */
    char     primary_write_buf[CSILK_PRIMARY_WRITE_BUF_SIZE]; /**< Inline primary write buffer */
    void*    read_buf;            /**< Pre-allocated read buffer for io_uring */
    size_t   pending_write_bytes; /**< In-flight outbound write bytes (both I/O backends; used by
                                    * backpressure/drain and the public write-queue-size API). */
    size_t   wq_lens[CSILK_WQ_LEN_RING]; /**< FIFO of in-flight write lengths, backend-neutral */
    int      wq_ring_head;               /**< Next write slot in wq_lens */
    int      wq_ring_count;              /**< In-flight entries currently tracked in wq_lens */
    char*    pipeline_buf;          /**< Buffered tail of a pipelined request awaiting dispatch. */
    size_t   pipeline_len;          /**< Bytes valid in pipeline_buf. */
    unsigned in_read_execute : 1;   /**< Inside llhttp_execute; defer read-buffer release. */
    unsigned msg_active : 1;        /**< HTTP/1 message active (on_message_begin .. ctx cleanup). */
    unsigned pipeline_draining : 1; /**< Re-entrancy guard for the pipeline drain loop. */
    unsigned h2_in_recv : 1;        /**< Inside nghttp2_session_mem_recv; defer session_send. */
    unsigned tls_defer_flush : 1;   /**< Batch write BIO flushes across nghttp2 frames. */

    csilk_protocol_t protocol;      /**< Protocol negotiated for this connection. */

    struct nghttp2_session* h2_session;    /**< HTTP/2 session state (if HTTP/2). */
    csilk_h2_stream_map_t   h2_stream_map; /**< Adaptive hash table for active HTTP/2 streams. */
    void*                   h3_conn;       /**< HTTP/3 QUIC connection state (if HTTP/3). */

    alignas(max_align_t) unsigned char h1_parser_storage
        [128];                         /**< Opaque storage for llhttp_t (see http1_internal.h). */

    csilk_server_t* server;            /**< Owning server instance. */
    worker_pool_t*  owner_pool;        /**< Per-worker pool that owns this client. */
    csilk_ctx_t     ctx;               /**< Request context for this connection. */
    size_t          total_header_size; /**< Total size of headers parsed so far. */
    size_t          header_count;      /**< Number of headers parsed so far. */

    /** @name Zero-Copy Parsing State
     *  HTTP parser callbacks store direct references to the receive buffer
     *  instead of allocating and copying. Eliminates all heap allocations
     *  during header parsing. */
    /**@{*/
    csilk_str_view_t current_url;          /**< Current URL (zero-copy ref to buf). */
    csilk_str_view_t current_header_field; /**< Current header field name. */
    csilk_str_view_t current_header_value; /**< Current header value. */
    uint8_t header_field_completed;        /**< Whether current header field parsing is complete. */
    /**@}*/

    SSL*                   ssl;       /**< OpenSSL session object. */
    BIO*                   read_bio;  /**< BIO for reading encrypted data. */
    BIO*                   write_bio; /**< BIO for writing encrypted data. */
    struct csilk_client_s* next;      /**< Next client in active list. */
    struct csilk_client_s* prev;      /**< Previous client in active list. */
};

/**
 * @brief Write data to the client's TCP socket, handling TLS encryption if necessary.
 * @param client The client connection.
 * @param data   The data to write.
 * @param length The length of the data.
 */
CSILK_INTERNAL void _csilk_client_write(csilk_client_t* client, const uint8_t* data, size_t length);

/**
 * @brief Dispatch a request context to the router and handler chain.
 * @param c The request context.
 */
CSILK_INTERNAL void   _csilk_dispatch_request(csilk_ctx_t* c);
CSILK_INTERNAL size_t _csilk_serialize_http1_response(csilk_ctx_t* c, char* buf, size_t capacity);

/**
 * @brief Internal: invoke all registered handlers for a given hook type.
 * @param s    The server instance.
 * @param c    The request context (may be NULL for server-level hooks).
 * @param type Hook type to trigger.
 */
CSILK_INTERNAL void _csilk_trigger_hooks(csilk_server_t* s, csilk_ctx_t* c, csilk_hook_type_t type);

/**
 * @brief Persist a zero-copy header field+value pair into the request header map.
 *
 * Copies the header field and value from string views into the request arena
 * and inserts them into the request header hash map. This is the single point
 * where zero-copy references are materialized into persistent arena memory.
 *
 * @param c     Request context (for arena allocation).
 * @param field Header field name (zero-copy reference to recv buffer).
 * @param value Header value (zero-copy reference to recv buffer).
 */
CSILK_INTERNAL void
_csilk_persist_header(csilk_ctx_t* c, const csilk_str_view_t* field, const csilk_str_view_t* value);

/** @brief Return a read buffer to the worker-local pool; falls back to free. */
CSILK_INTERNAL void pool_put_read_buf(worker_pool_t* wp, char* base, size_t size);

/** @brief Pre-allocate per-tier read buffers at worker startup. */
CSILK_INTERNAL void _csilk_worker_init_read_buf_pool(worker_pool_t* wp);

/**
 * @brief Initialize arena subsystem with automatic TLS cleanup.
 *
 * Called once during server startup to register a pthread key destructor
 * that flushes the TLS chunk free list when threads exit.
 */
CSILK_INTERNAL void _csilk_arena_init(void);

/** @brief Initialize the RCU / EBR reload manager on a server. */
CSILK_INTERNAL void _csilk_reload_mgr_init(csilk_server_t* server);

/** @brief Try to reclaim retired routers and dynamic libraries whose grace period has expired. */
CSILK_INTERNAL void _csilk_reload_try_reclaim(csilk_server_t* server);

/**
 * @brief Free hook arrays retired by CoW registration/removal.
 *
 * Safe to call once no reader can still be traversing them (after a grace
 * period).  Registration only queues arrays here, so hooks can be
 * added/removed from inside a hook handler without deadlocking on its own
 * RCU lease.
 */
CSILK_INTERNAL void _csilk_hooks_reclaim_retired(csilk_server_t* server);

/** @brief Destroy the reload manager and force reclamation of all remaining records. */
CSILK_INTERNAL void _csilk_reload_mgr_free(csilk_server_t* server);

/** @brief Override RCU teardown slot-idle wait timeout in ms (0 restores default 5000 ms). */
CSILK_INTERNAL void _csilk_rcu_set_teardown_timeout_ms(uint32_t timeout_ms);

/** @brief Register (or clear with NULL) the HTTP/3 streaming response ops table. */
CSILK_INTERNAL void _csilk_register_h3_response_ops(const csilk_h3_response_ops_t* ops);

/** @brief Retrieve the currently registered HTTP/3 response ops table (or NULL). */
CSILK_INTERNAL const csilk_h3_response_ops_t* _csilk_get_h3_response_ops(void);

/** @brief Register (or clear with NULL) the HTTP context async-ref & pool ops table. */
CSILK_INTERNAL void _csilk_register_ctx_async_ref_ops(const csilk_ctx_async_ref_ops_t* ops);

/** @brief Retrieve the currently registered HTTP context async-ref & pool ops table (or NULL). */
CSILK_INTERNAL const csilk_ctx_async_ref_ops_t* _csilk_get_ctx_async_ref_ops(void);

/** @brief Free lazy HTTP/2 streaming/trailers extension state attached to @p c. */
CSILK_INTERNAL void _csilk_h2_stream_ext_free(csilk_ctx_t* c);

/** @brief Serve HTTP/2 DATA frames and trailers when streaming/trailers extension is active.
 *  Returns 1 if handled via extension (value written to *out_ret), 0 for default buffered path. */
CSILK_INTERNAL int _csilk_h2_body_read_ext(void*        session,
                                           int32_t      stream_id,
                                           csilk_ctx_t* c,
                                           uint8_t*     buf,
                                           size_t       length,
                                           uint32_t*    data_flags,
                                           ssize_t*     out_ret);

/** @brief Return non-zero if @p server has registered streaming body route prefixes. */
CSILK_INTERNAL int _csilk_body_stream_has_routes(csilk_server_t* server);

/** @brief Match registered streaming body routes against parsed request method/path.
 *  Returns 1 if attached, 0 otherwise. */
CSILK_INTERNAL int _csilk_body_stream_try_attach(csilk_server_t* server, csilk_ctx_t* c);

/** @brief Deliver an incoming body chunk to an active streaming request callback.
 *  Returns 0 on success, -1 if callback aborted or invalid state. */
CSILK_INTERNAL int
_csilk_body_stream_feed(csilk_ctx_t* c, const uint8_t* data, size_t len, int is_last);

/** @brief Ensure CSILK_CAP_BODY_STREAM_OPS is registered and statically linked. */
CSILK_INTERNAL void _csilk_body_stream_spi_register(void);

/** @brief Ensure CSILK_CAP_HTTP_CLIENT_OPS is registered and statically linked. */
CSILK_INTERNAL void _csilk_http_client_spi_register(void);

/** @brief Ensure CSILK_CAP_CONFIG_RELOAD_OPS is registered and statically linked. */
CSILK_INTERNAL void _csilk_config_reload_spi_register(void);

#endif /* CSILK_SERVER_INTERNAL_H */
