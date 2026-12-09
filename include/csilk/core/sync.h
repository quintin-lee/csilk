#pragma once
/**
 * @file csilk/core/sync.h
 * @brief Portable synchronization primitives backed by libuv.
 *
 * Provides a thin, inline abstraction over libuv's cross-platform threading
 * and synchronization primitives (`uv_mutex_t`, `uv_thread_t`, `uv_cond_t`,
 * `uv_barrier_t`, etc.) so callers never depend on raw `<pthread.h>`.
 *
 * @copyright MIT License
 */

#include <csilk/core/sys_io.h>
#include <signal.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <windows.h>
#endif
/** @brief Mutex type (uv_mutex_t under the libuv backend). */
typedef uv_mutex_t csilk_mutex_t;
/** @brief Thread handle type (uv_thread_t under the libuv backend). */
typedef uv_thread_t csilk_thread_t;
/** @brief One-time initializer control type (uv_once_t). */
typedef uv_once_t csilk_once_t;
/** @brief Initializer for a csilk_once_t. */
#define CSILK_ONCE_INIT UV_ONCE_INIT

/**
 * @brief Portable initialization of a csilk_once_t.
 * @param[in,out] o Once control to initialize.
 */
static inline void
csilk_once_init(csilk_once_t* o)
{
    static const csilk_once_t init = UV_ONCE_INIT;
    *o = init;
}

/**
 * @brief Initialize a mutex.
 * @param[in,out] m Mutex to initialize.
 * @return 0 on success, or a libuv error code on failure.
 */
static inline int
csilk_mutex_init(csilk_mutex_t* m)
{
    return uv_mutex_init(m);
}
/**
 * @brief Lock a mutex, blocking until acquired.
 * @param[in,out] m Mutex to lock.
 */
static inline void
csilk_mutex_lock(csilk_mutex_t* m)
{
    uv_mutex_lock(m);
}
/**
 * @brief Unlock a previously locked mutex.
 * @param[in,out] m Mutex to unlock.
 */
static inline void
csilk_mutex_unlock(csilk_mutex_t* m)
{
    uv_mutex_unlock(m);
}
/**
 * @brief Destroy a mutex.
 * @param[in,out] m Mutex to destroy.
 */
static inline void
csilk_mutex_destroy(csilk_mutex_t* m)
{
    uv_mutex_destroy(m);
}
/**
 * @brief Run @p cb exactly once, guarded by @p control.
 * @param[in,out] control One-time control object.
 * @param[in] cb Callback invoked exactly once across all callers.
 */
static inline void
csilk_once(csilk_once_t* control, void (*cb)(void))
{
    uv_once(control, cb);
}

#ifdef _WIN32
/** @brief Thread-local storage key type (Win32 Fiber-Local Storage index). */
typedef DWORD csilk_key_t;

static inline int
csilk_key_create(csilk_key_t* key, void (*destructor)(void*))
{
    if (!key) {
        return -1;
    }
    DWORD idx = FlsAlloc((PFLS_CALLBACK_FUNCTION)(uintptr_t)destructor);
    if (idx == FLS_OUT_OF_INDEXES) {
        return -1;
    }
    *key = idx;
    return 0;
}

static inline void
csilk_key_delete(csilk_key_t key)
{
    FlsFree(key);
}

static inline void*
csilk_key_get(csilk_key_t key)
{
    return FlsGetValue(key);
}

static inline int
csilk_key_set(csilk_key_t key, const void* value)
{
    return FlsSetValue(key, (PVOID)value) ? 0 : -1;
}
#else
/** @brief Thread-local storage key type. */
typedef pthread_key_t csilk_key_t;

static inline int
csilk_key_create(csilk_key_t* key, void (*destructor)(void*))
{
    return pthread_key_create(key, destructor);
}

static inline void
csilk_key_delete(csilk_key_t key)
{
    pthread_key_delete(key);
}

static inline void*
csilk_key_get(csilk_key_t key)
{
    return pthread_getspecific(key);
}

static inline int
csilk_key_set(csilk_key_t key, const void* value)
{
    return pthread_setspecific(key, value);
}
#endif

/** @brief Condition variable type (uv_cond_t under the libuv backend). */
typedef uv_cond_t csilk_cond_t;
/**
 * @brief Initialize a condition variable.
 * @param[in,out] cond Condition variable to initialize.
 * @return 0 on success, or a libuv error code on failure.
 */
static inline int
csilk_cond_init(csilk_cond_t* cond)
{
    return uv_cond_init(cond);
}
/**
 * @brief Signal one waiter on a condition variable.
 * @param[in,out] cond Condition variable to signal.
 */
