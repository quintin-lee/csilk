#pragma once
/**
 * @file csilk/core/platform.h
 * @brief Cross-platform OS portability helpers (POSIX and Windows).
 *
 * Provides header-only inline wrappers for sockets, file descriptors,
 * time, sleep, dynamic library loading, aligned allocation, path
 * resolution, and thread-safe string/time helpers.  Contains zero
 * exported symbols and zero internal-visibility markers so both T1
 * Web Core and T2 optional modules may include it directly.
 *
 * @copyright MIT License
 */

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <direct.h>
#include <fcntl.h>
#include <io.h>
#include <malloc.h>
#include <sys/stat.h>

#if defined(_MSC_VER) && !defined(_SSIZE_T_DEFINED)
typedef intptr_t ssize_t;
#define _SSIZE_T_DEFINED
#endif

#ifndef CSILK_O_BINARY
#define CSILK_O_BINARY _O_BINARY
#endif
#ifndef CSILK_PATH_MAX
#define CSILK_PATH_MAX 4096
#endif
#ifndef PATH_MAX
#define PATH_MAX CSILK_PATH_MAX
#endif

#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif

#ifndef strcasecmp
#define strcasecmp _stricmp
#endif
#ifndef strncasecmp
#define strncasecmp _strnicmp
#endif

typedef SOCKET csilk_socket_t;
#define CSILK_INVALID_SOCKET INVALID_SOCKET

static BOOL CALLBACK
_csilk_winsock_once_cb(PINIT_ONCE once, PVOID param, PVOID* ctx)
{
    (void)once;
    (void)param;
    (void)ctx;
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0 ? TRUE : FALSE;
}

static inline int
csilk_winsock_init(void)
{
    static INIT_ONCE s_wsa_once = INIT_ONCE_STATIC_INIT;
    return InitOnceExecuteOnce(&s_wsa_once, _csilk_winsock_once_cb, NULL, NULL) ? 0 : -1;
}

static inline int
csilk_close_socket(csilk_socket_t s)
{
    return closesocket(s);
}

static inline char*
csilk_strtok_r(char* s, const char* delim, char** saveptr)
{
    return strtok_s(s, delim, saveptr);
}

static inline struct tm*
csilk_localtime_r(const time_t* t, struct tm* out)
{
    if (!t || !out) {
        return NULL;
    }
    return localtime_s(out, t) == 0 ? out : NULL;
}

static inline uint64_t
csilk_monotonic_ns(void)
{
    static LARGE_INTEGER s_freq = {0};
    if (s_freq.QuadPart == 0) {
        QueryPerformanceFrequency(&s_freq);
    }
    LARGE_INTEGER cnt;
    QueryPerformanceCounter(&cnt);
    if (s_freq.QuadPart <= 0) {
        return 0;
    }
    uint64_t freq = (uint64_t)s_freq.QuadPart;
    uint64_t quad = (uint64_t)cnt.QuadPart;
    uint64_t sec = quad / freq;
    uint64_t rem = quad % freq;
    return sec * 1000000000ULL + (rem * 1000000000ULL) / freq;
}

static inline void
csilk_sleep_ms(uint32_t ms)
{
    Sleep(ms);
}

static inline void*
csilk_aligned_alloc(size_t alignment, size_t size)
{
    return _aligned_malloc(size, alignment);
}

static inline void
csilk_aligned_free(void* ptr)
{
    _aligned_free(ptr);
}

static inline int
csilk_open_fd(const char* path, int flags, int mode)
{
    return _open(path, flags, mode);
}

static inline int
csilk_close_fd(int fd)
{
    return _close(fd);
}

static inline int64_t
csilk_read_fd(int fd, void* buf, size_t len)
{
    unsigned int chunk = len > (size_t)INT_MAX ? (unsigned int)INT_MAX : (unsigned int)len;
    return (int64_t)_read(fd, buf, chunk);
}

static inline int64_t
csilk_write_fd(int fd, const void* buf, size_t len)
{
    unsigned int chunk = len > (size_t)INT_MAX ? (unsigned int)INT_MAX : (unsigned int)len;
    return (int64_t)_write(fd, buf, chunk);
}

static inline int64_t
csilk_lseek64(int fd, int64_t offset, int origin)
{
    return (int64_t)_lseeki64(fd, offset, origin);
}

static inline int
csilk_unlink(const char* path)
{
    return _unlink(path);
}

static inline int
csilk_fsync_fd(int fd)
{
    if (fd < 0) {
        return -1;
    }
    return _commit(fd) == 0 ? 0 : -1;
}

static inline int
csilk_isatty(FILE* fp)
{
    return fp ? _isatty(_fileno(fp)) : 0;
}

typedef struct _stat64 csilk_stat_t;

static inline int
csilk_stat(const char* path, csilk_stat_t* st)
{
    return (path && st) ? _stat64(path, st) : -1;
}

static inline int
csilk_fstat(int fd, csilk_stat_t* st)
{
    return st ? _fstat64(fd, st) : -1;
}

static inline char*
csilk_realpath(const char* path, char* out, size_t cap)
{
    if (!path || !out || cap == 0) {
        return NULL;
    }
    if (_fullpath(out, path, cap) == NULL) {
        return NULL;
    }
    if (GetFileAttributesA(out) == INVALID_FILE_ATTRIBUTES) {
        return NULL;
    }
    for (char* p = out; *p != '\0'; p++) {
        if (*p == '\\') {
            *p = '/';
        }
    }
    return out;
}

