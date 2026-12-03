/**
 * @file ssrf.c
 * @brief Network address validation and SSRF protection engine.
 * @copyright MIT License
 */

#include "csilk/core/security.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>

static bool
is_private_ipv4(uint32_t ip)
{
    /* 0.0.0.0/8 (Current network) */
    if ((ip >> 24) == 0) {
        return true;
    }

    /* 10.0.0.0/8 (Private Class A) */
    if ((ip >> 24) == 10) {
        return true;
    }

    /* 127.0.0.0/8 (Loopback) */
    if ((ip >> 24) == 127) {
        return true;
    }

    /* 169.254.0.0/16 (Link-Local & Cloud Metadata e.g. 169.254.169.254) */
    if ((ip & 0xFFFF0000U) == 0xA9FE0000U) {
        return true;
    }

    /* 172.16.0.0/12 (Private Class B: 172.16.0.0 - 172.31.255.255) */
    if ((ip & 0xFFF00000U) == 0xAC100000U) {
        return true;
    }

    /* 192.168.0.0/16 (Private Class C) */
    if ((ip & 0xFFFF0000U) == 0xC0A80000U) {
        return true;
    }

    /* 100.64.0.0/10 (Carrier-Grade NAT RFC 6598) */
    if ((ip & 0xFFC00000U) == 0x64400000U) {
        return true;
    }

    /* 192.0.0.0/24 (IETF protocol assignments) */
    if ((ip & 0xFFFFFF00U) == 0xC0000000U) {
        return true;
    }

    /* 198.18.0.0/15 (Benchmarking, RFC 2544) */
    if ((ip & 0xFFFE0000U) == 0xC6120000U) {
        return true;
    }

    /* 224.0.0.0/4 (Multicast: 224.0.0.0 - 239.255.255.255) */
    if ((ip & 0xF0000000U) == 0xE0000000U) {
        return true;
    }

    /* 240.0.0.0/4 (Reserved, includes 255.255.255.255 broadcast) */
    if ((ip & 0xF0000000U) == 0xF0000000U) {
        return true;
    }

    return false;
}

static bool
is_private_ipv6(const uint8_t* b)
{
    /* Unspecified address :: */
    static const uint8_t k_unspecified[16] = {0};
    if (memcmp(b, k_unspecified, 16) == 0) {
        return true;
    }

    /* Loopback address ::1 */
    static const uint8_t k_loopback[16] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    if (memcmp(b, k_loopback, 16) == 0) {
        return true;
    }

    /* IPv4-mapped ::ffff:x.x.x.x, IPv4-compatible ::x.x.x.x (deprecated) and
     * NAT64 64:ff9b::x.x.x.x all carry an embedded IPv4 address; reject when
     * that embedded address is private. */
    static const uint8_t k_ipv4_mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xFF};
    static const uint8_t k_ipv4_compat[12] = {0};
    static const uint8_t k_nat64[12] = {0, 0x64, 0xFF, 0x9B, 0, 0, 0, 0, 0, 0, 0, 0};
    if (memcmp(b, k_ipv4_mapped, 12) == 0 || memcmp(b, k_nat64, 12) == 0 ||
        (memcmp(b, k_ipv4_compat, 12) == 0 && b[12] != 0)) {
        uint32_t ip4 = ((uint32_t)b[12] << 24) | ((uint32_t)b[13] << 16) | ((uint32_t)b[14] << 8) |
                       (uint32_t)b[15];
        return is_private_ipv4(ip4);
    }

    /* Link-Local fe80::/10 */
    if (b[0] == 0xFE && (b[1] & 0xC0) == 0x80) {
        return true;
    }

    /* Unique Local Address (ULA) fc00::/7 */
    if ((b[0] & 0xFE) == 0xFC) {
        return true;
    }

    /* Multicast ff00::/8 */
    if (b[0] == 0xFF) {
        return true;
    }

    return false;
}

typedef struct {
    char host[256]; /* Hostname or IPv6 literal (without brackets). */
    int  port;      /* Effective port (defaults applied). */
    bool literal;   /* Host was an IP literal, not a name. */
    bool https;
} ssrf_target_t;

