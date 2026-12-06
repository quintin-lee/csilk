/**
 * @file test_compat.h
 * @brief Cross-platform compatibility helpers for csilk test executables (POSIX & Win32).
 * @copyright MIT License
 */

#ifndef CSILK_TEST_COMPAT_H
#define CSILK_TEST_COMPAT_H

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "csilk/core/platform.h"

#ifdef _WIN32
#include <direct.h>
#include <process.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#ifdef _WIN32
#define CSILK_MSG_NOSIGNAL 0
#define CSILK_SHUT_RDWR SD_BOTH
#define CSILK_TEST_PATH_LIST_SEP ";"
#define CSILK_TEST_DEV_NULL "NUL"
#define CSILK_TEST_FILE_MODE (_S_IREAD | _S_IWRITE)
#else
#ifdef MSG_NOSIGNAL
#define CSILK_MSG_NOSIGNAL MSG_NOSIGNAL
#else
#define CSILK_MSG_NOSIGNAL 0
#endif
#define CSILK_SHUT_RDWR SHUT_RDWR
#define CSILK_TEST_PATH_LIST_SEP ":"
#define CSILK_TEST_DEV_NULL "/dev/null"
#define CSILK_TEST_FILE_MODE 0644
#endif

static inline int
csilk_test_setenv(const char* name, const char* value)
{
    if (!name || !value) {
        return -1;
    }
#ifdef _WIN32
    return _putenv_s(name, value) == 0 ? 0 : -1;
#else
    return setenv(name, value, 1);
#endif
}

static inline int
csilk_test_unsetenv(const char* name)
{
    if (!name) {
        return -1;
    }
#ifdef _WIN32
    return _putenv_s(name, "") == 0 ? 0 : -1;
#else
    return unsetenv(name);
#endif
}

static inline int
csilk_test_rmdir(const char* path)
{
    if (!path) {
        return -1;
    }
#ifdef _WIN32
    return _rmdir(path);
#else
    return rmdir(path);
#endif
}

static inline const char*
csilk_test_tmpdir(void)
{
#ifdef _WIN32
    const char* dir = getenv("TEMP");
    if (!dir || !*dir) {
        dir = getenv("TMP");
    }
    return (dir && *dir) ? dir : ".";
#else
    const char* dir = getenv("TMPDIR");
    return (dir && *dir) ? dir : "/tmp";
#endif
}

static inline int
csilk_test_mkstemp(char* out, size_t cap, const char* prefix)
{
    if (!out || cap < 32 || !prefix) {
        return -1;
    }
    const char* dir = csilk_test_tmpdir();
#ifdef _WIN32
    static atomic_ulong seq = 0;
    unsigned long       pid = (unsigned long)_getpid();
    for (int attempt = 0; attempt < 128; attempt++) {
        unsigned long id = atomic_fetch_add_explicit(&seq, 1, memory_order_relaxed);
        int           n = snprintf(out, cap, "%s\\%s_%lu_%lu", dir, prefix, pid, id);
        if (n < 0 || (size_t)n >= cap) {
            return -1;
        }
        int fd = _open(out, _O_CREAT | _O_EXCL | _O_RDWR | _O_BINARY, _S_IREAD | _S_IWRITE);
        if (fd >= 0) {
            return fd;
        }
        if (errno != EEXIST) {
            return -1;
        }
    }
    return -1;
#else
    int n = snprintf(out, cap, "%s/%s_XXXXXX", dir, prefix);
    if (n < 0 || (size_t)n >= cap) {
        return -1;
    }
    return mkstemp(out);
#endif
}

static inline char*
csilk_test_mkdtemp(char* out, size_t cap, const char* prefix)
{
    if (!out || cap < 32 || !prefix) {
        return NULL;
    }
    const char* dir = csilk_test_tmpdir();
#ifdef _WIN32
    static atomic_ulong seq = 0;
    unsigned long       pid = (unsigned long)_getpid();
    for (int attempt = 0; attempt < 128; attempt++) {
        unsigned long id = atomic_fetch_add_explicit(&seq, 1, memory_order_relaxed);
        int           n = snprintf(out, cap, "%s\\%s_%lu_%lu", dir, prefix, pid, id);
        if (n < 0 || (size_t)n >= cap) {
            return NULL;
        }
        if (_mkdir(out) == 0) {
            return out;
        }
        if (errno != EEXIST) {
            return NULL;
        }
    }
    return NULL;
#else
    int n = snprintf(out, cap, "%s/%s_XXXXXX", dir, prefix);
    if (n < 0 || (size_t)n >= cap) {
        return NULL;
    }
    return mkdtemp(out);
#endif
}

static inline int
csilk_test_set_sock_timeout_ms(csilk_socket_t fd, int timeout_ms)
{
#ifdef _WIN32
    DWORD tv = (DWORD)(timeout_ms > 0 ? timeout_ms : 0);
    int   r1 = setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
    int   r2 = setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tv, sizeof(tv));
    return (r1 == 0 && r2 == 0) ? 0 : -1;
#else
    struct timeval tv = {
        .tv_sec = timeout_ms / 1000,
        .tv_usec = (timeout_ms % 1000) * 1000,
    };
    int r1 = setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    int r2 = setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return (r1 == 0 && r2 == 0) ? 0 : -1;
#endif
}

#endif /* CSILK_TEST_COMPAT_H */
