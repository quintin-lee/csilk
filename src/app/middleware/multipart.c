/**
 * @file multipart.c
 * @brief Multipart/form-data request body parsing implementation.
 * @copyright MIT License
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/platform.h"
#include "internal/internal.h"

/** @brief Maximum multipart form part headers. */
enum { CSILK_MAX_PART_HEADERS = 32 };
/** @brief Maximum multipart form part name length. */
enum { CSILK_MAX_PART_NAME = 128 };
/** @brief Maximum multipart form part filename length. */
enum { CSILK_MAX_PART_FILENAME = 256 };
/** @brief Maximum multipart form part body size (10 MB). */
enum { CSILK_MAX_PART_SIZE = 10 * 1024 * 1024 };
/** @brief Maximum RFC 2046 §5.1.1 boundary length. */
enum { CSILK_MAX_BOUNDARY_LEN = 70 };

/** @brief Binary-safe substring search within bounded memory. */
static const void*
_csilk_memmem(const void* haystack, size_t haystack_len, const void* needle, size_t needle_len)
{
    if (!haystack || !needle || needle_len == 0 || haystack_len < needle_len) {
        return NULL;
    }
    const uint8_t* h = (const uint8_t*)haystack;
    const uint8_t* n = (const uint8_t*)needle;
    const uint8_t* end = h + (haystack_len - needle_len);
    for (const uint8_t* p = h; p <= end; p++) {
        if (*p == *n && memcmp(p, n, needle_len) == 0) {
            return (const void*)p;
        }
    }
    return NULL;
}

static int
_hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static const char*
_skip_lws(const char* p, const char* end)
{
    while (p < end && (*p == ' ' || *p == '\t')) {
        p++;
    }
    return p;
}

static const char*
_trim_lws_end(const char* start, const char* end)
{
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
        end--;
    }
    return end;
}

/** @brief Extract boundary from Content-Type per RFC 2046/7578. */
static int
_extract_boundary(const char* content_type, char* out, size_t out_cap)
{
    if (!content_type || !out || out_cap == 0) {
        return -1;
    }
    const char* end = content_type + strlen(content_type);
    const char* p = _skip_lws(content_type, end);
    const char* semi = memchr(p, ';', (size_t)(end - p));
    const char* mt_end = _trim_lws_end(p, semi ? semi : end);
    size_t      mt_len = (size_t)(mt_end - p);
    if (mt_len != 19 || strncasecmp(p, "multipart/form-data", 19) != 0) {
        return -1;
    }
    if (!semi) {
        return -1;
    }

    p = semi + 1;
    while (p < end) {
        p = _skip_lws(p, end);
        const char* eq = memchr(p, '=', (size_t)(end - p));
        if (!eq) {
            break;
        }
        const char* k_end = _trim_lws_end(p, eq);
        size_t      k_len = (size_t)(k_end - p);
        bool        is_boundary = (k_len == 8 && strncasecmp(p, "boundary", 8) == 0);

        const char* v = _skip_lws(eq + 1, end);
        size_t      n = 0;
        if (v < end && *v == '"') {
            v++;
            while (v < end && *v != '"') {
                char ch = *v++;
                if (ch == '\\' && v < end) {
                    ch = *v++;
                }
                if (is_boundary) {
                    if (n >= CSILK_MAX_BOUNDARY_LEN || n + 1 >= out_cap) {
                        return -1;
                    }
                    out[n++] = ch;
                }
            }
            if (v >= end || *v != '"') {
                return -1; /* Unterminated quoted boundary */
            }
            v++;
            v = _skip_lws(v, end);
            if (v < end && *v == ';') {
                v++;
            }
        } else {
            const char* next_semi = memchr(v, ';', (size_t)(end - v));
            const char* v_end = _trim_lws_end(v, next_semi ? next_semi : end);
            if (is_boundary) {
                size_t v_len = (size_t)(v_end - v);
                if (v_len == 0 || v_len > CSILK_MAX_BOUNDARY_LEN || v_len >= out_cap) {
                    return -1;
                }
                memcpy(out, v, v_len);
                n = v_len;
            }
            v = next_semi ? next_semi + 1 : end;
        }

        if (is_boundary) {
            if (n == 0 || n > CSILK_MAX_BOUNDARY_LEN) {
                return -1;
            }
            out[n] = '\0';
            return 0;
        }
        p = v;
    }
    return -1;
}

