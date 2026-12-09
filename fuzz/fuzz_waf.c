#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/middleware/middleware.h"
#include "internal/internal.h"
#include "internal/ctx_internal.h"

static void
_fuzz_copy_slice(char* dst, size_t cap, const uint8_t* src, size_t len)
{
    if (cap == 0) {
        return;
    }
    size_t n = len < cap - 1 ? len : cap - 1;
    if (n > 0) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

int
LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size == 0 || size > 16384) {
        return 0;
    }

    char* input = malloc(size + 1);
    if (!input) {
        return 0;
    }
    memcpy(input, data, size);
    input[size] = '\0';

    /* Part A: WAF middleware across path, query, form fields, and large (>256B) bodies */
    {
        csilk_ctx_t ctx;
        _csilk_ctx_init(&ctx, nullptr, nullptr);
        ctx.arena = csilk_arena_new(4096);
        if (!ctx.arena) {
            free(input);
            return 0;
        }

        uint8_t mode = data[0] & 3;
        if (mode == 0) {
            if (ctx.arena) {
                ctx.request.path = csilk_arena_strdup(ctx.arena, input);
            }
            ctx.request.body = input;
            ctx.request.body_len = size;
            ctx.request.body_ownership = CSILK_OWN_BORROWED;
        } else if (mode == 1) {
            csilk_parse_query(&ctx, input);
        } else if (mode == 2) {
            ctx.request.body = input;
            ctx.request.body_len = size;
            ctx.request.body_ownership = CSILK_OWN_BORROWED;
            csilk_parse_form_urlencoded(&ctx);
        } else {
            size_t seg1 = size / 3;
            size_t seg2 = (size * 2) / 3;
            char*  s1 = malloc(seg1 + 1);
            char*  s2 = malloc((seg2 - seg1) + 1);
            if (s1 && s2) {
                memcpy(s1, input, seg1);
                s1[seg1] = '\0';
                memcpy(s2, input + seg1, seg2 - seg1);
                s2[seg2 - seg1] = '\0';
                if (ctx.arena) {
                    ctx.request.path = csilk_arena_strdup(ctx.arena, s1);
                }
                csilk_parse_query(&ctx, s2);
                ctx.request.body = input + seg2;
                ctx.request.body_len = size - seg2;
                ctx.request.body_ownership = CSILK_OWN_BORROWED;
            }
            free(s1);
            free(s2);
        }

        csilk_waf_middleware(&ctx);

        csilk_ctx_cleanup(&ctx);
        csilk_arena_free(ctx.arena);
    }

    /* Part B: Stateful IP/CIDR + payload WAF filter */
    {
        csilk_waf_filter_t* filter = csilk_waf_filter_new();
        if (filter) {
            const uint8_t* nl = memchr(data, '\n', size < 80 ? size : 80);
            size_t         cidr_len = nl ? (size_t)(nl - data) : (size < 79 ? size : 79);
            char           cidr[80];
            _fuzz_copy_slice(cidr, sizeof(cidr), data, cidr_len);

            (void)csilk_waf_filter_add_ip_rule(filter, cidr, data[0] & 1);
            (void)csilk_waf_filter_block_ip(filter, cidr);
            (void)csilk_waf_filter_block_ip(filter, "10.0.0.0/8");

            char pat[65];
            _fuzz_copy_slice(pat, sizeof(pat), data, size < 64 ? size : 64);
            if (pat[0] != '\0') {
                (void)csilk_waf_filter_block_pattern(filter, pat);
            }

            uint32_t src_ip = 0x0A000001U;
            if (size >= 4) {
                src_ip = ((uint32_t)data[0] << 24) | ((uint32_t)data[1] << 16) |
                         ((uint32_t)data[2] << 8) | (uint32_t)data[3];
            }
            (void)csilk_waf_filter_inspect(filter, src_ip, data, size);
            csilk_waf_filter_free(filter);
        }
    }

    free(input);
    return 0;
}
