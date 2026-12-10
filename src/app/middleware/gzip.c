/**
 * @file gzip.c
 * @brief Gzip response compression middleware implementation.
 * @copyright MIT License
 */

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#include "csilk/core/platform.h"

#include "internal/internal.h"
#include "internal/ctx_internal.h"
#include "internal/gzip_internal.h"

/** @brief Minimum content length to enable gzip/deflate compression. */
enum { CSILK_GZIP_MIN_LENGTH = 1024 };

static int
_parse_qvalue(const char* val, const char* val_end)
{
    if (!val || val >= val_end) {
        return -1;
    }
    if (*val == '1') {
        val++;
        if (val == val_end) {
            return 1000;
        }
        if (*val != '.') {
            return -1;
        }
        val++;
        for (int i = 0; val < val_end; i++, val++) {
            if (*val != '0' || i >= 3) {
                return -1;
            }
        }
        return 1000;
    }
    if (*val != '0') {
        return -1;
    }
    val++;
    if (val == val_end) {
        return 0;
    }
    if (*val != '.') {
        return -1;
    }
    val++;
    int q = 0;
    int mult = 100;
    int digits = 0;
    while (val < val_end) {
        if (*val < '0' || *val > '9' || digits >= 3) {
            return -1;
        }
        q += (*val - '0') * mult;
        mult /= 10;
        digits++;
        val++;
    }
    return q;
}

/**
 * @brief Negotiate gzip or deflate encoding from Accept-Encoding per RFC 9110.
 *
 * Wildcard `*` grants gzip when gzip is not explicitly refused (`gzip;q=0`).
 */
static int
_negotiate_encoding(const char* header, csilk_compress_enc_t* out_enc)
{
    if (!header || !*header || !out_enc) {
        return 0;
    }

    int gzip_q = -1;
    int deflate_q = -1;
    int wildcard_q = -1;

    const char* p = header;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') {
            p++;
        }
        if (!*p) {
            break;
        }

        const char* token = p;
        while (*p && *p != ',' && *p != ';') {
            p++;
        }
        size_t token_len = (size_t)(p - token);
        while (token_len > 0 && (token[token_len - 1] == ' ' || token[token_len - 1] == '\t')) {
            token_len--;
        }

        int qval = 1000;
        if (*p == ';') {
            p++;
            while (*p && *p != ',') {
                while (*p == ' ' || *p == '\t') {
                    p++;
                }
                if ((*p == 'q' || *p == 'Q')) {
                    const char* q = p + 1;
                    while (*q == ' ' || *q == '\t') {
                        q++;
                    }
                    if (*q == '=') {
                        q++;
                        while (*q == ' ' || *q == '\t') {
                            q++;
                        }
                        const char* val = q;
                        while (*q && *q != ',' && *q != ';' && *q != ' ' && *q != '\t') {
                            q++;
                        }
                        int parsed = _parse_qvalue(val, q);
                        if (parsed >= 0) {
                            qval = parsed;
                        }
                        p = q;
                        continue;
                    }
                }
                while (*p && *p != ',') {
                    p++;
                }
            }
        }

        if (token_len == 4 && strncasecmp(token, "gzip", 4) == 0) {
            gzip_q = qval;
        } else if (token_len == 7 && strncasecmp(token, "deflate", 7) == 0) {
            deflate_q = qval;
        } else if (token_len == 1 && token[0] == '*') {
            wildcard_q = qval;
        }

        if (*p == ',') {
            p++;
        }
    }

    int eff_gzip = (gzip_q >= 0) ? gzip_q : (wildcard_q > 0 ? wildcard_q : 0);
    int eff_deflate = (deflate_q >= 0) ? deflate_q : 0;
    if (eff_gzip == 0 && eff_deflate == 0) {
        return 0;
    }
    *out_enc = (eff_deflate > eff_gzip) ? CSILK_COMPRESS_DEFLATE : CSILK_COMPRESS_GZIP;
    return 1;
}

static const char*
_get_resp_or_req_header(csilk_ctx_t* c, const char* name)
{
    const char* val = csilk_ctx_get_response_header(c, name);
    return val ? val : csilk_ctx_get_header(c, name);
}

static bool
_is_incompressible_type(const char* content_type)
{
    if (!content_type) {
        return false;
    }
    if (strstr(content_type, "image/svg+xml") != NULL) {
        return false;
    }
    return strstr(content_type, "image/") != NULL || strstr(content_type, "video/") != NULL ||
           strstr(content_type, "audio/") != NULL ||
           strstr(content_type, "application/pdf") != NULL ||
           strstr(content_type, "application/zip") != NULL ||
           strstr(content_type, "application/gzip") != NULL ||
           strstr(content_type, "application/x-gzip") != NULL ||
           strstr(content_type, "application/x-bzip2") != NULL ||
           strstr(content_type, "application/zstd") != NULL ||
           strstr(content_type, "font/woff") != NULL;
}