/** @brief Decode RFC 5987 ext-value (e.g. UTF-8''foo%20bar.txt), rejecting NUL. */
static int
_decode_rfc5987_value(const char* val, const char* val_end, char* out, size_t out_cap)
{
    if (!val || val_end <= val || out_cap == 0) {
        return -1;
    }
    const char* q1 = memchr(val, '\'', (size_t)(val_end - val));
    if (!q1) {
        return -1;
    }
    const char* q2 = memchr(q1 + 1, '\'', (size_t)(val_end - (q1 + 1)));
    if (!q2) {
        return -1;
    }
    /* Require UTF-8 (or empty) charset. */
    size_t cs_len = (size_t)(q1 - val);
    if (!(cs_len == 5 && strncasecmp(val, "utf-8", 5) == 0) &&
        !(cs_len == 4 && strncasecmp(val, "utf8", 4) == 0)) {
        return -1;
    }

    const char* p = q2 + 1;
    size_t      n = 0;
    while (p < val_end && n + 1 < out_cap) {
        if (*p == '%' && (size_t)(val_end - p) >= 3) {
            int hi = _hex_val(p[1]);
            int lo = _hex_val(p[2]);
            if (hi >= 0 && lo >= 0) {
                char decoded = (char)((hi << 4) | lo);
                if (decoded == '\0') {
                    return -1;
                }
                out[n++] = decoded;
                p += 3;
                continue;
            }
        }
        if (*p == '\0') {
            return -1;
        }
        out[n++] = *p++;
    }
    out[n] = '\0';
    return 0;
}

/** @brief Parse Content-Disposition parameters (name, filename, filename*). */
static void
_parse_content_disposition(const char* cur, const char* hdr_end, csilk_multipart_part_t* part)
{
    bool        has_ext_filename = false;
    const char* p = cur;

    while (p < hdr_end) {
        p = _skip_lws(p, hdr_end);
        if (p < hdr_end && *p == ';') {
            p++;
            continue;
        }
        /* Find either ';' (token without '=') or '=' */
        const char* semi = memchr(p, ';', (size_t)(hdr_end - p));
        const char* eq = memchr(p, '=', (size_t)(hdr_end - p));
        if (!eq || (semi && semi < eq)) {
            p = semi ? semi + 1 : hdr_end;
            continue;
        }

        const char* key = p;
        const char* k_end = _trim_lws_end(key, eq);
        size_t      k_len = (size_t)(k_end - key);
        const char* v = _skip_lws(eq + 1, hdr_end);

        char        tmp[CSILK_MAX_PART_FILENAME];
        size_t      tlen = 0;
        const char* raw_start = v;
        const char* raw_end = v;
        if (v < hdr_end && *v == '"') {
            v++;
            raw_start = v;
            while (v < hdr_end && *v != '"') {
                char ch = *v++;
                if (ch == '\\' && v < hdr_end) {
                    ch = *v++;
                }
                if (ch != '\0' && tlen + 1 < sizeof(tmp)) {
                    tmp[tlen++] = ch;
                }
            }
            raw_end = v;
            if (v < hdr_end && *v == '"') {
                v++;
            }
            const char* next_semi = memchr(v, ';', (size_t)(hdr_end - v));
            p = next_semi ? next_semi + 1 : hdr_end;
        } else {
            const char* next_semi = memchr(v, ';', (size_t)(hdr_end - v));
            raw_end = _trim_lws_end(v, next_semi ? next_semi : hdr_end);
            size_t raw_len = (size_t)(raw_end - raw_start);
            tlen = raw_len < sizeof(tmp) - 1 ? raw_len : sizeof(tmp) - 1;
            memcpy(tmp, raw_start, tlen);
            p = next_semi ? next_semi + 1 : hdr_end;
        }
        tmp[tlen] = '\0';

        if (k_len == 4 && strncasecmp(key, "name", 4) == 0) {
            snprintf(part->name, sizeof(part->name), "%.*s", (int)(CSILK_MAX_PART_NAME - 1), tmp);
        } else if (k_len == 8 && strncasecmp(key, "filename", 8) == 0) {
            if (!has_ext_filename) {
                snprintf(part->filename, sizeof(part->filename), "%s", tmp);
            }
        } else if (k_len == 9 && strncasecmp(key, "filename*", 9) == 0) {
            char ext_buf[CSILK_MAX_PART_FILENAME];
            if (raw_end > raw_start &&
                _decode_rfc5987_value(raw_start, raw_end, ext_buf, sizeof(ext_buf)) == 0) {
                snprintf(part->filename, sizeof(part->filename), "%s", ext_buf);
                has_ext_filename = true;
            }
        }
    }
}