static inline void*
csilk_dlopen(const char* path)
{
    return path ? (void*)LoadLibraryA(path) : NULL;
}

static inline void*
csilk_dlsym(void* handle, const char* symbol)
{
    if (!handle || !symbol) {
        return NULL;
    }
    FARPROC proc = GetProcAddress((HMODULE)handle, symbol);
    return (void*)(uintptr_t)proc;
}

static inline int
csilk_dlclose(void* handle)
{
    if (!handle) {
        return -1;
    }
    return FreeLibrary((HMODULE)handle) ? 0 : -1;
}

static inline const char*
csilk_dlerror(void)
{
    static _Thread_local char s_dlerr[256];
    DWORD                     err = GetLastError();
    if (err == 0) {
        return NULL;
    }
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             NULL,
                             err,
                             MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                             s_dlerr,
                             (DWORD)sizeof(s_dlerr),
                             NULL);
    if (n == 0) {
        snprintf(s_dlerr, sizeof(s_dlerr), "Win32 error %lu", (unsigned long)err);
    }
    return s_dlerr;
}

#else /* POSIX */

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sched.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef CSILK_O_BINARY
#define CSILK_O_BINARY 0
#endif
#ifndef CSILK_PATH_MAX
#define CSILK_PATH_MAX PATH_MAX
#endif

typedef int csilk_socket_t;
#define CSILK_INVALID_SOCKET (-1)

static inline int
csilk_winsock_init(void)
{
    return 0;
}

static inline int
csilk_close_socket(csilk_socket_t s)
{
    return close(s);
}

static inline char*
csilk_strtok_r(char* s, const char* delim, char** saveptr)
{
    return strtok_r(s, delim, saveptr);
}

static inline struct tm*
csilk_localtime_r(const time_t* t, struct tm* out)
{
    if (!t || !out) {
        return NULL;
    }
    return localtime_r(t, out);
}

static inline uint64_t
csilk_monotonic_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static inline void
csilk_sleep_ms(uint32_t ms)
{
    struct timespec req;
    req.tv_sec = (time_t)(ms / 1000U);
    req.tv_nsec = (long)((ms % 1000U) * 1000000UL);
    while (nanosleep(&req, &req) < 0 && errno == EINTR) {
    }
}

static inline void*
csilk_aligned_alloc(size_t alignment, size_t size)
{
    void* ptr = NULL;
    if (alignment < sizeof(void*)) {
        alignment = sizeof(void*);
    }
    if (posix_memalign(&ptr, alignment, size) != 0) {
        return NULL;
    }
    return ptr;
}

static inline void
csilk_aligned_free(void* ptr)
{
    free(ptr);
}

static inline int
csilk_open_fd(const char* path, int flags, int mode)
{
    return open(path, flags, mode);
}

static inline int
csilk_close_fd(int fd)
{
    return close(fd);
}

static inline int64_t
csilk_read_fd(int fd, void* buf, size_t len)
{
    return (int64_t)read(fd, buf, len);
}

static inline int64_t
csilk_write_fd(int fd, const void* buf, size_t len)
{
    return (int64_t)write(fd, buf, len);
}

static inline int64_t
csilk_lseek64(int fd, int64_t offset, int origin)
{
    return (int64_t)lseek(fd, (off_t)offset, origin);
}

static inline int
csilk_unlink(const char* path)
{
    return unlink(path);
}

static inline int
csilk_fsync_fd(int fd)
{
    if (fd < 0) {
        return -1;
    }
    int rc;
    do {
#ifdef __APPLE__
        rc = fsync(fd);
#else
        rc = fdatasync(fd);
#endif
    } while (rc < 0 && errno == EINTR);
    return rc == 0 ? 0 : -1;
}

static inline int
csilk_isatty(FILE* fp)
{
    return fp ? isatty(fileno(fp)) : 0;
}

typedef struct stat csilk_stat_t;

static inline int
csilk_stat(const char* path, csilk_stat_t* st)
{
    return (path && st) ? stat(path, st) : -1;
}

static inline int
csilk_fstat(int fd, csilk_stat_t* st)
{
    return st ? fstat(fd, st) : -1;
}

static inline char*
csilk_realpath(const char* path, char* out, size_t cap)
{
    if (!path || !out || cap == 0) {
        return NULL;
    }
    if (cap >= (size_t)PATH_MAX) {
        return realpath(path, out);
    }
    char tmp[PATH_MAX];
    if (!realpath(path, tmp)) {
        return NULL;
    }
    size_t len = strlen(tmp);
    if (len >= cap) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    memcpy(out, tmp, len + 1);
    return out;
}

static inline void*
csilk_dlopen(const char* path)
{
    return path ? dlopen(path, RTLD_NOW | RTLD_LOCAL) : NULL;
}

static inline void*
csilk_dlsym(void* handle, const char* symbol)
{
    if (!handle || !symbol) {
        return NULL;
    }
    return dlsym(handle, symbol);
}

static inline int
csilk_dlclose(void* handle)
{
    return handle ? dlclose(handle) : -1;
}

static inline const char*
csilk_dlerror(void)
{
    return dlerror();
}

#endif /* _WIN32 */
