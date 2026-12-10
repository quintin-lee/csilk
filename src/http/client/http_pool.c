/**
 * @file http_pool.c
 * @brief Outbound HTTP/1.1 connection pool, TCP/TLS dialer, and socket I/O helpers.
 * @copyright MIT License
 */

#include "http/client/http_client_internal.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

static int _hc_last_sock_err(void);
static int _hc_is_wouldblock(int err);
static int _hc_is_inprogress(int err);
static int _hc_conn_is_alive(const hc_conn_t* conn);
static int _hc_wait_fd(csilk_socket_t fd, short events, uint64_t deadline_ms);

static int
_hc_last_sock_err(void)
{
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

static int
_hc_is_wouldblock(int err)
{
#ifdef _WIN32
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
#else
    return err == EAGAIN || err == EWOULDBLOCK || err == EINTR;
#endif
}

static int
_hc_is_inprogress(int err)
{
#ifdef _WIN32
    return err == WSAEWOULDBLOCK || err == WSAEINPROGRESS;
#else
    return err == EINPROGRESS;
#endif
}

static int
_hc_conn_is_alive(const hc_conn_t* conn)
{
    if (!conn || conn->fd == CSILK_INVALID_SOCKET) {
        return 0;
    }
#ifdef _WIN32
    WSAPOLLFD pfd = {.fd = conn->fd, .events = POLLIN, .revents = 0};
    int       rc = WSAPoll(&pfd, 1, 0);
    if (rc < 0) {
        return 0;
    }
    if (rc > 0) {
        if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            return 0;
        }
        char b = 0;
        int  r = recv(conn->fd, &b, 1, MSG_PEEK);
        if (r <= 0) {
            return 0;
        }
    }
#else
    char    b = 0;
    ssize_t r = recv(conn->fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
    if (r == 0) {
        return 0;
    }
    if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        return 0;
    }
#endif
    return 1;
}

static int
_hc_wait_fd(csilk_socket_t fd, short events, uint64_t deadline_ms)
{
    for (;;) {
        uint64_t now = _csilk_hc_now_ms();
        if (now >= deadline_ms) {
            return -ETIMEDOUT;
        }
        int rem = (int)(deadline_ms - now);
        if (rem <= 0) {
            rem = 1;
        }
#ifdef _WIN32
        fd_set rfds;
        fd_set wfds;
        fd_set efds;
        FD_ZERO(&rfds);
        FD_ZERO(&wfds);
        FD_ZERO(&efds);
        if (events & POLLIN) {
            FD_SET(fd, &rfds);
        }
        if (events & POLLOUT) {
            FD_SET(fd, &wfds);
        }
        FD_SET(fd, &efds);
        struct timeval tv = {.tv_sec = (long)(rem / 1000), .tv_usec = (long)((rem % 1000) * 1000)};
        int            rc = select(
            0, (events & POLLIN) ? &rfds : NULL, (events & POLLOUT) ? &wfds : NULL, &efds, &tv);
        if (rc == 0) {
            return -ETIMEDOUT;
        }
        if (rc < 0) {
            return -EIO;
        }
        return 0;
#else
        struct pollfd pfd = {.fd = fd, .events = events, .revents = 0};
        int           rc = poll(&pfd, 1, rem);
        if (rc == 0) {
            return -ETIMEDOUT;
        }
        if (rc < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -errno;
        }
        return 0;
#endif
    }
}

CSILK_INTERNAL uint64_t
_csilk_hc_now_ms(void)
{
    return csilk_monotonic_ns() / 1000000ULL;
}

CSILK_INTERNAL void
_csilk_hc_conn_close(hc_conn_t* conn)
{
    if (!conn) {
        return;
    }
    if (conn->ssl) {
        SSL_shutdown(conn->ssl);
        SSL_free(conn->ssl);
        conn->ssl = NULL;
    }
    if (conn->ssl_ctx) {
        SSL_CTX_free(conn->ssl_ctx);
        conn->ssl_ctx = NULL;
    }
    if (conn->fd != CSILK_INVALID_SOCKET) {
        csilk_close_socket(conn->fd);
        conn->fd = CSILK_INVALID_SOCKET;
    }
}