/** @brief Find the first boundary delimiter (at start of body or after a line break). */
static const char*
_find_first_boundary(const char* data, const char* end, const char* delim, size_t delim_len)
{
    const char* search = data;
    while (search < end) {
        const char* hit =
            (const char*)_csilk_memmem(search, (size_t)(end - search), delim, delim_len);
        if (!hit) {
            return NULL;
        }
        bool        at_line_start = (hit == data) || (hit[-1] == '\n');
        const char* after = hit + delim_len;
        bool        valid_after = (after + 2 <= end && after[0] == '-' && after[1] == '-') ||
                           (after + 2 <= end && after[0] == '\r' && after[1] == '\n') ||
                           (after + 1 <= end && after[0] == '\n');
        if (at_line_start && valid_after) {
            return hit;
        }
        search = hit + delim_len;
    }
    return NULL;
}

void
csilk_multipart_parse(csilk_ctx_t* c, csilk_multipart_handler_t handler)
{
    if (!c || !handler) {
        CSILK_LOG_W("Multipart: parser skipped - context or handler is missing");
        return;
    }

    size_t      data_len = 0;
    const char* data = csilk_ctx_get_body(c, &data_len);
    if (!data || data_len == 0) {
        CSILK_LOG_W("Multipart: parser skipped - body is missing or empty");
        return;
    }

    CSILK_LOG_T("Multipart: starting parser for request %p", (void*)c);

    const char* content_type = csilk_ctx_get_header(c, "Content-Type");
    char        boundary[CSILK_MAX_BOUNDARY_LEN + 1];
    if (_extract_boundary(content_type, boundary, sizeof(boundary)) != 0) {
        CSILK_LOG_W("Multipart: parser skipped - invalid or missing multipart boundary");
        return;
    }

    char delimiter[CSILK_MAX_BOUNDARY_LEN + 4];
    int  delim_n = snprintf(delimiter, sizeof(delimiter), "--%s", boundary);
    if (delim_n <= 2) {
        return;
    }
    size_t delim_len = (size_t)delim_n;
    size_t end_delim_len = delim_len + 2;

    const char* pos = data;
    const char* end = data + data_len;

    const char* first = _find_first_boundary(pos, end, delimiter, delim_len);
    if (!first) {
        CSILK_LOG_E("Multipart: invalid payload structure - first boundary marker not found");
        return;
    }
    if ((size_t)(end - first) >= end_delim_len && memcmp(first + delim_len, "--", 2) == 0) {
        return;
    }
    pos = first + delim_len;
    if (pos < end && *pos == '\r') {
        pos++;
    }
    if (pos < end && *pos == '\n') {
        pos++;
    }

    /* Iterate over each part in the multipart body.
     * Each part consists of headers (terminated by \r\n) followed by
     * the part body, then the next boundary delimiter. */
    while (pos < end) {
        csilk_multipart_part_t part;
        memset(&part, 0, sizeof(part));

        CSILK_LOG_T("Multipart: parsing part at byte offset %td", pos - data);

        /* Parse part headers strictly within [pos, end). */
        int header_count = 0;
        while (pos < end && *pos != '\r' && *pos != '\n') {
            const char* lf = (const char*)memchr(pos, '\n', (size_t)(end - pos));
            const char* hdr_end = lf ? ((lf > pos && lf[-1] == '\r') ? lf - 1 : lf) : end;
            size_t      line_len = (size_t)(hdr_end - pos);

            if (header_count < CSILK_MAX_PART_HEADERS) {
                header_count++;
                if (line_len >= 20 && strncasecmp(pos, "Content-Disposition:", 20) == 0) {
                    const char* cur = _skip_lws(pos + 20, hdr_end);
                    _parse_content_disposition(cur, hdr_end, &part);
                } else if (line_len >= 13 && strncasecmp(pos, "Content-Type:", 13) == 0) {
                    const char* cur = _skip_lws(pos + 13, hdr_end);
                    const char* val_end = _trim_lws_end(cur, hdr_end);
                    size_t      ct_len = (size_t)(val_end - cur);
                    if (ct_len >= sizeof(part.content_type)) {
                        ct_len = sizeof(part.content_type) - 1;
                    }
                    memcpy(part.content_type, cur, ct_len);
                    part.content_type[ct_len] = '\0';
                }
            }

            if (lf) {
                pos = lf + 1;
            } else {
                pos = end;
                break;
            }
        }

        /* Blank line marks the end of headers (RFC 5322 §2.1). */
        if ((size_t)(end - pos) >= 2 && pos[0] == '\r' && pos[1] == '\n') {
            pos += 2;
        } else if (pos < end && *pos == '\n') {
            pos += 1;
        }

        /* Locate the part body: scan forward for the next boundary delimiter. */
        const char* body_start = pos;
        const char* body_end = NULL;
        const char* search = pos;
        while (search < end) {
            size_t      remaining = (size_t)(end - search);
            const char* next_boundary =
                (const char*)_csilk_memmem(search, remaining, delimiter, delim_len);
            if (!next_boundary) {
                body_end = end;
                break;
            }
            if (next_boundary > pos && *(next_boundary - 1) == '\n') {
                body_end = next_boundary - 1;
                if (body_end > body_start && *(body_end - 1) == '\r') {
                    body_end--;
                }
                break;
            }
            search = next_boundary + delim_len;
        }
        if (!body_end) {
            body_end = end;
        }

        if (body_end > body_start) {
            part.data = (uint8_t*)body_start;
            part.data_len = (size_t)(body_end - body_start);
        }

        CSILK_LOG_D("Multipart: parsed part - name: '%s', filename: '%s', content-type: "
                    "'%s', size: %zu bytes",
                    part.name,
                    part.filename,
                    part.content_type,
                    part.data_len);

        part.ctx = c;

        /* Check part size limit to prevent DoS (CWE-434) */
        if (part.data_len > CSILK_MAX_PART_SIZE) {
            CSILK_LOG_E("Multipart: Part '%s' exceeds size limit (%zu > %d bytes)",
                        part.name[0] ? part.name : "(unnamed)",
                        part.data_len,
                        CSILK_MAX_PART_SIZE);
            csilk_status(c, 413); /* Payload Too Large */
            return;
        }

        CSILK_LOG_T("Multipart: invoking user handler for part '%s'", part.name);
        handler(&part);

        pos = body_end;
        if ((size_t)(end - pos) >= 2 && pos[0] == '\r' && pos[1] == '\n') {
            pos += 2;
        } else if (pos < end && *pos == '\n') {
            pos += 1;
        }
        if ((size_t)(end - pos) < delim_len) {
            CSILK_LOG_D("Multipart: reached end of payload or remaining data too short "
                        "for boundary");
            break;
        }
        if (memcmp(pos, delimiter, delim_len) != 0) {
            CSILK_LOG_W("Multipart: parsing break - expected boundary delimiter");
            break;
        }
        if ((size_t)(end - pos) >= end_delim_len && memcmp(pos + delim_len, "--", 2) == 0) {
            CSILK_LOG_D("Multipart: reached final boundary marker '--%s--'", boundary);
            break;
        }
        pos += delim_len;
        if (pos < end && *pos == '\r') {
            pos++;
        }
        if (pos < end && *pos == '\n') {
            pos++;
        }
    }

    CSILK_LOG_T("Multipart: parser execution finished for request %p", (void*)c);
}
