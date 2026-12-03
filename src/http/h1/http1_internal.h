#pragma once
/**
 * @file http1_internal.h
 * @brief Private HTTP/1.1 llhttp parser helpers and callback declarations.
 *
 * Keeps <llhttp.h> strictly inside the csilk_http layer so csilk_runtime
 * and src/internal/srv_internal.h remain protocol-agnostic.
 * @copyright MIT License
 */

#include <llhttp.h>
#include <stddef.h>
#include "internal/srv_internal.h"

static_assert(sizeof(llhttp_t) <= sizeof(((csilk_client_t*)0)->h1_parser_storage),
              "csilk_client_t.h1_parser_storage too small for llhttp_t");
static_assert(alignof(llhttp_t) <= alignof(max_align_t), "llhttp_t alignment exceeds max_align_t");
static_assert(sizeof(llhttp_settings_t) <= sizeof(((csilk_server_t*)0)->h1_settings_storage),
              "csilk_server_t.h1_settings_storage too small for llhttp_settings_t");
static_assert(alignof(llhttp_settings_t) <= alignof(max_align_t),
              "llhttp_settings_t alignment exceeds max_align_t");

static inline llhttp_t*
_csilk_client_parser(csilk_client_t* client)
{
    return (llhttp_t*)(void*)client->h1_parser_storage;
}

static inline llhttp_settings_t*
_csilk_server_h1_settings(csilk_server_t* server)
{
    return (llhttp_settings_t*)(void*)server->h1_settings_storage;
}

/* llhttp parser callbacks (implemented in src/http/h1/http1_parse.c) */
CSILK_INTERNAL int on_message_begin(llhttp_t* p);
CSILK_INTERNAL int on_url(llhttp_t* p, const char* at, size_t length);
CSILK_INTERNAL int on_header_field(llhttp_t* p, const char* at, size_t length);
CSILK_INTERNAL int on_header_field_complete(llhttp_t* p);
CSILK_INTERNAL int on_header_value(llhttp_t* p, const char* at, size_t length);
CSILK_INTERNAL int on_header_value_complete(llhttp_t* p);
CSILK_INTERNAL int on_headers_complete(llhttp_t* p);
CSILK_INTERNAL int on_body(llhttp_t* p, const char* at, size_t length);
CSILK_INTERNAL int on_message_complete(llhttp_t* p);

/* Pipelined-request tail handling (implemented in http1_pipeline.c) */
CSILK_INTERNAL int
_csilk_client_buffer_pipeline(csilk_client_t* client, const char* data, size_t len);
CSILK_INTERNAL void _csilk_client_drain_pipeline(csilk_client_t* client);