CSILK_INTERNAL int
_csilk_hc_pool_take(
    csilk_http_client_t* client, int is_https, const char* host, int port, hc_conn_t* out)
{
    if (!client || client->max_idle == 0) {
        return 0;
    }
    uint64_t now = _csilk_hc_now_ms();
    int      found = 0;

    csilk_mutex_lock(&client->mutex);
    for (size_t i = 0; i < client->count;) {
        hc_conn_t* c = &client->slots[i];
        if (client->idle_timeout_ms > 0 && (now - c->last_used_ms) > client->idle_timeout_ms) {
            _csilk_hc_conn_close(c);
            if (i + 1 < client->count) {
                memmove(&client->slots[i],
                        &client->slots[i + 1],
                        (client->count - i - 1) * sizeof(client->slots[0]));
            }
            client->count--;
            continue;
        }
        if (c->is_https == is_https && c->port == port && strcasecmp(c->host, host) == 0) {
            *out = *c;
            if (i + 1 < client->count) {
                memmove(&client->slots[i],
                        &client->slots[i + 1],
                        (client->count - i - 1) * sizeof(client->slots[0]));
            }
            client->count--;
            if (_hc_conn_is_alive(out)) {
                found = 1;
                break;
            }
            _csilk_hc_conn_close(out);
            continue;
        }
        i++;
    }
    csilk_mutex_unlock(&client->mutex);
    return found;
}

CSILK_INTERNAL void
_csilk_hc_pool_put(csilk_http_client_t* client, hc_conn_t* conn)
{
    if (!conn || conn->fd == CSILK_INVALID_SOCKET) {
        return;
    }
    if (!client || client->max_idle == 0) {
        _csilk_hc_conn_close(conn);
        return;
    }
    conn->last_used_ms = _csilk_hc_now_ms();

    csilk_mutex_lock(&client->mutex);
    if (client->count >= client->max_idle) {
        _csilk_hc_conn_close(&client->slots[0]);
        if (client->count > 1) {
            memmove(&client->slots[0],
                    &client->slots[1],
                    (client->count - 1) * sizeof(client->slots[0]));
        }
        client->count--;
    }
    client->slots[client->count++] = *conn;
    csilk_mutex_unlock(&client->mutex);
    conn->fd = CSILK_INVALID_SOCKET;
    conn->ssl = NULL;
    conn->ssl_ctx = NULL;
}

CSILK_INTERNAL int
_csilk_hc_connect_ip(const char* ip, int port, uint64_t deadline_ms, hc_conn_t* out)
{
    (void)csilk_winsock_init();

    struct sockaddr_storage ss;
    socklen_t               ss_len = 0;
    memset(&ss, 0, sizeof(ss));

    struct sockaddr_in*  sin = (struct sockaddr_in*)&ss;
    struct sockaddr_in6* sin6 = (struct sockaddr_in6*)&ss;
    int                  family = AF_INET;
    if (inet_pton(AF_INET, ip, &sin->sin_addr) == 1) {
        sin->sin_family = AF_INET;
        sin->sin_port = htons((uint16_t)port);
        ss_len = (socklen_t)sizeof(*sin);
    } else if (inet_pton(AF_INET6, ip, &sin6->sin6_addr) == 1) {
        sin6->sin6_family = AF_INET6;
        sin6->sin6_port = htons((uint16_t)port);
        ss_len = (socklen_t)sizeof(*sin6);
        family = AF_INET6;
    } else {
        return -EINVAL;
    }

    csilk_socket_t fd = socket(family, SOCK_STREAM, 0);
    if (fd == CSILK_INVALID_SOCKET) {
#ifdef _WIN32
        return -EIO;
#else
        return -errno;
#endif
    }

#ifdef _WIN32
    u_long nb = 1;
    (void)ioctlsocket(fd, FIONBIO, &nb);
#else
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
#endif
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));

#ifdef _WIN32
    int cr = connect(fd, (struct sockaddr*)&ss, (int)ss_len);
