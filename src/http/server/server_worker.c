/**
 * @file server_worker.c
 * @brief Multi-worker threading — SO_REUSEPORT binding, CPU pinning, task dispatch.
 *
 * @copyright MIT License
 */

#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "csilk/core/platform.h"

#include "internal/ctx_internal.h"
#include "internal/internal.h"
#include "csilk/core/sync.h"
#include "internal/srv_internal.h"
#include "internal/srv_impl.h"

#ifndef UV_HANDLE_BOUND
#define UV_HANDLE_BOUND 0x00002000
#endif

/* --- Producer-Safe Dispatch Task Cache --- */

#define CSILK_DISPATCH_TLS_CAPACITY 64

typedef struct {
    csilk_dispatch_task_t* items[CSILK_DISPATCH_TLS_CAPACITY];
    int                    count;
} csilk_dispatch_tls_cache_t;

static _Thread_local csilk_dispatch_tls_cache_t g_dispatch_tls_cache = {.count = 0};
static _Thread_local bool                       g_dispatch_tls_registered = false;

static csilk_key_t  g_dispatch_tls_key;
static csilk_once_t g_dispatch_tls_once = CSILK_ONCE_INIT;

static void
dispatch_tls_cleanup(void* unused)
{
    (void)unused;
    while (g_dispatch_tls_cache.count > 0) {
        csilk_dispatch_task_t* task = g_dispatch_tls_cache.items[--g_dispatch_tls_cache.count];
        free(task);
    }
}

static void
dispatch_init_tls_key(void)
{
    csilk_key_create(&g_dispatch_tls_key, dispatch_tls_cleanup);
    atexit(_csilk_dispatch_pool_cleanup);
}

static inline void
ensure_dispatch_tls_registered(void)
{
    if (__builtin_expect(!g_dispatch_tls_registered, 0)) {
        csilk_once(&g_dispatch_tls_once, dispatch_init_tls_key);
        if (!csilk_key_get(g_dispatch_tls_key)) {
            csilk_key_set(g_dispatch_tls_key, (void*)1);
        }
        g_dispatch_tls_registered = true;
    }
}

csilk_dispatch_task_t*
_csilk_dispatch_task_alloc(void)
{
    ensure_dispatch_tls_registered();

    /* Fast path from thread-local cache */
    if (g_dispatch_tls_cache.count > 0) {
        return g_dispatch_tls_cache.items[--g_dispatch_tls_cache.count];
    }

    /* Direct allocator fallback */
    csilk_dispatch_task_t* task = (csilk_dispatch_task_t*)malloc(sizeof(csilk_dispatch_task_t));
    return task;
}

void
_csilk_dispatch_task_free(csilk_dispatch_task_t* task)
{
    if (!task) {
        return;
    }

    ensure_dispatch_tls_registered();

    /* Fast path to thread-local cache */
    if (g_dispatch_tls_cache.count < CSILK_DISPATCH_TLS_CAPACITY) {
        g_dispatch_tls_cache.items[g_dispatch_tls_cache.count++] = task;
        return;
    }

    /* Free to OS */
    free(task);
}

void
_csilk_dispatch_pool_cleanup(void)
{
    /* Clean up caller thread's TLS cache */
    dispatch_tls_cleanup(NULL);
}

void
_csilk_worker_drain_dispatch(worker_pool_t* wp)
{
    if (!wp) {
        return;
    }

    csilk_lfq_node_t* node = csilk_lfq_dequeue(&wp->dispatch_queue);
    while (node) {
        csilk_dispatch_task_t* task = (csilk_dispatch_task_t*)node;
        csilk_client_t*        client = task->client;
        if (task->cb) {
            task->cb(task->arg);
        }
        if (client) {
            _csilk_client_unref(client);
        }
        _csilk_dispatch_task_free(task);
        node = csilk_lfq_dequeue(&wp->dispatch_queue);
    }
}

