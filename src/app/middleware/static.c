/**
 * @file static.c
 * @brief Static file serving middleware implementation.
 * @copyright MIT License
 */

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/platform.h"
#include "internal/internal.h"
#include "internal/ctx_internal.h"

typedef struct {
    csilk_ctx_t* ctx;
    char         root_dir[CSILK_PATH_MAX];
    char         prefix[CSILK_PATH_MAX];
    char         request_path[CSILK_PATH_MAX];
    char         range_header[128];
    char         if_none_match[256];
    char         if_modified_since[64];
    char         accept_encoding[128];
    bool         has_range;
    bool         is_file_mode;

    /* Results filled by threadpool worker, consumed on event loop */
    int         status_code;
    const char* error_msg;
    int         fd;
    size_t      file_offset;
    size_t      file_length;
    size_t      total_size;
    char        content_range[128];
    char        mime_type[64];
    char        etag[64];
    char        last_modified[64];
    char        content_encoding[16];
    bool        vary_accept_encoding;
    bool        is_range_response;
} static_work_data_t;

typedef struct {
    const char* ext;
    const char* mime;
} static_mime_entry_t;

static const static_mime_entry_t k_static_mime_types[] = {
    {".html",  "text/html; charset=utf-8"             },
    {".htm",   "text/html; charset=utf-8"             },
    {".css",   "text/css; charset=utf-8"              },
    {".js",    "application/javascript; charset=utf-8"},
    {".mjs",   "application/javascript; charset=utf-8"},
    {".json",  "application/json; charset=utf-8"      },
    {".xml",   "application/xml; charset=utf-8"       },
    {".txt",   "text/plain; charset=utf-8"            },
    {".csv",   "text/csv; charset=utf-8"              },
    {".md",    "text/markdown; charset=utf-8"         },
    {".svg",   "image/svg+xml"                        },
    {".png",   "image/png"                            },
    {".jpg",   "image/jpeg"                           },
    {".jpeg",  "image/jpeg"                           },
    {".gif",   "image/gif"                            },
    {".webp",  "image/webp"                           },
    {".avif",  "image/avif"                           },
    {".ico",   "image/x-icon"                         },
    {".bmp",   "image/bmp"                            },
    {".woff",  "font/woff"                            },
    {".woff2", "font/woff2"                           },
    {".ttf",   "font/ttf"                             },
    {".otf",   "font/otf"                             },
    {".eot",   "application/vnd.ms-fontobject"        },
    {".wasm",  "application/wasm"                     },
    {".pdf",   "application/pdf"                      },
    {".mp4",   "video/mp4"                            },
    {".webm",  "video/webm"                           },
    {".mp3",   "audio/mpeg"                           },
    {".ogg",   "audio/ogg"                            },
    {".wav",   "audio/wav"                            },
    {".zip",   "application/zip"                      },
    {".gz",    "application/gzip"                     },
    {".br",    "application/x-brotli"                 },
};

