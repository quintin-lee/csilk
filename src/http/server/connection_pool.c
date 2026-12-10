/**
 * @file connection_pool.c
 * @brief Connection pool, arena pool, and read buffer pool management.
 */

#include <assert.h>
#include "csilk/core/platform.h"
#include <nghttp2/nghttp2.h>
#include <openssl/ssl.h>
#include "internal/srv_internal.h"
#include "internal/srv_impl.h"
#include "csilk/core/http/h2.h"

/* --- Buffer allocation --- */

/** @brief Forward declaration for pool_get_read_buf. */
static void pool_get_read_buf(worker_pool_t* wp, size_t suggested_size, csilk_io_buf_t* buf);

/** @brief I/O buffer allocation callback — allocates a receive buffer.
 *
 * Allocates a buffer of the suggested size using malloc. The buffer is freed
 * by the I/O backend after the read callback is invoked (libuv path).
 *
 * @param handle          The I/O handle that will read into the buffer.
 * @param suggested_size  Recommended buffer size from the I/O backend.
 * @param buf             [out] Pointer to the csilk_io_buf_t to populate.
 */
void
alloc_buffer(csilk_io_handle_t* handle, size_t suggested_size, csilk_io_buf_t* buf)
{
    worker_pool_t* wp = NULL;
    if (handle && handle->data) {
        csilk_client_t* client = (csilk_client_t*)handle->data;
        wp = client->owner_pool;
    }
    pool_get_read_buf(wp, suggested_size, buf);
}

/* --- Client and Worker Pool Atomic Initializers --- */

/** @brief Centralized initialization for all client connection atomic fields. */
void
_csilk_client_atomics_init(csilk_client_t* client)
{
    if (!client) {
        return;
    }
    atomic_init(&client->ref_count, 0);
    atomic_init(&client->pending_io, 0);
}

/** @brief Centralized initialization for all worker pool atomic fields. */
void
_csilk_worker_pool_atomics_init(worker_pool_t* wp, csilk_server_t* server, int worker_index)
{
    if (!wp) {
        return;
    }
    wp->server = server;
    wp->worker_index = worker_index;
    atomic_init(&wp->client_pool_count, 0);
    atomic_init(&wp->active_connections, 0);
    atomic_init(&wp->arena_pool_count, 0);
    for (int tier = 0; tier < CSILK_READ_BUF_TIER_COUNT; tier++) {
        atomic_init(&wp->read_buf_counts[tier], 0);
    }
    for (int i = 0; i < CSILK_CLIENT_POOL_SIZE; i++) {
        wp->client_pool[i] = NULL;
    }
    atomic_init(&wp->dispatch_active, false);
    csilk_lfq_init(&wp->dispatch_queue);
}

/* --- Connection pool (per-worker, lock-free) --- */

/** @brief Get a client connection object from the worker-local free pool or
 *  allocate a new one.
 *
 * In multi-worker mode, each worker thread has its own pool with no shared
 * state — pool_get is a pure thread-local O(1) operation with zero locking.
 *
 * @param wp The worker pool (must not be NULL).
 * @return A csilk_client_t ready for use, or NULL on allocation failure.
 */
csilk_client_t*
pool_get(worker_pool_t* wp)
{
    csilk_client_t* client = NULL;
    if (wp) {
        int cnt = atomic_load_explicit(&wp->client_pool_count, memory_order_relaxed);
        if (cnt > 0) {
            CSILK_POOL_STAT_GET(CSILK_POOL_STAT_CONNECTION, true);
            client = wp->client_pool[cnt - 1];
            atomic_store_explicit(&wp->client_pool_count, cnt - 1, memory_order_relaxed);
            CSILK_POOL_STAT_RETAINED(CSILK_POOL_STAT_CONNECTION, (uint64_t)(cnt - 1));
        }
    }
    if (!client) {
        CSILK_POOL_STAT_GET(CSILK_POOL_STAT_CONNECTION, false);
        client = calloc(1, sizeof(csilk_client_t));
        if (client) {
            CSILK_POOL_STAT_ALLOC(CSILK_POOL_STAT_CONNECTION);
            _csilk_client_atomics_init(client);
        }
    }
    if (client) {
        if (wp) {
            atomic_fetch_add_explicit(&wp->active_connections, 1, memory_order_relaxed);
        }
        uint64_t gen = client->generation + 1;
        if (gen == 0) {
            gen = 1;
        }
        _csilk_conn_set_state(client, CSILK_CONN_INIT);
        client->generation = gen;

        atomic_store_explicit(&client->ref_count, 0, memory_order_relaxed);
        atomic_store_explicit(&client->pending_io, 0, memory_order_relaxed);
        atomic_store_explicit(&client->ctx.conn_closed, 0, memory_order_relaxed);
        client->ctx.file_fd = -1;
        client->primary_write_in_flight = 0;
        client->close_after_write = 0;
        client->pending_writes = 0;
    }
    return client;
}

