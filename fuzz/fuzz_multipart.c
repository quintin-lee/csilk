#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/core/middleware.h"
#include "internal/internal.h"
#include "internal/ctx_internal.h"

static volatile uint8_t g_fuzz_sink = 0;

static void
_fuzz_multipart_cb(csilk_multipart_part_t* part)
{
    if (!part) {
        return;
    }
    g_fuzz_sink ^= (uint8_t)strlen(part->name);
    g_fuzz_sink ^= (uint8_t)strlen(part->filename);
    g_fuzz_sink ^= (uint8_t)strlen(part->content_type);
    if (part->data && part->data_len > 0) {
        g_fuzz_sink ^= part->data[0];
        g_fuzz_sink ^= part->data[part->data_len - 1];
    }
}

static void
_fuzz_run_mode(const char* content_type, const uint8_t* body, size_t body_len)
{
    if (body_len == 0) {
        return;
    }
    char* body_copy = malloc(body_len);
    if (!body_copy) {
        return;
    }
    memcpy(body_copy, body, body_len);

    csilk_ctx_t ctx;
    _csilk_ctx_init(&ctx, nullptr, nullptr);
    ctx.arena = csilk_arena_new(4096);
    if (!ctx.arena) {
        free(body_copy);
        return;
    }
    csilk_ctx_set_request_header(&ctx, "Content-Type", content_type);
    ctx.request.body = body_copy;
    ctx.request.body_len = body_len;
    ctx.request.body_ownership = CSILK_OWN_BORROWED;

    csilk_multipart_parse(&ctx, _fuzz_multipart_cb);

    csilk_ctx_cleanup(&ctx);
    csilk_arena_free(ctx.arena);
    free(body_copy);
}

int
LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size == 0 || size > 65536) {
        return 0;
    }

    /* Mode 1: fixed boundary with raw binary body */
    _fuzz_run_mode("multipart/form-data; boundary=----FuzzBoundary", data, size);

    /* Mode 2: fuzzed Content-Type / boundary slice before first '\n' + remainder body */
    const uint8_t* nl = memchr(data, '\n', size < 512 ? size : 512);
    if (nl && nl > data && (size_t)(nl - data + 1) < size) {
        size_t hdr_len = (size_t)(nl - data);
        if (hdr_len > 511) {
            hdr_len = 511;
        }
        char hdr_slice[512];
        memcpy(hdr_slice, data, hdr_len);
        hdr_slice[hdr_len] = '\0';

        const uint8_t* rem = nl + 1;
        size_t         rem_len = size - (size_t)(rem - data);

        if (data[0] & 1) {
            _fuzz_run_mode(hdr_slice, rem, rem_len);
        } else {
            char ct_buf[600];
            snprintf(ct_buf, sizeof(ct_buf), "multipart/form-data; boundary=%s", hdr_slice);
            _fuzz_run_mode(ct_buf, rem, rem_len);
        }
    }

    return 0;
}