static const char* const k_http_days[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
static const char* const k_http_months[12] = {
    "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

static const char*
get_mime_type(const char* path)
{
    if (!path) {
        return "application/octet-stream";
    }
    const char* slash = strrchr(path, '/');
    const char* bslash = strrchr(path, '\\');
    const char* base = slash > bslash ? slash : bslash;
    const char* ext = strrchr(base ? base : path, '.');
    if (!ext) {
        return "application/octet-stream";
    }
    size_t count = sizeof(k_static_mime_types) / sizeof(k_static_mime_types[0]);
    for (size_t i = 0; i < count; i++) {
        if (strcasecmp(ext, k_static_mime_types[i].ext) == 0) {
            return k_static_mime_types[i].mime;
        }
    }
    return "application/octet-stream";
}

/** @brief Format Unix epoch seconds as RFC 7231 IMF-fixdate (UTC). */
static void
format_http_date(int64_t epoch_sec, char* out, size_t cap)
{
    if (!out || cap == 0) {
        return;
    }
    if (epoch_sec < 0) {
        epoch_sec = 0;
    }
    int64_t days = epoch_sec / 86400;
    int64_t rem = epoch_sec % 86400;
    int     hour = (int)(rem / 3600);
    rem %= 3600;
    int minute = (int)(rem / 60);
    int second = (int)(rem % 60);

    /* 1970-01-01 was a Thursday (index 4). */
    int wday = (int)((days + 4) % 7);
    if (wday < 0) {
        wday += 7;
    }

    /* Howard Hinnant's civil-from-days algorithm. */
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int     day = (int)(doy - (153 * mp + 2) / 5 + 1);
    int     month = (int)(mp + (mp < 10 ? 3 : -9));
    y += (month <= 2);

    snprintf(out,
             cap,
             "%s, %02d %s %04lld %02d:%02d:%02d GMT",
             k_http_days[wday],
             day,
             k_http_months[month - 1],
             (long long)y,
             hour,
             minute,
             second);
}

static int
parse_two_digits(const char* p, int* out)
{
    if (p[0] < '0' || p[0] > '9' || p[1] < '0' || p[1] > '9') {
        return -1;
    }
    *out = (p[0] - '0') * 10 + (p[1] - '0');
    return 0;
}

/** @brief Parse RFC 7231 IMF-fixdate ("Day, DD Mon YYYY HH:MM:SS GMT") to UTC epoch. */
static int
parse_http_date(const char* s, int64_t* out_epoch)
{
    if (!s || !out_epoch) {
        return -1;
    }
    while (*s == ' ' || *s == '\t') {
        s++;
    }
    /* Expect "Wdy, DD Mon YYYY HH:MM:SS GMT" (29 chars). */
    if (strlen(s) < 29 || s[3] != ',' || s[4] != ' ' || s[7] != ' ' || s[11] != ' ' ||
        s[16] != ' ' || s[19] != ':' || s[22] != ':' || s[25] != ' ' ||
        strncmp(s + 26, "GMT", 3) != 0) {
        return -1;
    }

    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
    if (parse_two_digits(s + 5, &day) != 0 || parse_two_digits(s + 17, &hour) != 0 ||
        parse_two_digits(s + 20, &minute) != 0 || parse_two_digits(s + 23, &second) != 0) {
        return -1;
    }
    int y_hi = 0;
    int y_lo = 0;
    if (parse_two_digits(s + 12, &y_hi) != 0 || parse_two_digits(s + 14, &y_lo) != 0) {
        return -1;
    }
    int year = y_hi * 100 + y_lo;

    int month = 0;
    for (int i = 0; i < 12; i++) {
        if (strncmp(s + 8, k_http_months[i], 3) == 0) {
            month = i + 1;
            break;
        }
    }
    if (month == 0 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 60) {
        return -1;
    }
    if (second == 60) {
        second = 59;
    }

    /* Howard Hinnant's days-from-civil algorithm. */
    int64_t y = (int64_t)year - (month <= 2);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;

    *out_epoch = days * 86400 + (int64_t)hour * 3600 + (int64_t)minute * 60 + (int64_t)second;
    return 0;
}

/** @brief Weak ETag comparison per RFC 9110 §13.1.2 (supports *, lists, W/). */
static int
etag_matches(const char* if_none_match, const char* etag)
{
    if (!if_none_match || !*if_none_match || !etag || !*etag) {
        return 0;
    }
    const char* target = etag;
    if (strncmp(target, "W/", 2) == 0) {
        target += 2;
    }
    size_t target_len = strlen(target);

    const char* p = if_none_match;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') {
            p++;
        }
        if (!*p) {
            break;
        }
        const char* item = p;
        if (p[0] == '*' && (p[1] == '\0' || p[1] == ',' || p[1] == ' ' || p[1] == '\t')) {
            return 1;
        }
        if (strncmp(p, "W/", 2) == 0) {
            p += 2;
        }
        if (*p == '"') {
            const char* start = p;
            p++;
            while (*p && *p != '"') {
                p++;
            }
            if (*p == '"') {
                p++;
                size_t len = (size_t)(p - start);
                if (len == target_len && memcmp(start, target, len) == 0) {
                    return 1;
                }
            }
        } else {
            (void)item;
        }
        while (*p && *p != ',') {
            p++;
        }
    }
    return 0;
}

