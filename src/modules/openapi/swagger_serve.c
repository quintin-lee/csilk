/**
 * @file swagger_serve.c
 * @brief HTTP serving of Swagger UI assets and OpenAPI spec.
 *
 * The Swagger UI page is compiled into the binary as a static string and
 * served at a designated route by csilk_serve_swagger_ui(). It loads the
 * /openapi.json endpoint at runtime. The OpenAPI spec itself is generated
 * on demand (with caching) by csilk_serve_openapi().
 *
 * @copyright MIT License
 */

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/platform.h"
#include "csilk/csilk.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/core/sync.h"
#include "csilk/openapi/openapi.h"
#include "csilk/reflection/reflect.h"

enum { OPENAPI_CACHE_CAP = 16 };

typedef struct {
    const csilk_router_t* router;
    char*                 json;
} openapi_cache_entry_t;

static void openapi_invalidate_cache(const csilk_router_t* r);

static csilk_mutex_t         s_openapi_cache_mutex;
static csilk_once_t          s_openapi_cache_once = CSILK_ONCE_INIT;
static openapi_cache_entry_t s_openapi_cache[OPENAPI_CACHE_CAP];
static size_t                s_openapi_cache_next_evict = 0;

static const csilk_openapi_ops_t g_openapi_ops = {
    .serve_openapi = csilk_serve_openapi,
    .serve_swagger_ui = csilk_serve_swagger_ui,
    .invalidate_cache = openapi_invalidate_cache,
};

/** @brief Compiled-in Swagger UI HTML page template.
 *
 * Assets are served from this origin (`/csilk-docs/`).  There is deliberately
 * no third-party CDN fallback: loading executable script from a remote origin
 * would both violate a strict CSP and add a supply-chain dependency for a
 * documentation page. */
static const char swagger_ui_html_template[] =
    "<!-- HTML for csilk Swagger UI (local assets only) -->\n"
    "<!DOCTYPE html>\n"
    "<html lang=\"en\">\n"
    "<head>\n"
    "<meta charset=\"utf-8\">\n"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
    "<title>csilk API Documentation</title>\n"
    "<link rel=\"stylesheet\" href=\"/csilk-docs/swagger-ui.css\">\n"
    "<link rel=\"icon\" type=\"image/png\" href=\"/csilk-docs/favicon-32x32.png\" "
    "sizes=\"32x32\">\n"
    "<link rel=\"icon\" type=\"image/png\" href=\"/csilk-docs/favicon-16x16.png\" "
    "sizes=\"16x16\">\n"
    "<style>\n"
    "  html { box-sizing: border-box; overflow: -moz-scrollbars-vertical; overflow-y: scroll; }\n"
    "  *, *:before, *:after { box-sizing: inherit; }\n"
    "  body { margin: 0; background: #fafafa; }\n"
    "  .swagger-ui .topbar { display: none; }\n"
    "</style>\n"
    "</head>\n"
    "<body>\n"
    "<div id=\"swagger-ui\"></div>\n"
    "<script>\n"
    "function initSwaggerUI() {\n"
    "  if (typeof SwaggerUIBundle === 'undefined' || typeof SwaggerUIStandalonePreset === "
    "'undefined') {\n"
    "    return;\n"
    "  }\n"
    "  window.ui = SwaggerUIBundle({\n"
    "    url: \"%s\",\n"
    "    dom_id: \"#swagger-ui\",\n"
    "    deepLinking: true,\n"
    "    presets: [\n"
    "      SwaggerUIBundle.presets.apis,\n"
    "      SwaggerUIStandalonePreset\n"
    "    ],\n"
    "    plugins: [\n"
    "      SwaggerUIBundle.plugins.DownloadUrl\n"
    "    ],\n"
    "    layout: \"StandaloneLayout\",\n"
    "    showExtensions: true,\n"
    "    showCommonExtensions: true\n"
    "  });\n"
    "}\n"
    "function loadScript(src, cb) {\n"
    "  var s = document.createElement('script');\n"
    "  s.src = src;\n"
    "  s.onload = cb;\n"
    "  s.onerror = function() { console.error('Failed to load Swagger UI script:', src); };\n"
    "  document.head.appendChild(s);\n"
    "}\n"
    "window.onload = function() {\n"
    "  loadScript('/csilk-docs/swagger-ui-bundle.js', function() {\n"
    "    loadScript('/csilk-docs/swagger-ui-standalone-preset.js', function() {\n"
    "      initSwaggerUI();\n"
    "    });\n"
    "  });\n"
    "};\n"
    "</script>\n"
    "</body>\n"
    "</html>\n";

static void
openapi_cache_cleanup(void)
{
    csilk_mutex_lock(&s_openapi_cache_mutex);
    for (size_t i = 0; i < OPENAPI_CACHE_CAP; i++) {
        free(s_openapi_cache[i].json);
        s_openapi_cache[i].json = NULL;
        s_openapi_cache[i].router = NULL;
    }
    csilk_mutex_unlock(&s_openapi_cache_mutex);
    csilk_mutex_destroy(&s_openapi_cache_mutex);
}

static void
openapi_cache_init_once(void)
{
    csilk_mutex_init(&s_openapi_cache_mutex);
    atexit(openapi_cache_cleanup);
}

static void
openapi_invalidate_cache(const csilk_router_t* r)
{
    csilk_once(&s_openapi_cache_once, openapi_cache_init_once);
    csilk_mutex_lock(&s_openapi_cache_mutex);
    for (size_t i = 0; i < OPENAPI_CACHE_CAP; i++) {
        if (!r || s_openapi_cache[i].router == r) {
            free(s_openapi_cache[i].json);
            s_openapi_cache[i].json = NULL;
            s_openapi_cache[i].router = NULL;
        }
    }
    csilk_mutex_unlock(&s_openapi_cache_mutex);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor)) static void