static bool
ssrf_parse_port(const char* s, int* out)
{
    int v = 0;
    if (s == NULL || *s == '\0') {
        return false;
    }
    for (const unsigned char* p = (const unsigned char*)s; *p != '\0'; p++) {
        if (!isdigit(*p)) {
            return false;
        }
        v = v * 10 + (int)(*p - '0');
        if (v > 65535) {
            return false;
        }
    }
    if (v == 0) {
        return false;
    }
    *out = v;
    return true;
}

static bool
ssrf_parse_url(const char* url, ssrf_target_t* out)
{
    if (url == NULL || out == NULL || url[0] == '\0') {
        return false;
    }

    size_t scheme_len = 0;
    if (strncasecmp(url, "http://", 7) == 0) {
        scheme_len = 7;
    } else if (strncasecmp(url, "https://", 8) == 0) {
        scheme_len = 8;
    } else {
        return false;
    }

    const char* host_start = url + scheme_len;
    const char* end = host_start;
    while (*end != '\0' && *end != '/' && *end != '?' && *end != '#') {
        end++;
    }

    size_t auth_len = (size_t)(end - host_start);
    if (auth_len == 0 || auth_len >= 256) {
        return false;
    }

    char authority[256];
    memcpy(authority, host_start, auth_len);
    authority[auth_len] = '\0';

    for (const unsigned char* p = (const unsigned char*)authority; *p != '\0'; p++) {
        if (*p <= 0x20 || *p == 0x7f) {
            return false;
        }
    }

    /* Userinfo (user:pass@host): the last '@' separates it from the host. */
    char* at = strrchr(authority, '@');
    char* host_part = at ? at + 1 : authority;
    if (*host_part == '\0') {
        return false;
    }

    int port = 0;
    if (*host_part == '[') {
        char* closing = strchr(host_part, ']');
        if (closing == NULL) {
            return false;
        }
        size_t ip6_len = (size_t)(closing - host_part - 1);
        if (ip6_len == 0 || ip6_len >= sizeof(out->host)) {
            return false;
        }
        memcpy(out->host, host_part + 1, ip6_len);
        out->host[ip6_len] = '\0';
        if (closing[1] != '\0') {
            if (closing[1] != ':' || !ssrf_parse_port(closing + 2, &port)) {
                return false;
            }
        }
        struct in6_addr in6;
        if (inet_pton(AF_INET6, out->host, &in6) != 1) {
            return false;
        }
        out->literal = true;
    } else {
        char*  colon = strchr(host_part, ':');
        size_t host_len = colon ? (size_t)(colon - host_part) : strlen(host_part);
        if (host_len == 0 || host_len >= sizeof(out->host)) {
            return false;
        }
        memcpy(out->host, host_part, host_len);
        out->host[host_len] = '\0';
        for (const unsigned char* p = (const unsigned char*)out->host; *p != '\0'; p++) {
            if (!isalnum(*p) && *p != '-' && *p != '.' && *p != '_') {
                return false;
            }
        }
        if (colon != NULL && !ssrf_parse_port(colon + 1, &port)) {
            return false;
        }
        struct in_addr  in4;
        struct in6_addr in6;
        out->literal =
            inet_pton(AF_INET, out->host, &in4) == 1 || inet_pton(AF_INET6, out->host, &in6) == 1;
    }

    out->https = scheme_len == 8;
    out->port = port != 0 ? port : (out->https ? 443 : 80);
    return true;
}

/* True for localhost and any *.localhost name (a trailing dot is ignored). */
static bool
ssrf_is_localhost_name(const char* host)
{
    size_t len = strlen(host);
    while (len > 0 && host[len - 1] == '.') {
        len--;
    }
    static const char k_localhost[] = "localhost";
    const size_t      k_len = sizeof(k_localhost) - 1;
    if (len == k_len && strncasecmp(host, k_localhost, k_len) == 0) {
        return true;
    }
    if (len > k_len + 1 && host[len - k_len - 1] == '.' &&
        strncasecmp(host + len - k_len, k_localhost, k_len) == 0) {
        return true;
    }
    return false;
}

static bool
ssrf_copy(char* dst, size_t cap, const char* src)
{
    if (dst == NULL || cap == 0) {
        return true;
    }
    size_t len = strlen(src);
    if (len >= cap) {
        return false;
    }
    memcpy(dst, src, len + 1);
    return true;
}