#else
    int cr = connect(fd, (struct sockaddr*)&ss, ss_len);
#endif
    if (cr < 0) {
        int err = _hc_last_sock_err();
        if (!_hc_is_inprogress(err)) {
            csilk_close_socket(fd);
#ifdef _WIN32
            return -ECONNREFUSED;
#else
            return -err;
#endif
        }
        int wr = _hc_wait_fd(fd, POLLOUT, deadline_ms);
        if (wr < 0) {
            csilk_close_socket(fd);
            return wr;
        }
        int       so_err = 0;
        socklen_t so_len = (socklen_t)sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, (char*)&so_err, &so_len) < 0 || so_err != 0) {
            csilk_close_socket(fd);
#ifdef _WIN32
            return -ECONNREFUSED;
#else
            return -(so_err != 0 ? so_err : ECONNREFUSED);
#endif
        }
    }

    out->fd = fd;
    return 0;
}

CSILK_INTERNAL int
_csilk_hc_ssl_wrap(hc_conn_t*  conn,
                   const char* sni_host,
                   int         verify_peer,
                   const char* ca_file,
                   uint64_t    deadline_ms)
{
    conn->ssl_ctx = SSL_CTX_new(TLS_client_method());
    if (!conn->ssl_ctx) {
        return -ENOMEM;
    }
    (void)SSL_CTX_set_min_proto_version(conn->ssl_ctx, TLS1_2_VERSION);

    if (verify_peer) {
        SSL_CTX_set_verify(conn->ssl_ctx, SSL_VERIFY_PEER, NULL);
        if (ca_file && ca_file[0] != '\0') {
            if (SSL_CTX_load_verify_locations(conn->ssl_ctx, ca_file, NULL) != 1) {
                return -EACCES;
            }
        } else {
            (void)SSL_CTX_set_default_verify_paths(conn->ssl_ctx);
        }
    } else {
        SSL_CTX_set_verify(conn->ssl_ctx, SSL_VERIFY_NONE, NULL);
    }

    conn->ssl = SSL_new(conn->ssl_ctx);
    if (!conn->ssl) {
        return -ENOMEM;
    }
    if (sni_host && sni_host[0] != '\0') {
        (void)SSL_set_tlsext_host_name(conn->ssl, sni_host);
        if (verify_peer) {
            (void)SSL_set1_host(conn->ssl, sni_host);
        }
    }
    SSL_set_fd(conn->ssl, (int)conn->fd);

    for (;;) {
        int r = SSL_connect(conn->ssl);
        if (r == 1) {
            return 0;
        }
        int err = SSL_get_error(conn->ssl, r);
        if (err == SSL_ERROR_WANT_READ) {
            int wr = _hc_wait_fd(conn->fd, POLLIN, deadline_ms);
            if (wr < 0) {
                return wr;
            }
        } else if (err == SSL_ERROR_WANT_WRITE) {
            int wr = _hc_wait_fd(conn->fd, POLLOUT, deadline_ms);
            if (wr < 0) {
                return wr;
            }
        } else {
            return -EPROTO;
        }
    }
}

CSILK_INTERNAL int
_csilk_hc_send_all(hc_conn_t* conn, const uint8_t* data, size_t len, uint64_t deadline_ms)
{
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = 0;
        if (conn->ssl) {
            int r = SSL_write(conn->ssl, data + sent, (int)(len - sent));
            if (r > 0) {
                n = r;
            } else {
                int err = SSL_get_error(conn->ssl, r);
                if (err == SSL_ERROR_WANT_WRITE) {
                    int wr = _hc_wait_fd(conn->fd, POLLOUT, deadline_ms);
                    if (wr < 0) {
                        return wr;
                    }
                    continue;
                }
                if (err == SSL_ERROR_WANT_READ) {
                    int wr = _hc_wait_fd(conn->fd, POLLIN, deadline_ms);
                    if (wr < 0) {
                        return wr;
                    }
                    continue;
                }
                return -EIO;
            }
        } else {
#ifdef MSG_NOSIGNAL
            int send_flags = MSG_NOSIGNAL;
#else
            int send_flags = 0;
#endif
#ifdef _WIN32
            size_t chunk = len - sent;
            if (chunk > (size_t)INT_MAX) {
                chunk = (size_t)INT_MAX;
            }
            n = (ssize_t)send(conn->fd, (const char*)(data + sent), (int)chunk, send_flags);
#else
            n = send(conn->fd, (const char*)(data + sent), len - sent, send_flags);
#endif
            if (n < 0) {
                int err = _hc_last_sock_err();
                if (_hc_is_wouldblock(err)) {
                    int wr = _hc_wait_fd(conn->fd, POLLOUT, deadline_ms);
                    if (wr < 0) {
                        return wr;
                    }
                    continue;
                }
#ifdef _WIN32
                return -EIO;
#else
                return -err;
#endif
            }
            if (n == 0) {
                return -ECONNRESET;
            }
        }
        sent += (size_t)n;
    }
    return 0;
}