/** @brief Reset only the mutable/hot request and connection fields during recycling.
 *
 * Avoids expensive full-struct memset (which blows CPU caches and clears
 * immutable handle memory) while preserving generation counters and pre-allocated
 * I/O buffers.
 *
 * @param client The client connection to reset.
 */
static void
reset_hot_state(csilk_client_t* client)
{
    if (client->ssl) {
        SSL_free(client->ssl);
        client->ssl = NULL;
        client->read_bio = NULL;
        client->write_bio = NULL;
    }
    if (client->h2_session) {
        nghttp2_session_del(client->h2_session);
        client->h2_session = NULL;
    }
    csilk_h2_free_streams(client);
    client->h3_conn = NULL;

    /* Connection lifecycle and parser flags */
    _csilk_conn_set_state(client, CSILK_CONN_INIT);
    atomic_store(&client->ref_count, 0);
    atomic_store(&client->pending_io, 0);
    client->read_paused = 0;
    client->read_active = 0;
    client->keep_alive = 0;
    if (client->primary_write_in_flight) {
        free(client->primary_write_req.data);
        client->primary_write_req.data = NULL;
        client->primary_write_in_flight = 0;
    }
    client->close_after_write = 0;
    client->pending_writes = 0;
    client->pending_write_bytes = 0;
    client->wq_ring_head = 0;
    client->wq_ring_count = 0;
    free(client->pipeline_buf);
    client->pipeline_buf = NULL;
    client->pipeline_len = 0;
    client->in_read_execute = 0;
    client->msg_active = 0;
    client->pipeline_draining = 0;
    client->h2_in_recv = 0;
    client->tls_defer_flush = 0;
    client->protocol = CSILK_PROTO_HTTP1;
    client->total_header_size = 0;
    client->header_count = 0;
    client->current_url.data = NULL;
    client->current_url.len = 0;
    client->current_header_field.data = NULL;
    client->current_header_field.len = 0;
    client->current_header_value.data = NULL;
    client->current_header_value.len = 0;
    client->next = NULL;
    client->prev = NULL;
    client->server = NULL;
    client->owner_pool = NULL;

    /* Context mutable state */
    client->ctx.handler_index = -1;
    client->ctx.handlers = NULL;
    client->ctx.handler_count = 0;
    client->ctx.aborted = 0;
    client->ctx.panicked = 0;
    client->ctx.defer_head = NULL;
    client->ctx.params_count = 0;
    client->ctx.is_websocket = 0;
    client->ctx.is_sse = 0;
    client->ctx.is_async = 0;
    client->ctx.response_started = 0;
    client->ctx.write_paused = 0;
    client->ctx.on_drain = NULL;
    client->ctx.on_drain_data = NULL;
    client->ctx.file_fd = -1;
    client->ctx.file_offset = 0;
    client->ctx.file_size = 0;
    client->ctx.storage_head = NULL;
    client->ctx.stream_id = 0;
    client->ctx.next_stream = NULL;
    atomic_store_explicit(&client->ctx.conn_closed, 0, memory_order_relaxed);
    client->ctx.on_ws_message = NULL;
    client->ctx.on_ws_send = NULL;
    client->ctx.body_stream_cb = NULL;
    client->ctx.body_stream_udata = NULL;
    client->ctx.body_stream_active = 0;
    client->ctx.body_stream_finalized = 0;
    client->ctx.request_finalized = 0;
    client->ctx.read_buffers = client->ctx.read_buffers_embedded;
    client->ctx.read_buffers_count = 0;
    client->ctx.read_buffers_capacity = CSILK_READ_BUF_EMBEDDED;
    client->ctx.read_buf_sizes = client->ctx.read_buf_sizes_embedded;
    if (client->ctx.ws_buf) {
        free(client->ctx.ws_buf);
        client->ctx.ws_buf = NULL;
    }
    client->ctx.ws_buf_len = 0;
    client->ctx.ws_buf_cap = 0;
    client->ctx.ws_buf_off = 0;
    if (client->ctx.ws_frag_buf) {
        free(client->ctx.ws_frag_buf);
        client->ctx.ws_frag_buf = NULL;
    }
    client->ctx.ws_frag_len = 0;
    client->ctx.ws_frag_cap = 0;
    client->ctx.ws_frag_opcode = 0;
    memset(client->ctx.request_id, 0, sizeof(client->ctx.request_id));
}