bool
csilk_security_is_private_ip(const char* ip_str)
{
    if (!ip_str || ip_str[0] == '\0') {
        return false;
    }

    /* Strip brackets if [IPv6] */
    char   clean_ip[128];
    size_t len = strlen(ip_str);
    if (ip_str[0] == '[' && ip_str[len - 1] == ']' && len >= 3 && len < sizeof(clean_ip)) {
        memcpy(clean_ip, ip_str + 1, len - 2);
        clean_ip[len - 2] = '\0';
    } else if (len < sizeof(clean_ip)) {
        memcpy(clean_ip, ip_str, len + 1);
    } else {
        return false;
    }

    /* 1. Try IPv4 */
    struct in_addr in4;
    if (inet_pton(AF_INET, clean_ip, &in4) == 1) {
        uint32_t ip = ntohl(in4.s_addr);
        return is_private_ipv4(ip);
    }

    /* 2. Try IPv6 */
    struct in6_addr in6;
    if (inet_pton(AF_INET6, clean_ip, &in6) == 1) {
        return is_private_ipv6(in6.s6_addr);
    }

    return false;
}

bool
csilk_security_url_is_ssrf_safe(const char* url, bool allow_private)
{
    ssrf_target_t tgt;
    if (!ssrf_parse_url(url, &tgt)) {
        return false;
    }

    if (!allow_private && ssrf_is_localhost_name(tgt.host)) {
        return false;
    }

    if (!allow_private && csilk_security_is_private_ip(tgt.host)) {
        return false;
    }

    return true;
}

bool
csilk_security_url_resolve_ssrf_safe(const char* url,
                                     bool        allow_private,
                                     char*       host_out,
                                     size_t      host_cap,
                                     char*       ip_out,
                                     size_t      ip_cap,
                                     int*        port_out)
{
    if (host_out != NULL && host_cap > 0) {
        host_out[0] = '\0';
    }
    if (ip_out != NULL && ip_cap > 0) {
        ip_out[0] = '\0';
    }
    if (port_out != NULL) {
        *port_out = 0;
    }

    ssrf_target_t tgt;
    if (!ssrf_parse_url(url, &tgt)) {
        return false;
    }

    if (port_out != NULL) {
        *port_out = tgt.port;
    }

    if (!allow_private && ssrf_is_localhost_name(tgt.host)) {
        return false;
    }

    if (tgt.literal) {
        if (!allow_private && csilk_security_is_private_ip(tgt.host)) {
            return false;
        }
        /* No pinning needed: the URL already carries the numeric address. */
        return ssrf_copy(ip_out, ip_cap, tgt.host);
    }

    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%d", tgt.port);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
#ifdef AI_ADDRCONFIG
    hints.ai_flags = AI_ADDRCONFIG;
#endif

    struct addrinfo* res = NULL;
    if (getaddrinfo(tgt.host, port_str, &hints, &res) != 0 || res == NULL) {
        return false;
    }

    char        chosen[INET6_ADDRSTRLEN];
    bool        found = false;
    const char* fail_reason = NULL;
    for (const struct addrinfo* ai = res; ai != NULL; ai = ai->ai_next) {
        char        numeric[INET6_ADDRSTRLEN];
        const void* addr = NULL;
        if (ai->ai_family == AF_INET && ai->ai_addr != NULL) {
            addr = &((const struct sockaddr_in*)ai->ai_addr)->sin_addr;
        } else if (ai->ai_family == AF_INET6 && ai->ai_addr != NULL) {
            addr = &((const struct sockaddr_in6*)ai->ai_addr)->sin6_addr;
        } else {
            continue;
        }
        if (inet_ntop(ai->ai_family, addr, numeric, sizeof(numeric)) == NULL) {
            continue;
        }
        if (!found) {
            memcpy(chosen, numeric, sizeof(chosen));
            chosen[sizeof(chosen) - 1] = '\0';
            found = true;
        }
        if (!allow_private && csilk_security_is_private_ip(numeric)) {
            fail_reason = numeric;
            break;
        }
    }
    freeaddrinfo(res);

    if (!found || fail_reason != NULL) {
        return false;
    }

    if (!ssrf_copy(ip_out, ip_cap, chosen)) {
        return false;
    }
    return ssrf_copy(host_out, host_cap, tgt.host);
}
