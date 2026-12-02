/**
 * @file reflect_unmarshal.c
 * @brief JSON unmarshalling (JSON -> struct) implementation.
 *
 * Split from reflect.c.  Contains deserialize_scalar, cjson_to_struct_internal,
 * and csilk_json_unmarshal.
 *
 * @copyright MIT License
 */

#include "reflect_internal.h"
#include "csilk/core/primitives/arena.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Forward declaration — cjson_to_struct_internal is mutually recursive with
 * deserialize_scalar (nested struct fields trigger recursion). A depth
 * argument bounds the recursion so a cyclic registered type plus a deeply
 * nested JSON document cannot overflow the stack. */
static void cjson_to_struct_internal(const csilk_json_t*       obj,
                                     void*                     struct_ptr,
                                     const csilk_field_desc_t* descs,
                                     size_t                    field_count,
                                     const char* const*        allowed_fields,
                                     size_t                    allowed_count,
                                     bool                      use_allowlist,
                                     int                       depth);

static void
deserialize_scalar(const csilk_json_t* item, void* addr, const csilk_field_desc_t* desc, int depth);

/** @brief Internal: deserialize a cJSON value into a single struct field.
 *
 * Maps cJSON types back to C primitives based on the field descriptor.
 * For CSILK_TYPE_STRING, handles both fixed-size buffers (strncpy) and
 * pointer fields (malloc + copy). For CSILK_TYPE_STRUCT, recursively
 * calls cjson_to_struct_internal(). Null JSON values or missing items
 * cause the field to be skipped (left at its current value).
 *
 * @param item Source cJSON node (may be NULL or Null).
 * @param addr Memory address of the target field.
 * @param desc Field descriptor with type, size, and pointer flag.
 * @note For pointer string fields, any existing allocation is freed before
 *       the new value is assigned. */
static void
deserialize_scalar(const csilk_json_t* item, void* addr, const csilk_field_desc_t* desc, int depth)
{
    /* Bound recursion: a cyclic registered type plus a deeply nested JSON
     * document would otherwise recurse until the stack overflows. 32 levels
     * matches the cap used by csilk_struct_free_reflect. */
    if (depth >= 32) {
        return;
    }
    /*
   * Skip null/missing JSON values — the field retains whatever it currently
   * holds (typically zero-initialized from calloc).
   *
   * Type coercion from cJSON to C primitives:
   *   - Integer types (int8-uint32): read from csilk_json_int_value(item).
   *   - Int64/uint64/float/double: read from csilk_json_number_value(item) to capture
   *     full numeric range (accepts potential precision loss for i64).
   *   - Bool: csilk_json_is_true() handles both True and False.
   *   - String, pointer mode (desc->is_pointer): free existing allocation
   *     before malloc + memcpy of new value (avoids leaks on re-parse).
   *   - String, buffer mode: snprintf with desc->size limit + automatic
   *     null-termination (prevents buffer overrun).
   *   - Nested struct: if pointer field and nil, auto-allocate with
   *     calloc(1, desc->size), then recurse via cjson_to_struct_internal().
   */
    if (!item || csilk_json_is_null(item)) {
        return;
    }

    switch (desc->type) {
    case CSILK_TYPE_INT8:
        *(int8_t*)addr = (int8_t)csilk_json_int_value(item);
        break;
    case CSILK_TYPE_UINT8:
        *(uint8_t*)addr = (uint8_t)csilk_json_int_value(item);
        break;
    case CSILK_TYPE_INT16:
        *(int16_t*)addr = (int16_t)csilk_json_int_value(item);
        break;
    case CSILK_TYPE_UINT16:
        *(uint16_t*)addr = (uint16_t)csilk_json_int_value(item);
        break;
    case CSILK_TYPE_INT32:
        *(int32_t*)addr = (int32_t)csilk_json_int_value(item);
        break;
    case CSILK_TYPE_UINT32:
        *(uint32_t*)addr = (uint32_t)csilk_json_int_value(item);
        break;
    case CSILK_TYPE_INT64:
        *(int64_t*)addr = csilk_json_int_value(item);
        break;
    case CSILK_TYPE_UINT64:
        *(uint64_t*)addr = csilk_json_uint_value(item);
        break;
    case CSILK_TYPE_FLOAT:
        *(float*)addr = (float)csilk_json_number_value(item);
        break;
    case CSILK_TYPE_DOUBLE:
        *(double*)addr = csilk_json_number_value(item);
        break;
    case CSILK_TYPE_BOOL:
        *(bool*)addr = csilk_json_is_true(item);
        break;
    case CSILK_TYPE_STRING:
        if (csilk_json_is_string(item) && csilk_json_string_value(item)) {
            if (desc->is_pointer) {
                char** ptr = (char**)addr;
                if (*ptr) {
                    free(*ptr);
                }
                size_t len = strlen(csilk_json_string_value(item)) + 1;
                *ptr = (char*)malloc(len);
                if (*ptr) {
                    memcpy(*ptr, csilk_json_string_value(item), len);
                }
            } else {
                snprintf((char*)addr, desc->size, "%s", csilk_json_string_value(item));
            }
        }
        break;
    case CSILK_TYPE_STRUCT:
        if (csilk_json_is_object(item)) {
            void* struct_addr = addr;
            if (desc->is_pointer) {
                void** ptr = (void**)addr;
                if (!*ptr) {
                    *ptr = calloc(1, desc->size);
                }
                struct_addr = *ptr;
            }
            if (struct_addr) {
                const csilk_reflect_entry_t* entry = csilk_reflect_find(desc->nested_type_name);
                if (entry) {
                    cjson_to_struct_internal(
                        item, struct_addr, entry->fields, entry->count, NULL, 0, false, depth + 1);
                }
            }
        }
        break;
    }
}