/** @brief Check whether Accept-Encoding allows the exact coding token (q > 0). */
static int
accepts_encoding(const char* header, const char* token)
{
    if (!header || !*header || !token) {
        return 0;
    }
    size_t      tok_len = strlen(token);
    const char* p = header;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == ',') {
            p++;
        }
        if (!*p) {
            break;
        }
        const char* name = p;
        while (*p && *p != ',' && *p != ';') {
            p++;
        }
        size_t name_len = (size_t)(p - name);
        while (name_len > 0 && (name[name_len - 1] == ' ' || name[name_len - 1] == '\t')) {
            name_len--;
        }

        int q_zero = 0;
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
                        int         nonzero = 0;
                        while (*q && *q != ',' && *q != ';' && *q != ' ' && *q != '\t') {
                            if (*q >= '1' && *q <= '9') {
                                nonzero = 1;
                            }
                            q++;
                        }
                        if (q != val && !nonzero) {
                            q_zero = 1;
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

        if (name_len == tok_len && strncasecmp(name, token, tok_len) == 0) {
            return !q_zero;
        }
        if (*p == ',') {
            p++;
        }
    }
    return 0;
}

static void
populate_metadata(static_work_data_t* data, const csilk_io_stat_t* st, const char* enc_suffix)
{
    uint64_t mtime_sec = (uint64_t)st->st_mtim.tv_sec;
    uint64_t fsize = (uint64_t)st->st_size;
    if (enc_suffix && enc_suffix[0] != '\0') {
        snprintf(data->etag,
                 sizeof(data->etag),
                 "\"%" PRIx64 "-%" PRIx64 "-%s\"",
                 mtime_sec,
                 fsize,
                 enc_suffix);
    } else {
        snprintf(data->etag, sizeof(data->etag), "\"%" PRIx64 "-%" PRIx64 "\"", mtime_sec, fsize);
    }
    format_http_date((int64_t)mtime_sec, data->last_modified, sizeof(data->last_modified));
}

static void
apply_conditional_304(static_work_data_t* data, int64_t mtime_sec)
{
    if (data->status_code != CSILK_STATUS_OK) {
        return;
    }
    bool not_modified = false;
    if (data->if_none_match[0] != '\0') {
        /* RFC 9110 §13.1.3: If-None-Match takes precedence over If-Modified-Since. */
        not_modified = (etag_matches(data->if_none_match, data->etag) != 0);
    } else if (data->if_modified_since[0] != '\0') {
        int64_t ims_sec = 0;
        if (parse_http_date(data->if_modified_since, &ims_sec) == 0 && mtime_sec <= ims_sec) {
            not_modified = true;
        }
    }

    if (not_modified) {
        if (data->fd >= 0) {
            csilk_io_fs_t close_req;
            csilk_io_fs_close(NULL, &close_req, data->fd, NULL);
            data->fd = -1;
        }
        data->status_code = CSILK_STATUS_NOT_MODIFIED;
        data->error_msg = NULL;
    }
}

static int
is_path_under_root(const char* resolved_root, const char* resolved_path)
{
    size_t root_len = strlen(resolved_root);
#ifdef _WIN32
    bool prefix_match = strncasecmp(resolved_root, resolved_path, root_len) == 0;
#else
    bool prefix_match = strncmp(resolved_root, resolved_path, root_len) == 0;
#endif
    return prefix_match && (resolved_path[root_len] == '/' || resolved_path[root_len] == '\0');
}

static int
open_regular_file(const char* path, csilk_io_stat_t* out_stat, int* out_err_status)
{
    csilk_io_fs_t open_req;
    int           fd = csilk_io_fs_open(NULL, &open_req, path, O_RDONLY | CSILK_O_BINARY, 0, NULL);
    csilk_io_fs_req_cleanup(&open_req);
    if (fd < 0) {
        if (out_err_status) {
            *out_err_status = CSILK_STATUS_NOT_FOUND;
        }
        return -1;
    }
    csilk_io_fs_t stat_req;
    if (csilk_io_fs_fstat(NULL, &stat_req, fd, NULL) != 0 || !S_ISREG(stat_req.statbuf.st_mode)) {
        csilk_io_fs_req_cleanup(&stat_req);
        csilk_io_fs_t close_req;
        csilk_io_fs_close(NULL, &close_req, fd, NULL);
        if (out_err_status) {
            *out_err_status = CSILK_STATUS_FORBIDDEN;
        }
        return -1;
    }
    *out_stat = stat_req.statbuf;
    csilk_io_fs_req_cleanup(&stat_req);
    return fd;
}