CSILK_INTERNAL int
_csilk_hc_read_some(hc_conn_t* conn, char* buf, size_t cap, uint64_t deadline_ms)
{
    for (;;) {
        if (conn->ssl) {
            int r = SSL_read(conn->ssl, buf, (int)cap);
            if (r > 0) {
                return r;
            }
            int err = SSL_get_error(conn->ssl, r);
            if (err == SSL_ERROR_ZERO_RETURN) {
                return 0;
            }
            if (err == SSL_ERROR_WANT_READ) {
                int wr = _hc_wait_fd(conn->fd, POLLIN, deadline_ms);
                if (wr < 0) {
                    return wr;
                }
                continue;
            }
            if (err == SSL_ERROR_WANT_WRITE) {
                int wr = _hc_wait_fd(conn->fd, POLLOUT, deadline_ms);
                if (wr < 0) {
                    return wr;
                }
                continue;
            }
            return -EIO;
        }
#ifdef _WIN32
        size_t chunk = cap > (size_t)INT_MAX ? (size_t)INT_MAX : cap;
        int    r = recv(conn->fd, buf, (int)chunk, 0);
        if (r >= 0) {
            return r;
        }
        int err = _hc_last_sock_err();
        if (_hc_is_wouldblock(err)) {
            int wr = _hc_wait_fd(conn->fd, POLLIN, deadline_ms);
            if (wr < 0) {
                return wr;
            }
            continue;
        }
        return -EIO;
#else
        ssize_t n = recv(conn->fd, buf, cap, 0);
        if (n >= 0) {
            return (int)n;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            int wr = _hc_wait_fd(conn->fd, POLLIN, deadline_ms);
            if (wr < 0) {
                return wr;
            }
            continue;
        }
        return -errno;
#endif
    }
}

CSILK_INTERNAL csilk_http_client_t*
_csilk_hc_create(size_t max_idle_conns, unsigned int idle_timeout_ms)
{
    csilk_http_client_t* client = calloc(1, sizeof(*client));
    if (!client) {
        return NULL;
    }
    if (csilk_mutex_init(&client->mutex) != 0) {
        free(client);
        return NULL;
    }
    client->max_idle = max_idle_conns ? max_idle_conns : CSILK_HC_DEFAULT_MAX_IDLE;
    client->idle_timeout_ms = idle_timeout_ms ? idle_timeout_ms : CSILK_HC_DEFAULT_IDLE_MS;
    client->slots = calloc(client->max_idle, sizeof(hc_conn_t));
    if (!client->slots) {
        csilk_mutex_destroy(&client->mutex);
        free(client);
        return NULL;
    }
    return client;
}

CSILK_INTERNAL void
_csilk_hc_destroy(csilk_http_client_t* client)
{
    if (!client) {
        return;
    }
    csilk_mutex_lock(&client->mutex);
    for (size_t i = 0; i < client->count; i++) {
        _csilk_hc_conn_close(&client->slots[i]);
    }
    client->count = 0;
    free(client->slots);
    client->slots = NULL;
    csilk_mutex_unlock(&client->mutex);
    csilk_mutex_destroy(&client->mutex);
    free(client);
}