static void
_append_vary_accept_encoding(csilk_ctx_t* c)
{
    const char* vary = _get_resp_or_req_header(c, "Vary");
    if (!vary || !*vary) {
        csilk_ctx_set_header(c, "Vary", "Accept-Encoding");
        return;
    }
    const char* p = vary;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') {
            p++;
        }
        const char* tok = p;
        while (*p && *p != ',') {
            p++;
        }
        size_t len = (size_t)(p - tok);
        while (len > 0 && (tok[len - 1] == ' ' || tok[len - 1] == '\t')) {
            len--;
        }
        if ((len == 1 && tok[0] == '*') ||
            (len == 15 && strncasecmp(tok, "Accept-Encoding", 15) == 0)) {
            return;
        }
        if (*p == ',') {
            p++;
        }
    }
    char merged[256];
    if (snprintf(merged, sizeof(merged), "%s, Accept-Encoding", vary) < (int)sizeof(merged)) {
        csilk_ctx_set_header(c, "Vary", merged);
    }
}

static void
_weaken_etag_if_strong(csilk_ctx_t* c)
{
    const char* etag = csilk_ctx_get_response_header(c, "ETag");
    if (!etag || etag[0] != '"') {
        return;
    }
    char weak[128];
    if (snprintf(weak, sizeof(weak), "W/%s", etag) < (int)sizeof(weak)) {
        csilk_ctx_set_header(c, "ETag", weak);
    }
}

static int
_window_bits_for(csilk_compress_enc_t enc)
{
    return (enc == CSILK_COMPRESS_DEFLATE) ? 15 : (15 + 16);
}

static const char*
_encoding_name(csilk_compress_enc_t enc)
{
    return (enc == CSILK_COMPRESS_DEFLATE) ? "deflate" : "gzip";
}

/**
 * @brief Work callback: perform gzip compression off the event loop.
 *
 * Initializes a zlib deflate stream with gzip wrapper (windowBits = 15 + 16),
 * compresses the response body into a dynamically allocated buffer, then
 * stores the result in the gzip_async_state_t attached to the context.
 *
 * @param req  I/O work request. req->data points to the csilk_ctx_t.
 *
 * @note Runs on a thread-pool thread. Must not touch non-thread-safe
 *       resources.
 */
CSILK_INTERNAL void
_csilk_gzip_work_cb(csilk_io_work_t* req)
{
    csilk_ctx_t*        c = (csilk_ctx_t*)req->data;
    gzip_async_state_t* state = (gzip_async_state_t*)csilk_get(c, "gzip_state");
    if (!state) {
        CSILK_LOG_E("Gzip: async state missing in work callback");
        return;
    }

    size_t      src_len = 0;
    const char* src_body = csilk_ctx_get_response_body(c, &src_len);
    if (!src_body || src_len == 0 || src_len > (size_t)UINT_MAX) {
        CSILK_LOG_D("Gzip: invalid or oversized body (%zu bytes) in work callback", src_len);
        state->ret = Z_DATA_ERROR;
        return;
    }

    z_stream strm;
    memset(&strm, 0, sizeof(strm));

    CSILK_LOG_T("Gzip: starting deflation of %zu bytes in thread-pool", src_len);

    if (deflateInit2(&strm,
                     Z_DEFAULT_COMPRESSION,
                     Z_DEFLATED,
                     _window_bits_for(state->encoding),
                     8,
                     Z_DEFAULT_STRATEGY) != Z_OK) {
        CSILK_LOG_E("Gzip: deflateInit2 failed");
        state->ret = Z_ERRNO;
        return;
    }

    uLong bound = deflateBound(&strm, (uLong)src_len);
    if (bound == 0 || bound > (uLong)UINT_MAX) {
        CSILK_LOG_E("Gzip: deflateBound overflow (%lu) for %zu input bytes", bound, src_len);
        deflateEnd(&strm);
        state->ret = Z_MEM_ERROR;
        return;
    }
    state->dest_cap = (size_t)bound;
    state->dest = malloc(state->dest_cap);
    if (!state->dest) {
        CSILK_LOG_E("Gzip: failed to allocate compressed destination buffer of %zu bytes",
                    state->dest_cap);
        deflateEnd(&strm);
        state->ret = Z_MEM_ERROR;
        return;
    }

    strm.next_in = (Bytef*)src_body;
    strm.avail_in = (uInt)src_len;
    strm.next_out = state->dest;
    strm.avail_out = (uInt)state->dest_cap;

    state->ret = deflate(&strm, Z_FINISH);
    state->compressed_len = state->dest_cap - strm.avail_out;
    deflateEnd(&strm);

    if (state->ret == Z_STREAM_END) {
        CSILK_LOG_D("Gzip: deflation complete, ratio: %.2f%% (%zu -> %zu bytes)",
                    (double)state->compressed_len / (src_len ? src_len : 1) * 100.0,
                    src_len,
                    state->compressed_len);
        /* Skip compression if output did not actually shrink relative to input. */
        if (state->compressed_len >= src_len) {
            CSILK_LOG_D("Gzip: output not smaller (%zu >= %zu bytes); skipping compression",
                        state->compressed_len,
                        src_len);
            state->ret = Z_OK; /* mark as "don't compress" — caller sends original */
            free(state->dest);
            state->dest = NULL;
            state->compressed_len = 0;
        }
    } else {
        CSILK_LOG_E("Gzip: deflation failed with zlib code %d", state->ret);
    }
}