/**
 * @brief Drain and invoke tasks queued on a worker's dispatch async handle.
 * @param[in] handle async handle whose data points at the worker_pool_t.
 * @note Dequeues every csilk_dispatch_task_t from the worker dispatch queue and
 *       runs its callback, freeing each task afterwards. No-op if the pool is
 *       NULL. Runs on the worker loop when the async is signaled.
 */
static void
on_dispatch_async(csilk_io_async_t* handle)
{
    worker_pool_t* wp = (worker_pool_t*)handle->data;
    _csilk_worker_drain_dispatch(wp);
}

/**
 * @brief Initialize the worker-pool dispatch async channel.
 * @param[in] wp   Worker pool whose dispatch queue is initialized.
 * @param[in] loop Event loop on which the dispatch async is registered.
 * @note Initializes the lock-free dispatch queue and registers on_dispatch_async
 *       as the async callback; the async handle's data is set to the pool.
 */
void
_csilk_worker_init_dispatch(worker_pool_t* wp, csilk_io_loop_t* loop)
{
    atomic_store_explicit(&wp->dispatch_active, false, memory_order_relaxed);
    csilk_lfq_init(&wp->dispatch_queue);
    if (csilk_io_async_init(loop, &wp->dispatch_async, on_dispatch_async) == 0) {
        wp->dispatch_async.data = wp;
        atomic_store_explicit(&wp->dispatch_active, true, memory_order_release);
    }
}

/**
 * @brief Queue a callback to run on the owning worker's event loop.
 *
 * @param[in] c   Request context whose internal client identifies the target worker.
 * @param[in] cb  Callback function to invoke with @p arg on the target worker loop.
 * @param[in] arg User closure argument passed to @p cb.
 *
 * @note Thread-Safety: Safe to call from any thread or worker. This is the official mechanism
 *       for cross-worker communication to preserve strict single-thread confinement of
 *       wp->active_clients and connection state.
 * @note Allocates a task from the producer-safe task pool (or falls back to malloc),
 *       enqueues it on the worker's lock-free dispatch queue, and signals the async handle.
 */
CSILK_INTERNAL int
_csilk_dispatch_try(csilk_ctx_t* c, void (*cb)(void* arg), void* arg)
{
    if (!c || !c->_internal_client || !cb) {
        return -1;
    }
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    worker_pool_t*  wp = client->owner_pool;
    if (!wp || !atomic_load_explicit(&wp->dispatch_active, memory_order_acquire)) {
        return -1;
    }

    csilk_dispatch_task_t* task = _csilk_dispatch_task_alloc();
    if (!task) {
        return -1;
    }
    task->cb = cb;
    task->arg = arg;
    task->client = client;
    _csilk_client_ref(client);
    csilk_lfq_enqueue(&wp->dispatch_queue, &task->lfq_node);

    if (atomic_load_explicit(&wp->dispatch_active, memory_order_acquire)) {
        int rc = csilk_io_async_send(&wp->dispatch_async);
        if (rc < 0) {
            CSILK_LOG_W("Dispatch: csilk_io_async_send failed (%s); task remains queued for drain",
                        csilk_io_strerror(rc));
        }
    }
    return 0;
}

int
csilk_dispatch_try(csilk_ctx_t* c, void (*cb)(void* arg), void* arg)
{
    return _csilk_dispatch_try(c, cb, arg);
}

void
csilk_dispatch(csilk_ctx_t* c, void (*cb)(void* arg), void* arg)
{
    (void)_csilk_dispatch_try(c, cb, arg);
}

/* --- CPU pinning (topology-aware, physical cores first) --- */

#ifndef _WIN32
enum { CSILK_MAX_TOPOLOGY_CPUS = 1024 };

typedef struct {
    int cpu_id;
    int package_id;
    int core_id;
    int max_freq_khz;
} csilk_cpu_info_t;

static int          g_cpu_order[CSILK_MAX_TOPOLOGY_CPUS];
static int          g_cpu_order_count = 0;
static csilk_once_t g_cpu_order_once = CSILK_ONCE_INIT;