/** @brief Internal: walk a cJSON object and populate a struct's fields.
 *
 * For each field descriptor, looks up the matching JSON key in the cJSON
 * object (case-sensitive using cJSON_GetObjectItemCaseSensitive).
 * Array fields limit iteration to min(json_array_size, array_length).
 * Non-matching keys are silently ignored.
 *
 * @param obj         Source cJSON object.
 * @param struct_ptr  Pointer to the target struct.
 * @param descs       Array of field descriptors.
 * @param field_count Number of field descriptors. */
static bool
field_is_allowed(const char* key, const char* const* allowed_fields, size_t allowed_count)
{
    if (!key || !allowed_fields) {
        return false;
    }
    for (size_t i = 0; i < allowed_count; i++) {
        if (allowed_fields[i] && strcmp(allowed_fields[i], key) == 0) {
            return true;
        }
    }
    return false;
}

static void
cjson_to_struct_internal(const csilk_json_t*       obj,
                         void*                     struct_ptr,
                         const csilk_field_desc_t* descs,
                         size_t                    field_count,
                         const char* const*        allowed_fields,
                         size_t                    allowed_count,
                         bool                      use_allowlist,
                         int                       depth)
{
    if (depth >= 32) {
        return;
    }
    for (size_t i = 0; i < field_count; i++) {
        if (use_allowlist && !field_is_allowed(descs[i].json_key, allowed_fields, allowed_count)) {
            continue;
        }
        csilk_json_t* item = csilk_json_get(obj, descs[i].json_key);
        if (!item) {
            continue;
        }

        char* field_addr = (char*)struct_ptr + descs[i].offset;

        if (descs[i].array_length > 0) {
            if (!csilk_json_is_array(item)) {
                continue;
            }
            size_t arr_size = csilk_json_array_size(item);
            size_t limit = (arr_size < descs[i].array_length) ? arr_size : descs[i].array_length;

            for (size_t j = 0; j < limit; j++) {
                char* item_addr = field_addr + (j * descs[i].size);
                deserialize_scalar(csilk_json_array_get(item, j), item_addr, &descs[i], depth + 1);
            }
        } else {
            deserialize_scalar(item, field_addr, &descs[i], depth + 1);
        }
    }
}

static int
unmarshal_impl(const char*        type_name,
               const char*        json_str,
               void*              ptr,
               const char* const* allowed_fields,
               size_t             allowed_count,
               bool               use_allowlist)
{
    if (!type_name || !json_str || !ptr) {
        return 0;
    }

    csilk_field_desc_t basic_desc;
    if (get_basic_type(type_name, &basic_desc)) {
        if (use_allowlist && allowed_count == 0) {
            return 1;
        }
        csilk_json_t* root = csilk_json_parse(json_str);
        if (!root) {
            return 0;
        }
        deserialize_scalar(root, ptr, &basic_desc, 0);
        csilk_json_free(root);
        return 1;
    }

    const csilk_reflect_entry_t* entry = csilk_reflect_find(type_name);
    if (!entry) {
        return 0;
    }

    csilk_json_t* root = csilk_json_parse(json_str);
    if (!root) {
        return 0;
    }

    cjson_to_struct_internal(
        root, ptr, entry->fields, entry->count, allowed_fields, allowed_count, use_allowlist, 0);
    csilk_json_free(root);
    return 1;
}

int
csilk_json_unmarshal(const char* type_name, const char* json_str, void* ptr)
{
    return unmarshal_impl(type_name, json_str, ptr, NULL, 0, false);
}

int
csilk_json_unmarshal_allowlisted(const char*        type_name,
                                 const char*        json_str,
                                 void*              ptr,
                                 const char* const* allowed_fields,
                                 size_t             allowed_count)
{
    return unmarshal_impl(type_name, json_str, ptr, allowed_fields, allowed_count, true);
}