static int
try_open_precompressed(static_work_data_t* data,
                       const char*         resolved_root,
                       const char*         resolved_file,
                       const char*         ext,
                       const char*         encoding,
                       csilk_io_stat_t*    out_stat)
{
    char cand_path[CSILK_PATH_MAX];
    char resolved_cand[CSILK_PATH_MAX];
    int  nw = snprintf(cand_path, sizeof(cand_path), "%s%s", resolved_file, ext);
    if (nw < 0 || (size_t)nw >= sizeof(cand_path) ||
        csilk_realpath(cand_path, resolved_cand, sizeof(resolved_cand)) == NULL ||
        !is_path_under_root(resolved_root, resolved_cand)) {
        return -1;
    }
    int fd = open_regular_file(resolved_cand, out_stat, NULL);
    if (fd < 0) {
        return -1;
    }
    snprintf(data->content_encoding, sizeof(data->content_encoding), "%s", encoding);
    data->vary_accept_encoding = true;
    return fd;
}

static void
compute_range_response(static_work_data_t* data)
{
    if (!data->has_range || strncmp(data->range_header, "bytes=", 6) != 0) {
        data->is_range_response = false;
        data->status_code = CSILK_STATUS_OK;
        data->file_offset = 0;
        data->file_length = data->total_size;
        return;
    }

    const char* range_val = data->range_header + 6;
    char*       dash = strchr((char*)range_val, '-');
    if (!dash) {
        data->status_code = CSILK_STATUS_RANGE_NOT_SATISFIABLE;
        return;
    }

    if (data->total_size == 0) {
        data->status_code = CSILK_STATUS_RANGE_NOT_SATISFIABLE;
        return;
    }

    long long range_start = 0;
    long long range_end = (long long)data->total_size - 1;

    if (range_val == dash) {
        /* Suffix range: bytes=-N */
        char*     endptr = NULL;
        long long suffix_len = strtoll(dash + 1, &endptr, 10);
        if (endptr == dash + 1 || suffix_len <= 0) {
            data->status_code = CSILK_STATUS_RANGE_NOT_SATISFIABLE;
            return;
        }
        if (suffix_len >= (long long)data->total_size) {
            range_start = 0;
        } else {
            range_start = (long long)data->total_size - suffix_len;
        }
        range_end = (long long)data->total_size - 1;
    } else {
        /* Prefix or closed range: bytes=N- or bytes=N-M */
        char* endptr = NULL;
        range_start = strtoll(range_val, &endptr, 10);
        if (endptr == range_val || range_start < 0 || range_start >= (long long)data->total_size) {
            data->status_code = CSILK_STATUS_RANGE_NOT_SATISFIABLE;
            return;
        }
        if (*(dash + 1) != '\0') {
            endptr = NULL;
            range_end = strtoll(dash + 1, &endptr, 10);
            if (endptr == dash + 1) {
                data->status_code = CSILK_STATUS_RANGE_NOT_SATISFIABLE;
                return;
            }
            if (range_end >= (long long)data->total_size) {
                range_end = (long long)data->total_size - 1;
            }
        }
    }

    if (range_start > range_end || range_start >= (long long)data->total_size) {
        data->status_code = CSILK_STATUS_RANGE_NOT_SATISFIABLE;
        return;
    }

    data->is_range_response = true;
    data->file_offset = (size_t)range_start;
    data->file_length = (size_t)(range_end - range_start + 1);
    snprintf(data->content_range,
             sizeof(data->content_range),
             "bytes %lld-%lld/%zu",
             range_start,
             range_end,
             data->total_size);
    data->status_code = CSILK_STATUS_PARTIAL_CONTENT;
}

/** @brief Check if a string contains null bytes or ASCII control characters. */
static int
contains_null_or_control(const char* str)
{
    if (!str) {
        return 1;
    }
    while (*str) {
        if ((unsigned char)*str < 0x20) {
            return 1;
        }
        ++str;
    }
    return 0;
}