#ifdef __linux__
static int
read_sysfs_int(const char* path, int fallback)
{
    FILE* fp = fopen(path, "r");
    if (!fp) {
        return fallback;
    }
    int val = fallback;
    if (fscanf(fp, "%d", &val) != 1) {
        val = fallback;
    }
    fclose(fp);
    return val;
}

static int
cmp_cpu_info_desc_freq(const void* a, const void* b)
{
    const csilk_cpu_info_t* ca = (const csilk_cpu_info_t*)a;
    const csilk_cpu_info_t* cb = (const csilk_cpu_info_t*)b;
    if (ca->max_freq_khz != cb->max_freq_khz) {
        return (cb->max_freq_khz > ca->max_freq_khz) ? 1 : -1;
    }
    return (ca->cpu_id > cb->cpu_id) - (ca->cpu_id < cb->cpu_id);
}
#endif

static void
init_cpu_order_once(void)
{
    long online_cores = sysconf(_SC_NPROCESSORS_ONLN);
    if (online_cores <= 0) {
        g_cpu_order_count = 0;
        return;
    }

#ifdef __linux__
    long conf_cores = sysconf(_SC_NPROCESSORS_CONF);
    if (conf_cores < online_cores) {
        conf_cores = online_cores;
    }
    if (conf_cores > CSILK_MAX_TOPOLOGY_CPUS) {
        conf_cores = CSILK_MAX_TOPOLOGY_CPUS;
    }

    csilk_cpu_info_t primary[CSILK_MAX_TOPOLOGY_CPUS];
    csilk_cpu_info_t siblings[CSILK_MAX_TOPOLOGY_CPUS];
    int              primary_count = 0;
    int              sibling_count = 0;

    for (int cpu = 0; cpu < (int)conf_cores; cpu++) {
        char path[128];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/online", cpu);
        if (read_sysfs_int(path, 1) == 0) {
            continue;
        }

        snprintf(
            path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/physical_package_id", cpu);
        int pkg = read_sysfs_int(path, 0);

        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/topology/core_id", cpu);
        int core = read_sysfs_int(path, cpu);

        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", cpu);
        int freq = read_sysfs_int(path, 0);

        csilk_cpu_info_t info = {
            .cpu_id = cpu,
            .package_id = pkg,
            .core_id = core,
            .max_freq_khz = freq,
        };

        bool seen_core = false;
        for (int i = 0; i < primary_count; i++) {
            if (primary[i].package_id == pkg && primary[i].core_id == core) {
                seen_core = true;
                break;
            }
        }
        if (!seen_core) {
            primary[primary_count++] = info;
        } else {
            siblings[sibling_count++] = info;
        }
    }

    if (primary_count > 0) {
        qsort(primary, (size_t)primary_count, sizeof(primary[0]), cmp_cpu_info_desc_freq);
        qsort(siblings, (size_t)sibling_count, sizeof(siblings[0]), cmp_cpu_info_desc_freq);
        int out = 0;
        for (int i = 0; i < primary_count && out < CSILK_MAX_TOPOLOGY_CPUS; i++) {
            g_cpu_order[out++] = primary[i].cpu_id;
        }
        for (int i = 0; i < sibling_count && out < CSILK_MAX_TOPOLOGY_CPUS; i++) {
            g_cpu_order[out++] = siblings[i].cpu_id;
        }
        g_cpu_order_count = out;
        return;
    }
#endif

    int fallback_count =
        online_cores > CSILK_MAX_TOPOLOGY_CPUS ? CSILK_MAX_TOPOLOGY_CPUS : (int)online_cores;
    for (int i = 0; i < fallback_count; i++) {
        g_cpu_order[i] = i;
    }
    g_cpu_order_count = fallback_count;
}

static int
resolve_worker_cpu(int worker_index)
{
    csilk_once(&g_cpu_order_once, init_cpu_order_once);
    if (g_cpu_order_count <= 0) {
        return -1;
    }
    int idx = worker_index >= 0 ? (worker_index % g_cpu_order_count) : 0;
    return g_cpu_order[idx];
}
#endif

static int
pin_worker_thread(int worker_index, char* oldmask_out, int oldmask_sz)
{
#ifndef _WIN32
    int mask_sz = csilk_thread_cpumask_size();
    if (mask_sz <= 0) {
        return -1;
    }
    int target_core = resolve_worker_cpu(worker_index);
    if (target_core < 0 || target_core >= mask_sz) {
        return -1;
    }
    char* cpuset = calloc((size_t)mask_sz, 1);
    if (!cpuset) {
        return -1;
    }
    cpuset[target_core] = 1;
    csilk_thread_t tid = csilk_thread_self();
    char*          old_ptr = (oldmask_out && oldmask_sz >= mask_sz) ? oldmask_out : NULL;
    int            rc = csilk_thread_setaffinity(&tid, cpuset, old_ptr, mask_sz);
    free(cpuset);
    if (rc == 0) {
        CSILK_LOG_I("Server: Pinned worker thread %d to CPU core %d", worker_index, target_core);
    }
    return rc;
#else
    (void)worker_index;
    (void)oldmask_out;
    (void)oldmask_sz;
    return 0;
#endif
}

CSILK_INTERNAL char*
_csilk_worker0_pin_save(int* out_mask_sz)
{
    if (out_mask_sz) {
        *out_mask_sz = 0;
    }
#ifndef _WIN32
    int mask_sz = csilk_thread_cpumask_size();
    if (mask_sz <= 0) {
        return NULL;
    }
    char* saved = calloc((size_t)mask_sz, 1);
    if (!saved) {
        return NULL;
    }
    if (pin_worker_thread(0, saved, mask_sz) != 0) {
        free(saved);
        return NULL;
    }
    if (out_mask_sz) {
        *out_mask_sz = mask_sz;
    }
    return saved;
#else
    return NULL;
#endif
}

CSILK_INTERNAL void
_csilk_worker0_pin_restore(char* oldmask, int mask_sz)
{
    if (!oldmask) {
        return;
    }
#ifndef _WIN32
    int expected = csilk_thread_cpumask_size();
    if (expected > 0 && mask_sz >= expected) {
        csilk_thread_t tid = csilk_thread_self();
        (void)csilk_thread_setaffinity(&tid, oldmask, NULL, expected);
    }
#else
    (void)mask_sz;
#endif
    free(oldmask);
}

/* --- Bind and listen --- */

/** @brief Create, bind, and listen on a TCP socket with optional SO_REUSEPORT. */
int
bind_and_listen(csilk_io_loop_t* loop,
                csilk_io_tcp_t*  out_handle,
                int              port,
                int              backlog,
                bool             reuseport,
                int              worker_index)
{
#ifndef _WIN32
    if (reuseport) {
        int fd;
#ifdef __APPLE__
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) {
            int flags = fcntl(fd, F_GETFL, 0);
            fcntl(fd, F_SETFL, flags | O_NONBLOCK);
        }
#else
        fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK, 0);
#endif
        if (fd < 0) {
            return -1;
        }
        int on = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
        setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on));
        (void)worker_index;
        struct sockaddr_in addr;
        csilk_io_ip4_addr("0.0.0.0", port, &addr);
        if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
            close(fd);
            return -1;
        }
        if (listen(fd, backlog) < 0) {
            close(fd);
            return -1;
        }
        void* data = out_handle->data;
        int   r = csilk_io_tcp_init(loop, out_handle);
        if (r < 0) {
            close(fd);
            return -1;
        }
        out_handle->data = data;
        r = csilk_io_tcp_open(out_handle, (csilk_io_os_sock_t)fd);
        if (r < 0) {
            close(fd);
            return -1;
        }
        out_handle->flags |= UV_HANDLE_BOUND;
        return csilk_io_listen((csilk_io_stream_t*)out_handle, backlog, on_new_connection);
    }
