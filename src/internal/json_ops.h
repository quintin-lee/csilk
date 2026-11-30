#pragma once
/**
 * @file src/core/internal/json_ops.h
 * @brief Internal JSON object helpers shared across framework layers.
 */

#include <stdbool.h>

#include "csilk/core/json/json.h"
#include "csilk/core/types.h"

/**
 * @brief Insert or replace @p key in mutable JSON object @p obj with @p item.
 *
 * Unlike csilk_json_add_object() (which appends via yyjson_mut_obj_add and leaves
 * earlier duplicate keys intact), this removes any existing entry for @p key
 * before inserting @p item, transferring/re-binding @p item cleanly.
 */
CSILK_INTERNAL bool
_csilk_json_replace_object(csilk_json_t* obj, const char* key, csilk_json_t* item);