/** @brief Return a client to the worker-local free pool for reuse.
 *
 * SSL and H2 sessions are cleaned before returning. Only hot mutable state is
 * reset via reset_hot_state() to avoid cache eviction from full struct zeroing.
 * If the pool has room, the client is saved for reuse; otherwise freed. No lock
 * — only the owning event-loop thread accesses this.
 *
 * @param wp     The worker pool (derived from client->owner_pool).
 * @param client The client to return (must not be used after this call).
 */
void
pool_put(worker_pool_t* wp, csilk_client_t* client)
{
    if (!client) {
        return;
    }
    if (wp) {
        assert(_csilk_is_owner_worker_thread(wp) && "pool_put called from non-owner worker thread");
        atomic_fetch_sub_explicit(&wp->active_connections, 1, memory_order_relaxed);
    }
    reset_hot_state(client);
    if (wp) {
        int cnt = atomic_load_explicit(&wp->client_pool_count, memory_order_relaxed);
        if (cnt < CSILK_CLIENT_POOL_SIZE) {
            wp->client_pool[cnt] = client;
            atomic_store_explicit(&wp->client_pool_count, cnt + 1, memory_order_relaxed);
            CSILK_POOL_STAT_RETAINED(CSILK_POOL_STAT_CONNECTION, (uint64_t)(cnt + 1));
            return;
        }
    }
    CSILK_POOL_STAT_FREE(CSILK_POOL_STAT_CONNECTION);
    free(client);
}

/* --- Arena pool --- */

/** @brief Get a pre-allocated arena from the worker-local arena pool.
 *
 * Pops a pre-allocated arena from the pool. If the pool is empty, falls back
 * to creating a new arena on the fly. Pre-allocated arenas already have their
 * first chunk ready, so the hot path avoids aligned_alloc entirely.
 *
 * @param wp The worker pool (must not be NULL).
 * @return A csilk_arena_t ready for use, or NULL on allocation failure.
 */
csilk_arena_t*
pool_get_arena(worker_pool_t* wp)
{
    if (!wp) {
        return csilk_arena_new(CSILK_DEFAULT_ARENA_SIZE);
    }
    csilk_arena_t* arena = NULL;
    int            cnt = atomic_load_explicit(&wp->arena_pool_count, memory_order_relaxed);
    if (cnt > 0) {
        CSILK_POOL_STAT_GET(CSILK_POOL_STAT_ARENA, true);
        arena = wp->arena_pool[cnt - 1];
        atomic_store_explicit(&wp->arena_pool_count, cnt - 1, memory_order_relaxed);
        CSILK_POOL_STAT_RETAINED(CSILK_POOL_STAT_ARENA, (uint64_t)(cnt - 1));
    } else {
        CSILK_POOL_STAT_GET(CSILK_POOL_STAT_ARENA, false);
        arena = csilk_arena_new(CSILK_DEFAULT_ARENA_SIZE);
        if (arena && wp->server->config.enable_arena_alignment) {
            csilk_arena_set_alignment(arena, 1);
        }
    }
    return arena;
}