/** @brief Check if a path contains "../" or "..\\" directory traversal sequences. */
static int
contains_path_traversal(const char* path)
{
    if (!path) {
        return 1;
    }
    const char* p = path;
    while (*p) {
        if (p[0] == '.' && p[1] == '.') {
            char prev = (p == path) ? '/' : *(p - 1);
            char next = *(p + 2);
            int  is_prev_sep = (prev == '/' || prev == '\\' || prev == '\0');
            int  is_next_sep = (next == '/' || next == '\\' || next == '\0');
            if (is_prev_sep && is_next_sep) {
                return 1;
            }
        }
        ++p;
    }
    return 0;
}

/**
 * @brief Copy a path into a fixed buffer, rejecting truncation.
 *
 * @return 0 on success, -1 if @p src does not fit in @p cap (including NUL).
 */
static int
copy_path(char* dst, size_t cap, const char* src)
{
    size_t len = strlen(src);
    if (len >= cap) {
        return -1;
    }
    memcpy(dst, src, len + 1);
    return 0;
}

static void
static_work_cb(csilk_io_work_t* req)
{
    static_work_data_t* data = (static_work_data_t*)req->data;
    char                full_path[CSILK_PATH_MAX];
    char                resolved_root[CSILK_PATH_MAX];
    char                resolved_file[CSILK_PATH_MAX];

    if (contains_null_or_control(data->request_path) ||
        contains_path_traversal(data->request_path)) {
        data->status_code = CSILK_STATUS_FORBIDDEN;
        data->error_msg = "Forbidden";
        return;
    }

    if (csilk_realpath(data->root_dir, resolved_root, sizeof(resolved_root)) == NULL) {
        data->status_code = CSILK_STATUS_INTERNAL_SERVER_ERROR;
        data->error_msg = "Internal Server Error";
        return;
    }

    const char* relative_path = data->request_path;
    if (data->prefix[0] != '\0' &&
        strncmp(relative_path, data->prefix, strlen(data->prefix)) == 0) {
        relative_path += strlen(data->prefix);
        if (*relative_path == '/') {
            relative_path++;
        }
    }

    int nwritten = snprintf(full_path, sizeof(full_path), "%s/%s", data->root_dir, relative_path);
    if (nwritten < 0 || (size_t)nwritten >= sizeof(full_path)) {
        data->status_code = CSILK_STATUS_INTERNAL_SERVER_ERROR;
        data->error_msg = "Internal Server Error";
        return;
    }

    if (csilk_realpath(full_path, resolved_file, sizeof(resolved_file)) == NULL) {
        data->status_code = CSILK_STATUS_NOT_FOUND;
        data->error_msg = "Not Found";
        return;
    }

    if (!is_path_under_root(resolved_root, resolved_file)) {
        data->status_code = CSILK_STATUS_FORBIDDEN;
        data->error_msg = "Forbidden";
        return;
    }

    csilk_io_stat_t served_stat;
    int             err_status = CSILK_STATUS_NOT_FOUND;
    int             fd = open_regular_file(resolved_file, &served_stat, &err_status);
    if (fd < 0) {
        data->status_code = err_status;
        data->error_msg = (err_status == CSILK_STATUS_FORBIDDEN) ? "Forbidden" : "Not Found";
        return;
    }

    data->fd = fd;
    data->total_size = served_stat.st_size;

    const char* mime = get_mime_type(resolved_file);
    strncpy(data->mime_type, mime, sizeof(data->mime_type) - 1);
    data->mime_type[sizeof(data->mime_type) - 1] = '\0';

    if (!data->has_range && data->accept_encoding[0] != '\0') {
        csilk_io_stat_t alt_stat;
        int             alt_fd = -1;
        if (accepts_encoding(data->accept_encoding, "br")) {
            alt_fd =
                try_open_precompressed(data, resolved_root, resolved_file, ".br", "br", &alt_stat);
        }
        if (alt_fd < 0 && accepts_encoding(data->accept_encoding, "gzip")) {
            alt_fd = try_open_precompressed(
                data, resolved_root, resolved_file, ".gz", "gzip", &alt_stat);
        }
        if (alt_fd >= 0) {
            csilk_io_fs_t close_orig;
            csilk_io_fs_close(NULL, &close_orig, data->fd, NULL);
            data->fd = alt_fd;
            data->total_size = alt_stat.st_size;
            served_stat = alt_stat;
        }
    }

    populate_metadata(data, &served_stat, data->content_encoding);
    compute_range_response(data);
    apply_conditional_304(data, (int64_t)served_stat.st_mtim.tv_sec);
}