#endif
    void* data = out_handle->data;
    int   r = csilk_io_tcp_init(loop, out_handle);
    if (r < 0) {
        return -1;
    }
    out_handle->data = data;
    struct sockaddr_in addr;
    csilk_io_ip4_addr("0.0.0.0", port, &addr);
    r = csilk_io_tcp_bind(out_handle, (const struct sockaddr*)&addr, 0);
    if (r < 0) {
        return -1;
    }
    return csilk_io_listen((csilk_io_stream_t*)out_handle, backlog, on_new_connection);
}

/* --- Worker thread --- */

/** @brief Worker thread entry point for multi-threaded SO_REUSEPORT mode. */
void
worker_thread(void* arg)
{
    worker_data_t*   data = (worker_data_t*)arg;
    worker_pool_t*   wp = data->wp;
    csilk_server_t*  server = wp->server;
    int              port = data->port;
    csilk_barrier_t* barrier = data->barrier;

    _csilk_worker_set_current_pool(wp);
    (void)pin_worker_thread(wp->worker_index, NULL, 0);

    csilk_io_loop_t* loop_ptr = &wp->loop;

#ifdef __APPLE__
    setenv("UV_KQUEUE_OOB", "1", 0);
#endif

    csilk_io_loop_init(loop_ptr);

    wp->loop_ptr = loop_ptr;
    wp->server_handle.data = wp;

    _csilk_worker_init_arena_pool(wp);
    _csilk_worker_init_read_buf_pool(wp);
    _csilk_worker_init_dispatch(wp, loop_ptr);

    wp->stop_data = (worker_stop_data_t){loop_ptr, &wp->server_handle, server, wp->worker_index};
    csilk_io_async_init(loop_ptr, &wp->stop_async, on_worker_stop_async);
    wp->stop_async.data = &wp->stop_data;

    int bind_res = bind_and_listen(
        loop_ptr, &wp->server_handle, port, server->config.listen_backlog, true, wp->worker_index);
    if (bind_res < 0) {
        CSILK_LOG_E("Server: worker %d failed to bind and listen", wp->worker_index);
        atomic_store_explicit(&data->success, 0, memory_order_relaxed);
        if (barrier) {
            csilk_barrier_wait(barrier);
        }
        atomic_store_explicit(&wp->dispatch_active, false, memory_order_release);
        csilk_io_close((csilk_io_handle_t*)&wp->dispatch_async, NULL);
        csilk_io_close((csilk_io_handle_t*)&wp->stop_async, NULL);
        for (int i = 0; i < 100 && csilk_io_loop_alive(loop_ptr); i++) {
            csilk_io_run(loop_ptr, CSILK_IO_RUN_NOWAIT);
        }
        csilk_io_loop_close(loop_ptr);
        return;
    }

    if (server->h3_state && server->h3_state->port > 0 && server->h3_state->worker_init) {
        server->h3_state->worker_init(server, wp, loop_ptr);
    }

    atomic_store_explicit(&data->success, 1, memory_order_release);
    if (barrier) {
        csilk_barrier_wait(barrier);
    }

    csilk_io_run(loop_ptr, CSILK_IO_RUN_DEFAULT);
    for (int i = 0; i < 1000 && csilk_io_loop_alive(loop_ptr); i++) {
        csilk_io_run(loop_ptr, CSILK_IO_RUN_NOWAIT);
    }
    /* Drain queued cross-thread tasks while remaining clients are still valid
     * so in-flight callbacks never dereference destroyed client pointers. */
    _csilk_worker_drain_dispatch(wp);
    /* Ensure any active client whose handle close did not complete inside
     * the drain window is closed and returned to the worker pool before
     * the loop closes and csilk_server_free() releases pool entries. */
    _csilk_worker_cleanup_leftover_clients(server, wp, loop_ptr);
    _csilk_worker_drain_dispatch(wp);
    if (wp->h3_udp_active && server->h3_state && server->h3_state->worker_stop) {
        server->h3_state->worker_stop(wp);
    }
    _csilk_arena_flush_free_list();
    csilk_body_pool_cleanup();
    csilk_io_loop_close(loop_ptr);
}