_csilk_openapi_ctor(void)
{
    (void)csilk_plugin_register_capability(CSILK_CAP_OPENAPI_OPS, &g_openapi_ops);
}
#endif

/** @brief Serve the generated OpenAPI 3.0 spec as a JSON response.
 *
 * Intended to be called from within a route handler. Generates the OpenAPI
 * document via csilk_generate_openapi_json() and sends it as a JSON response.
 *
 * @param c           The request context.
 * @param r           The router instance.
 * @param title       API title.
 * @param version     API version.
 * @param description API description.
 * @note The response is sent synchronously via csilk_json_string(). On failure,
 *       a 500 error response is sent. */
void
csilk_serve_openapi(csilk_ctx_t*    c,
                    csilk_router_t* r,
                    const char*     title,
                    const char*     version,
                    const char*     description)
{
    if (!c || !r) {
        return;
    }

    csilk_once(&s_openapi_cache_once, openapi_cache_init_once);
    csilk_mutex_lock(&s_openapi_cache_mutex);

    const char* cached_json = NULL;
    size_t      free_slot = OPENAPI_CACHE_CAP;
    for (size_t i = 0; i < OPENAPI_CACHE_CAP; i++) {
        if (s_openapi_cache[i].router == r) {
            cached_json = s_openapi_cache[i].json;
            break;
        }
        if (s_openapi_cache[i].router == NULL && free_slot == OPENAPI_CACHE_CAP) {
            free_slot = i;
        }
    }

    if (!cached_json) {
        csilk_json_t* doc = csilk_generate_openapi_json(r, title, version, description);
        if (doc) {
            char* serialized = csilk_json_serialize(doc, NULL);
            csilk_json_free(doc);
            if (serialized) {
                size_t slot = free_slot;
                if (slot == OPENAPI_CACHE_CAP) {
                    slot = s_openapi_cache_next_evict;
                    s_openapi_cache_next_evict =
                        (s_openapi_cache_next_evict + 1) % OPENAPI_CACHE_CAP;
                    free(s_openapi_cache[slot].json);
                }
                s_openapi_cache[slot].router = r;
                s_openapi_cache[slot].json = serialized;
                cached_json = serialized;
            }
        }
    }

    if (cached_json) {
        csilk_json_string(c, CSILK_STATUS_OK, cached_json);
    } else {
        csilk_json_error(c, CSILK_STATUS_INTERNAL_SERVER_ERROR, "Failed to generate OpenAPI spec");
    }
    csilk_mutex_unlock(&s_openapi_cache_mutex);
}

/**
 * @brief Escape a string for safe embedding inside a JavaScript double-quoted
 *        literal in an inline <script> element.
 *
 * `<`, `>` and `&` become \uXXXX so a hostile `</script>` cannot terminate
 * the element; quote, backslash and control characters are escaped so the
 * value cannot break out of the literal.
 *
 * @return Heap buffer owned by the caller, or NULL on allocation failure.
 */
static char*
js_string_escape(const char* src)
{
    size_t len = strlen(src);
    if (len > (SIZE_MAX - 1) / 6) {
        return NULL;
    }
    char* out = malloc(len * 6 + 1);
    if (!out) {
        return NULL;
    }

    size_t o = 0;
    for (const unsigned char* p = (const unsigned char*)src; *p; p++) {
        unsigned char ch = *p;
        char          tmp[8];
        const char*   rep;
        switch (ch) {
        case '\\':
            rep = "\\\\";
            break;
        case '"':
            rep = "\\\"";
            break;
        case '\n':
            rep = "\\n";
            break;
        case '\r':
            rep = "\\r";
            break;
        case '\t':
            rep = "\\t";
            break;
        default:
            if (ch < 0x20 || ch == '<' || ch == '>' || ch == '&') {
                snprintf(tmp, sizeof(tmp), "\\u%04x", ch);
                rep = tmp;
            } else {
                tmp[0] = (char)ch;
                tmp[1] = '\0';
                rep = tmp;
            }
            break;
        }
        size_t rl = strlen(rep);
        memcpy(out + o, rep, rl);
        o += rl;
    }
    out[o] = '\0';
    return out;
}

/** @brief Serve the embedded Swagger UI page with a custom OpenAPI spec URL.
 *  @param c        The request context.
 *  @param spec_url URL of the OpenAPI JSON specification (e.g. "/openapi.json").
 */
void
csilk_serve_swagger_ui_ext(csilk_ctx_t* c, const char* spec_url)
{
    if (!c) {
        return;
    }
    const char* url = (spec_url && *spec_url) ? spec_url : "/openapi.json";

    char* escaped = js_string_escape(url);
    if (!escaped) {
        csilk_string(c, CSILK_STATUS_INTERNAL_SERVER_ERROR, "Out of memory");
        return;
    }

    size_t html_cap = sizeof(swagger_ui_html_template) + strlen(escaped) + 1;
    char*  html = malloc(html_cap);
    if (html) {
        snprintf(html, html_cap, swagger_ui_html_template, escaped);
        csilk_ctx_set_header(c, "Content-Type", "text/html; charset=utf-8");
        csilk_string(c, CSILK_STATUS_OK, html);
        free(html);
    }
    free(escaped);
}

/** @brief Serve the embedded Swagger UI page.
 *  The page loads /openapi.json at runtime to render interactive documentation.
 */
void
csilk_serve_swagger_ui(csilk_ctx_t* c)
{
    csilk_serve_swagger_ui_ext(c, "/openapi.json");
}