/** @brief Work callback: open and stat a specific file.
 *
 * Runs in the thread pool. Opens the file specified by data->root_dir
 * and sets up range response.
 *
 * @param req I/O work request. req->data points to static_work_data_t.
 */
static void
file_work_cb(csilk_io_work_t* req)
{
    static_work_data_t* data = (static_work_data_t*)req->data;
    csilk_io_stat_t     st;
    int                 err_status = CSILK_STATUS_NOT_FOUND;
    int                 fd = open_regular_file(data->root_dir, &st, &err_status);
    if (fd < 0) {
        data->status_code = err_status;
        data->error_msg = (err_status == CSILK_STATUS_FORBIDDEN) ? "Forbidden" : "Not Found";
        return;
    }

    data->fd = fd;
    data->total_size = st.st_size;
    populate_metadata(data, &st, NULL);

    const char* mime = get_mime_type(data->root_dir);
    strncpy(data->mime_type, mime, sizeof(data->mime_type) - 1);
    data->mime_type[sizeof(data->mime_type) - 1] = '\0';

    compute_range_response(data);
    apply_conditional_304(data, (int64_t)st.st_mtim.tv_sec);
}

static void
static_after_work_cb(csilk_io_work_t* req, int status)
{
    static_work_data_t* data = (static_work_data_t*)req->data;
    if (!data) {
        return;
    }
    csilk_ctx_t* c = data->ctx;
    req->data = c;

    if (status < 0) {
        if (data->fd >= 0) {
            csilk_io_fs_t close_req;
            csilk_io_fs_close(NULL, &close_req, data->fd, NULL);
        }
        free(data);
        _csilk_ctx_async_ref_decr(c);
        return;
    }

    int sc = data->status_code;
    if (sc == CSILK_STATUS_OK || sc == CSILK_STATUS_PARTIAL_CONTENT ||
        sc == CSILK_STATUS_NOT_MODIFIED) {
        if (data->etag[0] != '\0') {
            csilk_ctx_set_header(c, "ETag", data->etag);
        }
        if (data->last_modified[0] != '\0') {
            csilk_ctx_set_header(c, "Last-Modified", data->last_modified);
        }
        if (data->vary_accept_encoding && sc != CSILK_STATUS_PARTIAL_CONTENT) {
            csilk_ctx_set_header(c, "Vary", "Accept-Encoding");
        }
        if (sc != CSILK_STATUS_NOT_MODIFIED) {
            csilk_ctx_set_header(c, "Content-Type", data->mime_type);
            csilk_ctx_set_header(c, "Accept-Ranges", "bytes");
        }
        if (sc == CSILK_STATUS_OK) {
            if (data->content_encoding[0] != '\0') {
                csilk_ctx_set_header(c, "Content-Encoding", data->content_encoding);
            }
            csilk_ctx_set_file_response(c, data->fd, 0, data->total_size);
        } else if (sc == CSILK_STATUS_PARTIAL_CONTENT) {
            csilk_ctx_set_header(c, "Content-Range", data->content_range);
            csilk_ctx_set_file_response(c, data->fd, data->file_offset, data->file_length);
        }
        csilk_status(c, sc);
    } else {
        if (data->fd >= 0) {
            csilk_io_fs_t close_req;
            csilk_io_fs_close(NULL, &close_req, data->fd, NULL);
        }
        if (data->error_msg) {
            csilk_string(c, sc, data->error_msg);
        } else {
            csilk_status(c, sc);
        }
    }

    _csilk_send_response(c);
    _csilk_ctx_async_ref_decr(c);
    free(data);
}