/** @brief Return an arena to the worker-local arena pool for reuse.
 *
 * Resets the arena (zero-clear, no system calls) and pushes it back into
 * the pool. If the pool is full, frees the arena normally.
 *
 * @param wp    The worker pool.
 * @param arena The arena to return (must not be used after this call).
 */
void
pool_put_arena(worker_pool_t* wp, csilk_arena_t* arena)
{
    if (!arena) {
        return;
    }
    csilk_arena_reset(arena);
    if (wp) {
        int cnt = atomic_load_explicit(&wp->arena_pool_count, memory_order_relaxed);
        if (cnt < CSILK_CLIENT_POOL_SIZE) {
            wp->arena_pool[cnt] = arena;
            atomic_store_explicit(&wp->arena_pool_count, cnt + 1, memory_order_relaxed);
            CSILK_POOL_STAT_RETAINED(CSILK_POOL_STAT_ARENA, (uint64_t)(cnt + 1));
            return;
        }
    }
    CSILK_POOL_STAT_FREE(CSILK_POOL_STAT_ARENA);
    csilk_arena_free(arena);
}

/** @brief Pre-populate the worker-local arena pool with ready-to-use arenas.
 *
 * Each pre-allocated arena has its first chunk already allocated and reset,
 * so the hot accept path (on_new_connection) performs zero aligned_alloc
 * calls — the arena is popped from the pool and used immediately.
 *
 * Alignment is set according to the server config at pre-alloc time so it
 * does not need to be repeated per-connection.
 *
 * @param wp The worker pool to initialise.
 */
void
_csilk_worker_init_arena_pool(worker_pool_t* wp)
{
    /* Free any arenas already in the pool to avoid leaking them when
     * pre-allocating fresh arenas. */
    int old_count = atomic_load_explicit(&wp->arena_pool_count, memory_order_relaxed);
    for (int i = 0; i < old_count; i++) {
        if (wp->arena_pool[i]) {
            csilk_arena_free(wp->arena_pool[i]);
            wp->arena_pool[i] = NULL;
        }
    }
    int align = wp->server ? wp->server->config.enable_arena_alignment : 0;
    int count = 0;
    for (int i = 0; i < CSILK_CLIENT_POOL_SIZE; i++) {
        csilk_arena_t* a = csilk_arena_new(CSILK_DEFAULT_ARENA_SIZE);
        CSILK_POOL_STAT_ALLOC(CSILK_POOL_STAT_ARENA);
        if (!a) {
            break;
        }
        if (align) {
            csilk_arena_set_alignment(a, 1);
        }
        /* Pre-allocate the first chunk so csilk_arena_alloc in the hot
         * path always hits the fast (bump) path. */
        void* p = csilk_arena_alloc(a, 1);
        if (!p) {
            csilk_arena_free(a);
            break;
        }
        csilk_arena_reset(a);
        wp->arena_pool[count++] = a;
    }
    atomic_store_explicit(&wp->arena_pool_count, count, memory_order_relaxed);
}

/* --- Read buffer pool (three-tier: 4KB / 16KB / 64KB) --- */

/** @brief Select the tier index for a given buffer size.
 *
 * Returns the smallest tier whose capacity is >= suggested_size.
 * Falls back to the largest tier if no smaller tier fits.
 *
 * @param suggested_size Requested buffer size in bytes.
 * @return Tier index (0 = 4KB, 1 = 16KB, 2 = 64KB).
 */
static int
read_buf_tier_index(size_t suggested_size)
{
    if (suggested_size <= CSILK_READ_BUF_4KB) {
        return 0;
    }
    if (suggested_size <= CSILK_READ_BUF_16KB) {
        return 1;
    }
    return 2;
}

