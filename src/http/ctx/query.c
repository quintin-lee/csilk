/**
 * @file query.c
 * @brief Query string and form-urlencoded parsing implementation.
 *
 * Parses URL query strings and application/x-www-form-urlencoded request
 * bodies into the context's hash maps.  Both parsers share the same
 * key-value splitting and URL-decoding logic.
 *
 * @copyright MIT License
 */

#include <ctype.h>
#include <string.h>

#include "internal/ctx_internal.h"
#include "base/header_map.h"
#include "internal/internal.h"

/* Forward declaration */
static void parse_key_value_pairs(csilk_ctx_t* c, char* qs, csilk_kv_map_t* target_map);

/** @brief Common key-value pair parser for query strings and form bodies.
 *
 * Splits the input on '&' and each pair on '=', URL-decodes both key and
 * value, and stores them in the given hash map.  Operates on arena-allocated
 * memory (the input is modified in-place).
 *
 * @param c           The request context.
 * @param qs          Arena-allocated, mutable copy of the key-value string.
 * @param target_map  Pointer to the target hash map (query_params or form_params).
 */
static void
parse_key_value_pairs(csilk_ctx_t* c, char* qs, csilk_kv_map_t* target_map)
{
    char* pos = qs;
    while (pos && *pos) {
        char* amp = strchr(pos, '&');
        if (amp) {
            *amp = '\0';
        }

        char* eq = strchr(pos, '=');
        char* key = pos;
        char* value = NULL;

        if (eq) {
            *eq = '\0';
            value = eq + 1;
        } else {
            value = "";
        }

        if (*key != '\0') {
            csilk_url_decode(key, strlen(key) * 3 + 1);
            if (value && *value != '\0') {
                csilk_url_decode(value, strlen(value) * 3 + 1);
            }
            map_kv_add(c->arena, target_map, key, value);
            CSILK_LOG_T("Context: parsed %s = %s", key, value);
        }

        if (amp) {
            pos = amp + 1;
        } else {
            pos = NULL;
        }
    }
}

/** @brief Parse a raw query string into the context's query_params hash map.
 *
 * Splits the query string on '&' and each key-value pair on '=', URL-decodes
 * both keys and values, and adds them to the request's query_params map.
 * Parameters without a '=' get an empty-string value.
 *
 * @param c            The request context.
 * @param query_string The raw query string (e.g., "foo=1&bar=baz"). The
 *                     leading '?' should NOT be included.
 * @note The query string is duplicated into arena memory before parsing,
 *       so the original string can be freed immediately after this call.
 *       This is called automatically during request finalization. */
void
csilk_parse_query(csilk_ctx_t* c, const char* query_string)
{
    if (!query_string || *query_string == '\0' || !c->arena) {
        return;
    }

    /* Allocate 3x worst-case room: each invalid '%' in any key/value token
     * expands 1 byte to 3 bytes, so a token's decoded form can reach 3 * its
     * length. Since every token is a substring of query_string, sizing the
     * whole buffer to 3 * qs_len + 1 guarantees the in-place decode of any
     * token never overflows the allocation. */
    size_t qs_len = strlen(query_string);
    char*  qs = csilk_arena_alloc(c->arena, qs_len * 3 + 1);
    if (!qs) {
        CSILK_LOG_E("Context: failed to allocate arena memory to parse query string: %s",
                    query_string);
        return;
    }
    memcpy(qs, query_string, qs_len + 1);

    parse_key_value_pairs(c, qs, &c->request.query_params);
}

/** @brief Parse the request body as application/x-www-form-urlencoded.
 *
 * Checks the Content-Type header for "application/x-www-form-urlencoded"
 * and, if matched, parses the request body into the form_params hash map.
 * Key-value parsing and URL-decoding follow the same logic as
 * csilk_parse_query().
 *
 * @param c The request context.
 * @note This function must be called explicitly by the handler; it is NOT
 *       invoked automatically. Typically called at the start of a handler
 *       that expects form data. */
void
csilk_parse_form_urlencoded(csilk_ctx_t* c)
{
    if (!c || !c->arena) {
        return;
    }
    size_t      body_len;
    const char* body = csilk_ctx_get_body(c, &body_len);
    if (!body || body_len == 0) {
        CSILK_LOG_D("Context: csilk_parse_form_urlencoded: empty request body");
        return;
    }

    const char* ct = csilk_ctx_get_header(c, "Content-Type");
    if (!ct) {
        CSILK_LOG_D("Context: csilk_parse_form_urlencoded: missing Content-Type");
        return;
    }
    if (strncmp(ct, "application/x-www-form-urlencoded", 33) != 0) {
        CSILK_LOG_D("Context: csilk_parse_form_urlencoded: Content-Type is not "
                    "application/x-www-form-urlencoded (got '%s')",
                    ct);
        return;
    }
    /* Verify the Content-Type ends cleanly — reject values that happen
     * to share the same 33-character prefix (e.g., "...-charset"). */
    {
        char sep = ct[33];
        if (sep != ';' && sep != '\0' && !isspace((unsigned char)sep)) {
            CSILK_LOG_D("Context: csilk_parse_form_urlencoded: suspicious Content-Type "
                        "prefix match (got '%s')",
                        ct);
            return;
        }
    }

    /* Allocate 3x worst-case room so the in-place decode of any key/value
     * token cannot overflow (invalid '%' expands 1 byte to 3 bytes). */
    char* qs = csilk_arena_alloc(c->arena, body_len * 3 + 1);
    if (!qs) {
        CSILK_LOG_E("Context: failed to allocate arena memory to parse form urlencoded "
                    "request body");
        return;
    }
    memcpy(qs, body, body_len);
    qs[body_len] = '\0';

    parse_key_value_pairs(c, qs, &c->request.form_params);
}

/** @brief Get a form urlencoded field value by key.
 *
 * Looks up the given key in the request's form_params hash map, populated
 * by a prior call to csilk_parse_form_urlencoded().
 *
 * @param c   The request context.
 * @param key Field name to look up.
 * @return The URL-decoded field value, or NULL if not found.
 * @note The returned pointer lives in arena memory. */
const char*
csilk_ctx_get_form_field(csilk_ctx_t* c, const char* key)
{
    if (!c || !key) {
        return NULL;
    }
    return map_kv_get(&c->request.form_params, key);
}
