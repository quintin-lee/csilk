#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/security.h"
#include "csilk/csilk.h"

static void
test_ipv4_private_ranges(void)
{
    printf("Testing IPv4 private/loopback/metadata detection...\n");

    /* Loopback 127.0.0.0/8 */
    assert(csilk_security_is_private_ip("127.0.0.1") == true);
    assert(csilk_security_is_private_ip("127.255.0.1") == true);

    /* Private Class A 10.0.0.0/8 */
    assert(csilk_security_is_private_ip("10.0.0.1") == true);
    assert(csilk_security_is_private_ip("10.254.254.254") == true);

    /* Private Class B 172.16.0.0/12 */
    assert(csilk_security_is_private_ip("172.16.0.1") == true);
    assert(csilk_security_is_private_ip("172.31.255.254") == true);
    assert(csilk_security_is_private_ip("172.15.0.1") == false);
    assert(csilk_security_is_private_ip("172.32.0.1") == false);

    /* Private Class C 192.168.0.0/16 */
    assert(csilk_security_is_private_ip("192.168.0.1") == true);
    assert(csilk_security_is_private_ip("192.168.254.254") == true);
    assert(csilk_security_is_private_ip("192.169.1.1") == false);

    /* Link-Local / Cloud Metadata 169.254.0.0/16 */
    assert(csilk_security_is_private_ip("169.254.169.254") == true);
    assert(csilk_security_is_private_ip("169.254.1.1") == true);

    /* 0.0.0.0/8 and broadcast */
    assert(csilk_security_is_private_ip("0.0.0.0") == true);
    assert(csilk_security_is_private_ip("255.255.255.255") == true);

    /* Reserved, benchmarking and multicast ranges */
    assert(csilk_security_is_private_ip("192.0.0.8") == true);
    assert(csilk_security_is_private_ip("198.18.0.1") == true);
    assert(csilk_security_is_private_ip("198.19.255.254") == true);
    assert(csilk_security_is_private_ip("224.0.0.1") == true);
    assert(csilk_security_is_private_ip("239.255.255.250") == true);
    assert(csilk_security_is_private_ip("240.0.0.1") == true);

    /* Public IPs */
    assert(csilk_security_is_private_ip("8.8.8.8") == false);
    assert(csilk_security_is_private_ip("1.1.1.1") == false);
    assert(csilk_security_is_private_ip("93.184.216.34") == false);

    printf("  IPv4 ranges passed!\n");
}

static void
test_ipv6_private_ranges(void)
{
    printf("Testing IPv6 private/loopback/ULA detection...\n");

    /* Loopback & Unspecified */
    assert(csilk_security_is_private_ip("::1") == true);
    assert(csilk_security_is_private_ip("::") == true);

    /* Link-Local fe80::/10 */
    assert(csilk_security_is_private_ip("fe80::1") == true);
    assert(csilk_security_is_private_ip("febf::ffff") == true);

    /* Unique Local Address fc00::/7 */
    assert(csilk_security_is_private_ip("fc00::1") == true);
    assert(csilk_security_is_private_ip("fd12:3456:789a::1") == true);

    /* IPv4-mapped IPv6 */
    assert(csilk_security_is_private_ip("::ffff:127.0.0.1") == true);
    assert(csilk_security_is_private_ip("::ffff:169.254.169.254") == true);
    assert(csilk_security_is_private_ip("::ffff:10.0.0.1") == true);
    assert(csilk_security_is_private_ip("::ffff:8.8.8.8") == false);

    /* IPv4-compatible, NAT64 and multicast */
    assert(csilk_security_is_private_ip("::127.0.0.1") == true);
    assert(csilk_security_is_private_ip("64:ff9b::127.0.0.1") == true);
    assert(csilk_security_is_private_ip("ff02::1") == true);

    /* Public IPv6 */
    assert(csilk_security_is_private_ip("2001:4860:4860::8888") == false);
    assert(csilk_security_is_private_ip("2606:4700:4700::1111") == false);

    /* Edge cases */
    assert(csilk_security_is_private_ip(nullptr) == false);
    assert(csilk_security_is_private_ip("") == false);
    assert(csilk_security_is_private_ip("invalid-ip-string") == false);

    printf("  IPv6 ranges passed!\n");
}

