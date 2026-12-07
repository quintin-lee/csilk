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

/** @brief Gzip compression chunk size in bytes. */
enum { CSILK_GZIP_CHUNK = 16384 };
/** @brief Minimum content length to enable gzip compression. */
enum { CSILK_GZIP_MIN_LENGTH = 1024 };

/**
 * @brief Decide whether the client's Accept-Encoding permits gzip.
 *
 * Parses the header as an RFC 9110 list of codings with optional qvalues,
 * honouring an explicit refusal (`gzip;q=0`) and the `*` wildcard.  A bare
 * substring match is wrong here: it would treat `gzip;q=0` (or `x-gzip`)
 * as consent.
 */
static int
_accept_encoding_allows_gzip(const char* header)
{
    if (!header || !*header) {
        return 0;
    }

    int gzip_ok = 0;
    int gzip_refused = 0;
    int wildcard_ok = 0;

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

        int q_zero = 0;
        if (*p == ';') {
            p++;
            while (*p && *p != ',') {
                while (*p == ' ' || *p == '\t') {
                    p++;
                }
                if (*p == 'q' || *p == 'Q') {
                    const char* q = p + 1;
                    while (*q == ' ' || *q == '\t') {
                        q++;
                    }
                    if (*q == '=') {
                        q++;
                        while (*q == ' ' || *q == '\t') {
                            q++;
                        }
                        const char* value = q;
                        int         nonzero = 0;
                        while (*q && *q != ',' && *q != ';' && *q != ' ' && *q != '\t') {
                            if (*q >= '1' && *q <= '9') {
                                nonzero = 1;
                            }
                            q++;
                        }
                        if (q != value && !nonzero) {
                            q_zero = 1; /* q=0, q=0.000, ... */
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
            if (q_zero) {
                gzip_refused = 1;
            } else {
                gzip_ok = 1;
            }
        } else if (token_len == 1 && token[0] == '*') {
            if (!q_zero) {
                wildcard_ok = 1;
            }
        }

        if (*p == ',') {
            p++;
        }
    }

    return gzip_ok || (wildcard_ok && !gzip_refused);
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

    if (deflateInit2(&strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) !=
        Z_OK) {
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

        csilk_ctx_set_header(c, "Content-Encoding", "gzip");
        csilk_ctx_set_header(c, "Vary", "Accept-Encoding");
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

    size_t      body_len = 0;
    const char* body = csilk_ctx_get_response_body(c, &body_len);
    if (!body || body_len == 0) {
        CSILK_LOG_D("Gzip: skipping response compression - empty body");
        return;
    }

    /* Skip if already encoded */
    const char* current_encoding = csilk_ctx_get_header(c, "Content-Encoding");
    if (current_encoding) {
        CSILK_LOG_D("Gzip: skipping response compression - already encoded as '%s'",
                    current_encoding);
        return;
    }

    /* Skip non-compressible content types — binary formats (images, video,
     audio) and already-compressed archives yield negligible gains. */
    const char* content_type = csilk_ctx_get_header(c, "Content-Type");
    if (content_type) {
        if (strstr(content_type, "image/") || strstr(content_type, "video/") ||
            strstr(content_type, "audio/") || strstr(content_type, "application/pdf") ||
            strstr(content_type, "application/zip") || strstr(content_type, "application/x-gzip")) {
            CSILK_LOG_D("Gzip: skipping response compression - non-compressible "
                        "Content-Type '%s'",
                        content_type);
            return;
        }
    }

    /* This representation is negotiable even when we end up skipping
     * compression (client did not offer gzip, body below the size floor).
     * Advertise that to shared caches so they never serve a compressed body
     * to a client that cannot decode it, or vice versa. */
    const char* vary = csilk_ctx_get_header(c, "Vary");
    if (!vary || strstr(vary, "Accept-Encoding") == NULL) {
        csilk_ctx_set_header(c, "Vary", "Accept-Encoding");
    }

    /* Client capability check: only compress if the client advertises support
     for gzip content-encoding. */
    const char* accept_encoding = csilk_ctx_get_header(c, "Accept-Encoding");
    if (!_accept_encoding_allows_gzip(accept_encoding)) {
        CSILK_LOG_D("Gzip: skipping response compression - client Accept-Encoding '%s' "
                    "does not allow gzip",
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
        if (deflateInit2(
                &strm, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK) {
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
                    csilk_ctx_set_header(c, "Content-Encoding", "gzip");
                    csilk_ctx_set_header(c, "Vary", "Accept-Encoding");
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