static void
dispatch_static_work(csilk_ctx_t* c, static_work_data_t* data, void (*work_cb)(csilk_io_work_t*))
{
    const char* range = csilk_ctx_get_header(c, "Range");
    if (range) {
        data->has_range = true;
        if (copy_path(data->range_header, sizeof(data->range_header), range) != 0) {
            free(data);
            csilk_string(c, CSILK_STATUS_RANGE_NOT_SATISFIABLE, "Range Not Satisfiable");
            _csilk_send_response(c);
            return;
        }
    }
    const char* inm = csilk_ctx_get_header(c, "If-None-Match");
    if (inm) {
        (void)copy_path(data->if_none_match, sizeof(data->if_none_match), inm);
    }
    const char* ims = csilk_ctx_get_header(c, "If-Modified-Since");
    if (ims) {
        (void)copy_path(data->if_modified_since, sizeof(data->if_modified_since), ims);
    }
    const char* ae = csilk_ctx_get_header(c, "Accept-Encoding");
    if (ae) {
        (void)copy_path(data->accept_encoding, sizeof(data->accept_encoding), ae);
    }

    csilk_ctx_set_async(c, 1);
    csilk_io_work_t* req = _csilk_get_work_req(c);
    req->data = data;
    csilk_io_loop_t* loop = _csilk_ctx_loop(c);
    _csilk_ctx_async_ref_incr(c);
    int rc = csilk_io_queue_work(loop, req, work_cb, static_after_work_cb);
    if (rc != 0) {
        CSILK_LOG_E("Static: failed to queue work: %d", rc);
        _csilk_ctx_async_ref_decr(c);
        free(data);
        req->data = c;
        csilk_status(c, CSILK_STATUS_INTERNAL_SERVER_ERROR);
        _csilk_send_response(c);
    }
}

void
csilk_static(csilk_ctx_t* c, const char* root_dir)
{
    if (!c || !root_dir) {
        return;
    }
    static_work_data_t* data = calloc(1, sizeof(static_work_data_t));
    if (!data) {
        csilk_status(c, CSILK_STATUS_INTERNAL_SERVER_ERROR);
        _csilk_send_response(c);
        return;
    }
    data->ctx = c;
    data->fd = -1;
    if (copy_path(data->root_dir, sizeof(data->root_dir), root_dir) != 0) {
        CSILK_LOG_E("Static: root path exceeds %zu bytes", sizeof(data->root_dir) - 1);
        free(data);
        csilk_string(c, CSILK_STATUS_INTERNAL_SERVER_ERROR, "Static root path too long");
        _csilk_send_response(c);
        return;
    }

    const char* prefix = (const char*)csilk_get(c, "static_prefix");
    if (prefix && copy_path(data->prefix, sizeof(data->prefix), prefix) != 0) {
        CSILK_LOG_E("Static: prefix exceeds %zu bytes", sizeof(data->prefix) - 1);
        free(data);
        csilk_string(c, CSILK_STATUS_INTERNAL_SERVER_ERROR, "Static prefix too long");
        _csilk_send_response(c);
        return;
    }
    const char* path = csilk_ctx_get_path(c);
    if (path && copy_path(data->request_path, sizeof(data->request_path), path) != 0) {
        free(data);
        csilk_string(c, CSILK_STATUS_URI_TOO_LONG, "URI Too Long");
        _csilk_send_response(c);
        return;
    }
    dispatch_static_work(c, data, static_work_cb);
}

void
csilk_file(csilk_ctx_t* c, const char* file_path)
{
    if (!c || !file_path) {
        return;
    }
    static_work_data_t* data = calloc(1, sizeof(static_work_data_t));
    if (!data) {
        csilk_status(c, CSILK_STATUS_INTERNAL_SERVER_ERROR);
        _csilk_send_response(c);
        return;
    }
    data->ctx = c;
    data->fd = -1;
    data->is_file_mode = true;
    if (copy_path(data->root_dir, sizeof(data->root_dir), file_path) != 0) {
        CSILK_LOG_E("Static: file path exceeds %zu bytes", sizeof(data->root_dir) - 1);
        free(data);
        csilk_string(c, CSILK_STATUS_INTERNAL_SERVER_ERROR, "File path too long");
        _csilk_send_response(c);
        return;
    }
    dispatch_static_work(c, data, file_work_cb);
}