static void
test_url_ssrf_safety(void)
{
    printf("Testing URL SSRF validation...\n");

    /* Cloud metadata exploitation */
    assert(csilk_security_url_is_ssrf_safe("http://169.254.169.254/latest/meta-data/", false) ==
           false);

    /* Internal service loopback exploitation */
    assert(csilk_security_url_is_ssrf_safe("http://127.0.0.1:8080/admin", false) == false);
    assert(csilk_security_url_is_ssrf_safe("http://localhost/admin", false) == false);
    assert(csilk_security_url_is_ssrf_safe("http://[::1]:8080/status", false) == false);

    /* Internal LAN access */
    assert(csilk_security_url_is_ssrf_safe("http://10.0.0.5:9200/_cat/indices", false) == false);
    assert(csilk_security_url_is_ssrf_safe("http://192.168.1.1/setup", false) == false);
    assert(csilk_security_url_is_ssrf_safe("http://172.20.0.2:8080/", false) == false);

    /* Safe public services */
    assert(csilk_security_url_is_ssrf_safe("https://api.openai.com/v1/chat/completions", false) ==
           true);
    assert(csilk_security_url_is_ssrf_safe("http://8.8.8.8/dns-query", false) == true);

    /* allow_private = true allows intranet calls */
    assert(csilk_security_url_is_ssrf_safe("http://127.0.0.1:8080/test", true) == true);
    assert(csilk_security_url_is_ssrf_safe("http://192.168.1.1/test", true) == true);

    /* Dangerous protocols blocked regardless */
    assert(csilk_security_url_is_ssrf_safe("file:///etc/passwd", false) == false);
    assert(csilk_security_url_is_ssrf_safe("file:///etc/passwd", true) == false);
    assert(csilk_security_url_is_ssrf_safe("gopher://127.0.0.1:6379/_flushall", false) == false);
    assert(csilk_security_url_is_ssrf_safe("ftp://127.0.0.1/data", false) == false);

    /* Malformed URLs */
    assert(csilk_security_url_is_ssrf_safe(nullptr, false) == false);
    assert(csilk_security_url_is_ssrf_safe("", false) == false);
    assert(csilk_security_url_is_ssrf_safe("http://", false) == false);

    printf("  URL SSRF validation passed!\n");
}

static void
test_url_resolve_ssrf_safety(void)
{
    printf("Testing DNS-resolving SSRF validation and pinning...\n");

    char host[256];
    char ip[64];
    int  port = 0;

    /* Public IP literal: nothing to pin, numeric address echoed back. */
    assert(csilk_security_url_resolve_ssrf_safe(
               "http://8.8.8.8/dns-query", false, host, sizeof(host), ip, sizeof(ip), &port) ==
           true);
    assert(host[0] == '\0');
    assert(strcmp(ip, "8.8.8.8") == 0);
    assert(port == 80);

    /* Default HTTPS port is 443. */
    assert(csilk_security_url_resolve_ssrf_safe(
               "https://93.184.216.34/", false, host, sizeof(host), ip, sizeof(ip), &port) == true);
    assert(port == 443);

    /* Private literals are rejected regardless of IPv4/IPv6 shape. */
    assert(csilk_security_url_resolve_ssrf_safe(
               "http://10.0.0.5:9200/", false, host, sizeof(host), ip, sizeof(ip), &port) == false);
    assert(csilk_security_url_resolve_ssrf_safe(
               "http://[::1]:8080/", false, host, sizeof(host), ip, sizeof(ip), &port) == false);
    assert(csilk_security_url_resolve_ssrf_safe(
               "http://[::ffff:127.0.0.1]/", false, host, sizeof(host), ip, sizeof(ip), &port) ==
           false);

    /* Localhost names are rejected before any DNS lookup. */
    assert(csilk_security_url_resolve_ssrf_safe(
               "http://localhost/admin", false, host, sizeof(host), ip, sizeof(ip), &port) ==
           false);

    /* With allow_private, loopback names resolve and are returned for pinning. */
    assert(csilk_security_url_resolve_ssrf_safe(
               "http://localhost:8080/test", true, host, sizeof(host), ip, sizeof(ip), &port) ==
           true);
    assert(strcmp(host, "localhost") == 0);
    assert(ip[0] != '\0');
    assert(port == 8080);

    /* Unresolvable names fail closed. */
    assert(csilk_security_url_resolve_ssrf_safe(
               "http://no-such-host.invalid/", true, host, sizeof(host), ip, sizeof(ip), &port) ==
           false);

    /* Protocol and parse rejections. */
    assert(csilk_security_url_resolve_ssrf_safe(
               "file:///etc/passwd", true, host, sizeof(host), ip, sizeof(ip), &port) == false);
    assert(csilk_security_url_resolve_ssrf_safe(
               nullptr, true, host, sizeof(host), ip, sizeof(ip), &port) == false);

    printf("  Resolving SSRF validation passed!\n");
}

int
main(void)
{
    test_ipv4_private_ranges();
    test_ipv6_private_ranges();
    test_url_ssrf_safety();
    test_url_resolve_ssrf_safety();
    printf("All SSRF tests passed successfully!\n");
    return 0;
}
