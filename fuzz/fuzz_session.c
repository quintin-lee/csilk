#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/middleware/middleware.h"
#include "csilk/middleware/session_store.h"
#include "internal/internal.h"
#include "internal/ctx_internal.h"

static void
_fuzz_split_lines(const uint8_t* data, size_t size, char* out[5], size_t caps[5])
{
    size_t pos = 0;
    for (int idx = 0; idx < 5; idx++) {
        size_t start = pos;
        while (pos < size && data[pos] != '\n') {
            pos++;
        }
        size_t seg_len = pos - start;
        size_t copy_len = seg_len < caps[idx] - 1 ? seg_len : caps[idx] - 1;
        if (copy_len > 0) {
            memcpy(out[idx], data + start, copy_len);
        }
        out[idx][copy_len] = '\0';
        if (pos < size && data[pos] == '\n') {
            pos++;
        }
    }
}

int
LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    if (size == 0 || size > 16384) {
        return 0;
    }

    char* cookie_hdr = malloc(size + 1);
    char* val_str = malloc(size + 1);
    if (!cookie_hdr || !val_str) {
        free(cookie_hdr);
        free(val_str);
        return 0;
    }

    char   ua1[256];
    char   ua2[256];
    char   key_name[128];
    char*  fields[5] = {cookie_hdr, ua1, ua2, key_name, val_str};
    size_t caps[5] = {size + 1, sizeof(ua1), sizeof(ua2), sizeof(key_name), size + 1};
    _fuzz_split_lines(data, size, fields, caps);

    if (key_name[0] == '\0') {
        snprintf(key_name, sizeof(key_name), "k");
    }

    /* Part A: Cookie parsing, Set-Cookie sanitization, and session lifecycle */
    csilk_ctx_t ctx1;
    _csilk_ctx_init(&ctx1, nullptr, nullptr);
    ctx1.arena = csilk_arena_new(4096);
    if (!ctx1.arena) {
        free(cookie_hdr);
        free(val_str);
        return 0;
    }
    csilk_ctx_set_request_header(&ctx1, "Cookie", cookie_hdr);
    csilk_ctx_set_request_header(&ctx1, "User-Agent", ua1);
    csilk_ctx_set_request_header(&ctx1, "X-Forwarded-For", "127.0.0.1");

    (void)csilk_ctx_get_cookie(&ctx1, "csilk_session");
    (void)csilk_ctx_get_cookie(&ctx1, key_name);
    csilk_ctx_set_cookie_ex(&ctx1,
                            key_name,
                            val_str,
                            (int)(int8_t)data[0],
                            "/",
                            nullptr,
                            data[0] & 1,
                            data[0] & 2,
                            "Lax");

    csilk_session_opts_t opts = {
        .bind_client = (data[0] & 1) ? 1 : 0,
        .max_entries = 0,
        .ttl_sec = (data[0] & 2) ? 60 : 0,
    };
    csilk_session_t* s1 = csilk_session_new(&ctx1, &opts);
    if (s1) {
        const char* sid = csilk_session_get_id(&ctx1);
        csilk_session_set(&ctx1, key_name, (void*)val_str);
        (void)csilk_session_get(&ctx1, key_name);

        csilk_ctx_t ctx2;
        _csilk_ctx_init(&ctx2, nullptr, nullptr);
        ctx2.arena = csilk_arena_new(4096);
        if (!ctx2.arena) {
            csilk_session_free(&ctx1, s1);
            csilk_ctx_cleanup(&ctx1);
            csilk_arena_free(ctx1.arena);
            free(cookie_hdr);
            free(val_str);
            return 0;
        }
        if (sid) {
            char resume_cookie[128];
            snprintf(resume_cookie, sizeof(resume_cookie), "csilk_session=%s", sid);
            csilk_ctx_set_request_header(&ctx2, "Cookie", resume_cookie);
        }
        csilk_ctx_set_request_header(&ctx2, "User-Agent", ua2);
        csilk_ctx_set_request_header(&ctx2, "X-Forwarded-For", "127.0.0.1");

        csilk_session_t* s2 = csilk_session_new(&ctx2, &opts);
        (void)csilk_session_get(&ctx2, key_name);

        if (s2 && s2 != s1) {
            csilk_session_free(&ctx2, s2);
        }
        csilk_session_free(&ctx1, s1);
        if (s2 && s2 == s1) {
            csilk_session_free(&ctx2, s2);
        }

        csilk_ctx_cleanup(&ctx2);
        csilk_arena_free(ctx2.arena);
    }

    csilk_ctx_cleanup(&ctx1);
    csilk_arena_free(ctx1.arena);

    /* Part B: Pluggable local session store backend */
    csilk_session_store_t* store = csilk_session_store_new_local();
    if (store) {
        int32_t ttl = (data[0] & 4) ? ((data[0] & 8) ? -1 : 0) : 60;
        if (csilk_session_store_set(store, key_name, (const char*)data, size, ttl) == 0) {
            char*  out_data = nullptr;
            size_t out_len = 0;
            if (csilk_session_store_get(store, key_name, &out_data, &out_len) == 0) {
                free(out_data);
            }
            (void)csilk_session_store_set(store, key_name, val_str, strlen(val_str), ttl);
            (void)csilk_session_store_del(store, key_name);
        }
        csilk_session_store_destroy(store);
    }

    free(cookie_hdr);
    free(val_str);
    return 0;
}