/**
 * @brief After-work callback: apply compressed body and send response.
 *
 * Runs on the event loop after compression finishes. If compression succeeded
 * (Z_STREAM_END), it replaces the original response body with the compressed
 * data, sets Content-Encoding: gzip and Vary: Accept-Encoding headers, then
 * sends the response. On failure the original uncompressed body is sent
 * instead.
 *
 * @param req     I/O work request. req->data points to the csilk_ctx_t.
 * @param status  Work status — 0 on success, negative on cancellation.
 *
 * @note The original (uncompressed) response body is freed only if it was
 *       heap-managed (body_is_managed == 1).
 */
CSILK_INTERNAL void
_csilk_gzip_after_work_cb(csilk_io_work_t* req, int status)
{
    (void)status;
    csilk_ctx_t*        c = (csilk_ctx_t*)req->data;
    gzip_async_state_t* state = (gzip_async_state_t*)csilk_get(c, "gzip_state");

    if (state && state->dest && state->ret == Z_STREAM_END) {
        CSILK_LOG_D("Gzip: applying compressed response body for request %p (len: %zu)",
                    (void*)c,
                    state->compressed_len);
        csilk_ctx_set_response_body(c, (const char*)state->dest, state->compressed_len, 1);
        state->dest = NULL; // Ownership transferred to context

        csilk_ctx_set_header(c, "Content-Encoding", _encoding_name(state->encoding));
        _append_vary_accept_encoding(c);
        _weaken_etag_if_strong(c);
    } else {
        CSILK_LOG_W("Gzip: compression failed or state missing (ret: %d), sending original "
                    "response",
                    state ? state->ret : -1);
        if (state && state->dest) {
            free(state->dest);
        }
    }

    if (state) {
        free(state);
    }

    _csilk_send_response(c);
    _csilk_ctx_async_ref_decr(c);
}

/**
 * @brief Gzip response compression middleware (offloaded to thread pool).
 *
 * Calls csilk_next() first, then inspects the response. Compression is
 * skipped if:
 *   - The response body is empty,
 *   - Content-Encoding is already set,
 *   - The Content-Type is binary / incompressible (image, video, audio,
 *     pdf, zip, gzip),
 *   - The client does not advertise gzip in Accept-Encoding,
 *   - The response body is smaller than CSILK_GZIP_MIN_LENGTH (1 KB).
 *
 * When eligible, the response body is made managed (copied if necessary) and
 * compression is offloaded to the thread pool via a work request.
 *
 * @param c  The request context.
 *
 * @note This middleware must be registered AFTER handlers that produce the
 *       response body (since it calls csilk_next() first).
 * @warning The response body is replaced in-place; subsequent middleware or
 *          cleanup code must not free the original pointer after compression.
 */