/* --- Worker spawning (extracted from csilk_server_run) --- */

/** @brief Spawn worker threads and wait for all to bind successfully.
 *
 * Called from csilk_server_run() after the main-thread worker pool (index 0)
 * is set up.  Spawns workers 1..N, waits for the barrier, and verifies
 * that every worker completed bind_and_listen.
 *
 * @param server     The server instance.
 * @param workers    Total number of worker threads (including main-thread worker).
 * @param port       TCP port to bind on.
 * @return 0 on success, -1 on failure (resources are cleaned up).
 */
CSILK_INTERNAL int
_csilk_spawn_workers(csilk_server_t* server, int workers, int port)
{
    int nworkers = workers - 1;
    server->worker_tids = malloc((size_t)nworkers * sizeof(csilk_thread_t));
    if (!server->worker_tids) {
        CSILK_LOG_E("Server: failed to allocate memory for worker thread IDs");
        return -1;
    }

    worker_data_t* worker_datas = calloc((size_t)nworkers, sizeof(worker_data_t));
    if (!worker_datas) {
        CSILK_LOG_E("Server: failed to allocate worker data array");
        free(server->worker_tids);
        server->worker_tids = NULL;
        return -1;
    }

    csilk_barrier_t* barrier = calloc(1, sizeof(csilk_barrier_t));
    int              br = csilk_barrier_init(barrier, (unsigned int)workers);
    if (br < 0) {
        CSILK_LOG_E("Server: failed to init worker barrier: %s", csilk_io_strerror(br));
        free(barrier);
        free(worker_datas);
        free(server->worker_tids);
        server->worker_tids = NULL;
        return -1;
    }

    int spawned = 0;
    for (int i = 0; i < nworkers; i++) {
        int idx = i + 1;
        worker_datas[i].wp = &server->worker_pools[idx];
        worker_datas[i].port = port;
        worker_datas[i].barrier = barrier;
        atomic_init(&worker_datas[i].success, 0);

        int tr =
            csilk_thread_create(&server->worker_tids[spawned], worker_thread, &worker_datas[i]);
        if (tr != 0) {
            CSILK_LOG_E(
                "Server: failed to create worker thread %d: %s", idx, csilk_io_strerror(tr));
            break;
        }
        spawned++;
    }

    server->worker_count = spawned;

    /* Compensate barrier for unspawned workers to prevent deadlock */
    for (int k = spawned; k < nworkers; k++) {
        csilk_barrier_wait(barrier);
    }

    /* Wait for all spawned workers to complete bind_and_listen */
    csilk_barrier_wait(barrier);
    server->worker_barrier = barrier;

    /* Check whether all requested workers were spawned and bound successfully */
    bool all_ok = (spawned == nworkers);
    if (all_ok) {
        for (int i = 0; i < spawned; i++) {
            if (!atomic_load_explicit(&worker_datas[i].success, memory_order_acquire)) {
                all_ok = false;
                break;
            }
        }
    }

    if (!all_ok) {
        CSILK_LOG_E("Server: worker startup failed (spawned %d of %d)", spawned, nworkers);
        /* Stop and join any spawned workers that entered their event loop */
        for (int i = 0; i < spawned; i++) {
            if (atomic_load_explicit(&worker_datas[i].success, memory_order_acquire)) {
                int idx = i + 1;
                csilk_io_async_send(&server->worker_pools[idx].stop_async);
            }
        }
        free(worker_datas);
        for (int i = 0; i < spawned; i++) {
            csilk_thread_join(&server->worker_tids[i]);
        }
        free(server->worker_tids);
        server->worker_tids = NULL;
        server->worker_count = 0;
        return -1;
    }

    free(worker_datas);
    CSILK_LOG_I("Server: all %d worker threads spawned and ready", spawned);
    return 0;
}