/** @brief Get a read buffer from the worker-local pool.
 *
 * Pops a buffer from the tier matching suggested_size. If the tier is empty,
 * falls back to malloc. The buffer is returned via @p buf.
 *
 * @param wp             The worker pool (must not be NULL).
 * @param suggested_size Requested buffer size.
 * @param buf            [out] Populated with base pointer and length.
 */
static void
pool_get_read_buf(worker_pool_t* wp, size_t suggested_size, csilk_io_buf_t* buf)
{
    int    tier = read_buf_tier_index(suggested_size);
    size_t tier_size;
    switch (tier) {
    case 0:
        tier_size = CSILK_READ_BUF_4KB;
        break;
    case 1:
        tier_size = CSILK_READ_BUF_16KB;
        break;
    default:
        tier_size = CSILK_READ_BUF_64KB;
        break;
    }

    if (wp) {
        int cnt = atomic_load_explicit(&wp->read_buf_counts[tier], memory_order_relaxed);
        if (cnt > 0) {
            CSILK_POOL_STAT_GET(CSILK_POOL_STAT_READ_BUFFER, true);
            buf->base = (char*)wp->read_buf_tiers[tier][cnt - 1];
            buf->len = tier_size;
            atomic_store_explicit(&wp->read_buf_counts[tier], cnt - 1, memory_order_relaxed);
            CSILK_POOL_STAT_RETAINED(CSILK_POOL_STAT_READ_BUFFER, (uint64_t)(cnt - 1));
            return;
        }
    }
    CSILK_POOL_STAT_GET(CSILK_POOL_STAT_READ_BUFFER, false);
    CSILK_POOL_STAT_ALLOC(CSILK_POOL_STAT_READ_BUFFER);
    buf->base = (char*)malloc(tier_size);
    buf->len = tier_size;
}

/** @brief Return a read buffer to the worker-local pool.
 *
 * Pushes the buffer back onto the appropriate tier's free list.
 * If the tier is full, the buffer is freed instead.
 *
 * @param wp     The worker pool (may be NULL — falls back to free).
 * @param base   Buffer pointer to return.
 * @param size   Buffer capacity (used to select the tier).
 */
void
pool_put_read_buf(worker_pool_t* wp, char* base, size_t size)
{
    if (!base || !wp) {
        free(base);
        return;
    }
    int tier = read_buf_tier_index(size);
    int cnt = atomic_load_explicit(&wp->read_buf_counts[tier], memory_order_relaxed);
    if (cnt < CSILK_READ_BUF_POOL_SIZE) {
        wp->read_buf_tiers[tier][cnt] = (void*)base;
        atomic_store_explicit(&wp->read_buf_counts[tier], cnt + 1, memory_order_relaxed);
        CSILK_POOL_STAT_RETAINED(CSILK_POOL_STAT_READ_BUFFER, (uint64_t)(cnt + 1));
    } else {
        CSILK_POOL_STAT_FREE(CSILK_POOL_STAT_READ_BUFFER);
        free(base);
    }
}

/** @brief Pre-allocate buffers for each tier of the read buffer pool.
 *
 * Called once per worker at startup. Each tier gets CSILK_READ_BUF_POOL_SIZE
 * pre-allocated buffers of the corresponding size.
 *
 * @param wp The worker pool to initialise (must not be NULL).
 */
void
_csilk_worker_init_read_buf_pool(worker_pool_t* wp)
{
    const size_t tier_sizes[] = {CSILK_READ_BUF_4KB, CSILK_READ_BUF_16KB, CSILK_READ_BUF_64KB};
    for (int tier = 0; tier < CSILK_READ_BUF_TIER_COUNT; tier++) {
        int count = 0;
        for (int i = 0; i < CSILK_READ_BUF_POOL_SIZE; i++) {
            void* p = malloc(tier_sizes[tier]);
            CSILK_POOL_STAT_ALLOC(CSILK_POOL_STAT_READ_BUFFER);
            if (!p) {
                break;
            }
            wp->read_buf_tiers[tier][count++] = p;
        }
        atomic_store_explicit(&wp->read_buf_counts[tier], count, memory_order_relaxed);
    }
}