void
csilk_gzip_middleware(csilk_ctx_t* c)
{
    if (!c) {
        return;
    }

    CSILK_LOG_T("Gzip: middleware invoked for request %p", (void*)c);

    /* Call csilk_next() first so downstream handlers produce the response body.
     This middleware runs AFTER the route handler, not before. */
    csilk_next(c);

    int status = csilk_ctx_get_status(c);
    if (status > 0 && (status < 200 || status == 204 || status == 304)) {
        return;
    }

    size_t      body_len = 0;
    const char* body = csilk_ctx_get_response_body(c, &body_len);
    if (!body || body_len == 0) {
        CSILK_LOG_D("Gzip: skipping response compression - empty body");
        return;
    }

    /* Skip if already encoded */
    const char* current_encoding = _get_resp_or_req_header(c, "Content-Encoding");
    if (current_encoding) {
        CSILK_LOG_D("Gzip: skipping response compression - already encoded as '%s'",
                    current_encoding);
        return;
    }

    /* Skip non-compressible content types — binary formats (images, video,
     audio) and already-compressed archives yield negligible gains. */
    const char* content_type = _get_resp_or_req_header(c, "Content-Type");
    if (_is_incompressible_type(content_type)) {
        CSILK_LOG_D("Gzip: skipping response compression - non-compressible Content-Type '%s'",
                    content_type);
        return;
    }

    /* Advertise representation variance to caches without clobbering existing Vary tokens. */
    _append_vary_accept_encoding(c);

    /* Client capability check: negotiate gzip or deflate via RFC 9110 qvalues. */
    const char*          accept_encoding = csilk_ctx_get_header(c, "Accept-Encoding");
    csilk_compress_enc_t enc = CSILK_COMPRESS_GZIP;
    if (!_negotiate_encoding(accept_encoding, &enc)) {
        CSILK_LOG_D("Gzip: skipping response compression - client Accept-Encoding '%s' "
                    "not eligible",
                    accept_encoding ? accept_encoding : "");
        return;
    }

    if (body_len < CSILK_GZIP_MIN_LENGTH || body_len > (size_t)UINT_MAX) {
        CSILK_LOG_D("Gzip: skipping response compression - body length %zu outside "
                    "compressible range [%d, %u]",
                    body_len,
                    CSILK_GZIP_MIN_LENGTH,
                    UINT_MAX);
        return;
    }

    if (body_len < 32768) {
        /* Compress synchronously for small bodies to avoid thread-offloading overhead */
        z_stream strm;
        memset(&strm, 0, sizeof(strm));
        if (deflateInit2(&strm,
                         Z_DEFAULT_COMPRESSION,
                         Z_DEFLATED,
                         _window_bits_for(enc),
                         8,
                         Z_DEFAULT_STRATEGY) == Z_OK) {
            size_t   dest_cap = deflateBound(&strm, (uLong)body_len);
            uint8_t* dest = malloc(dest_cap);
            if (dest) {
                strm.next_in = (Bytef*)body;
                strm.avail_in = (uInt)body_len;
                strm.next_out = dest;
                strm.avail_out = (uInt)dest_cap;

                int    ret = deflate(&strm, Z_FINISH);
                size_t compressed_len = dest_cap - strm.avail_out;
                deflateEnd(&strm);

                if (ret == Z_STREAM_END) {
                    if (compressed_len >= body_len) {
                        CSILK_LOG_D("Gzip: inline output not smaller (%zu >= %zu bytes); "
                                    "skipping compression",
                                    compressed_len,
                                    body_len);
                        free(dest);
                        return;
                    }
                    CSILK_LOG_D("Gzip: inline deflation complete, ratio: %.2f%% (%zu -> %zu bytes)",
                                (double)compressed_len / (body_len ? body_len : 1) * 100.0,
                                body_len,
                                compressed_len);
                    csilk_ctx_set_response_body(c, (const char*)dest, compressed_len, 1);
                    csilk_ctx_set_header(c, "Content-Encoding", _encoding_name(enc));
                    _weaken_etag_if_strong(c);
                    return;
                } else {
                    free(dest);
                }
            } else {
                deflateEnd(&strm);
            }
        }
    }

    /* Offload compression to thread pool so the event loop is not
     blocked. State is attached to the context via csilk_set() and picked up
     by gzip_work_cb / gzip_after_work_cb. */
    gzip_async_state_t* state = calloc(1, sizeof(gzip_async_state_t));
    if (!state) {
        CSILK_LOG_E("Gzip: failed to allocate memory for gzip_async_state_t");
        return;
    }
    state->encoding = enc;

    csilk_set(c, "gzip_state", state);
    csilk_io_work_t* req = _csilk_get_work_req(c);
    req->data = c;
    csilk_ctx_set_async(c, 1);

    CSILK_LOG_D("Gzip: scheduling asynchronous deflation of %zu bytes on thread pool", body_len);

    csilk_io_loop_t* loop = _csilk_ctx_loop(c);
    _csilk_ctx_async_ref_incr(c);
    int rc = csilk_io_queue_work(loop, req, _csilk_gzip_work_cb, _csilk_gzip_after_work_cb);
    if (rc != 0) {
        CSILK_LOG_E("Gzip: failed to queue work: %d", rc);
        _csilk_ctx_async_ref_decr(c);
        if (state) {
            free(state);
        }
        csilk_ctx_set_status(c, CSILK_STATUS_INTERNAL_SERVER_ERROR);
        _csilk_send_response(c);
    }
}