static inline void
csilk_cond_signal(csilk_cond_t* cond)
{
    uv_cond_signal(cond);
}
/**
 * @brief Wake all waiters on a condition variable.
 * libuv has no broadcast primitive, so this loops signalling up to 64 times.
 * @param[in,out] cond Condition variable to broadcast.
 */
static inline void
csilk_cond_broadcast(csilk_cond_t* cond)
{
    /* libuv has no broadcast; signal all waiters in a loop */
    for (int i = 0; i < 64; i++) {
        uv_cond_signal(cond);
    }
}
/**
 * @brief Wait on a condition variable, atomically releasing the mutex.
 * @param[in,out] cond Condition variable to wait on.
 * @param[in,out] mutex Mutex currently held by the caller.
 */
static inline void
csilk_cond_wait(csilk_cond_t* cond, csilk_mutex_t* mutex)
{
    uv_cond_wait(cond, mutex);
}
/**
 * @brief Wait on a condition variable with a timeout in nanoseconds.
 * @param[in,out] cond Condition variable to wait on.
 * @param[in,out] mutex Mutex currently held by the caller.
 * @param timeout_ns Timeout duration in nanoseconds.
 * @return 0 on success, or a libuv error code (UV_ETIMEDOUT) on timeout.
 */
static inline int
csilk_cond_timedwait(csilk_cond_t* cond, csilk_mutex_t* mutex, uint64_t timeout_ns)
{
    return uv_cond_timedwait(cond, mutex, timeout_ns);
}
/**
 * @brief Destroy a condition variable.
 * @param[in,out] cond Condition variable to destroy.
 */
static inline void
csilk_cond_destroy(csilk_cond_t* cond)
{
    uv_cond_destroy(cond);
}

typedef uv_thread_cb csilk_thread_cb;

static inline int
csilk_thread_create(csilk_thread_t* tid, csilk_thread_cb cb, void* arg)
{
    return uv_thread_create(tid, cb, arg);
}

static inline int
csilk_thread_join(csilk_thread_t* tid)
{
    return uv_thread_join(tid);
}

static inline csilk_thread_t
csilk_thread_self(void)
{
    return uv_thread_self();
}

static inline void
csilk_thread_yield(void)
{
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}

#ifndef _WIN32
static inline int
csilk_thread_sigmask(int how, const sigset_t* set, sigset_t* oldset)
{
    return pthread_sigmask(how, set, oldset);
}
#else
static inline int
csilk_thread_sigmask(int how, const void* set, void* oldset)
{
    (void)how;
    (void)set;
    (void)oldset;
    return 0;
}
#endif

static inline int
csilk_thread_setaffinity(csilk_thread_t* tid, char* cpuset, char* oldmask, int maxcpu)
{
#if defined(UV_VERSION_HEX) && (UV_VERSION_HEX >= 0x012d00)
    return uv_thread_setaffinity(tid, cpuset, oldmask, maxcpu);
#else
    (void)tid;
    (void)cpuset;
    (void)oldmask;
    (void)maxcpu;
    return 0;
#endif
}

static inline int
csilk_thread_cpumask_size(void)
{
#if defined(UV_VERSION_HEX) && (UV_VERSION_HEX >= 0x012d00)
    return uv_cpumask_size();
#else
    return 0;
#endif
}

/**
 * @brief Thread barrier type (uv_barrier_t under the libuv backend).
 *
 * @warning Barrier instances shared across threads MUST be heap-allocated (via calloc/malloc)
 *          and freed after csilk_barrier_wait(). Never declare csilk_barrier_t on the stack
 *          when shared across threads to avoid use-after-free conditions.
 */
typedef uv_barrier_t csilk_barrier_t;

/**
 * @brief Initialize a thread barrier.
 *
 * @param[in,out] barrier Barrier to initialize (must be heap-allocated).
 * @param[in]     count   Number of threads that must call csilk_barrier_wait() before synchronization completes.
 * @return 0 on success, or a libuv error code on failure.
 */
static inline int
csilk_barrier_init(csilk_barrier_t* barrier, unsigned int count)
{
    return uv_barrier_init(barrier, count);
}

/**
 * @brief Synchronize participating threads at the barrier.
 *
 * Blocks calling threads until @p count threads have called csilk_barrier_wait().
 *
 * @param[in,out] barrier Barrier handle.
 * @return 0 or non-zero for the serial thread, or a negative libuv error code.
 */
static inline int
csilk_barrier_wait(csilk_barrier_t* barrier)
{
    return uv_barrier_wait(barrier);
}

/**
 * @brief Destroy a thread barrier.
 *
 * @param[in,out] barrier Barrier handle to destroy.
 */
static inline void
csilk_barrier_destroy(csilk_barrier_t* barrier)
{
    uv_barrier_destroy(barrier);
}
