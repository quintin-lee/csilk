#pragma once
/**
 * @file module_spi.h
 * @brief Minimal opaque-handle SPI for optional domain modules.
 *
 * Exposes per-server extension slots, teardown registration, event-loop
 * access, and async client dispatch helpers without leaking core struct
 * layouts (csilk_server_s, csilk_client_s, csilk_ctx_s) or third-party
 * protocol headers (<llhttp.h>, <nghttp2/nghttp2.h>).
 *
 * @copyright MIT License
 */

#include <stddef.h>

#include "csilk/core/ctx/context.h"
#include "csilk/core/server/server.h"
#include "csilk/core/sys_io.h"
#include "csilk/core/types.h"

#ifndef CSILK_CLIENT_T_DEFINED
#define CSILK_CLIENT_T_DEFINED
typedef struct csilk_client_s csilk_client_t;
#endif

#ifndef CSILK_SERVER_EXT_TYPES_DEFINED
#define CSILK_SERVER_EXT_TYPES_DEFINED
typedef void (*csilk_server_teardown_fn)(csilk_server_t* server);
typedef void* (*csilk_server_ext_create_fn)(void* arg);
#endif

/* --- Per-server extension slots & lifecycle (csilk_http) --- */
CSILK_INTERNAL void             _csilk_server_register_teardown(csilk_server_t*          server,
                                                                csilk_server_teardown_fn cb);
CSILK_INTERNAL void*            _csilk_server_get_ext(csilk_server_t* server, const char* key);
CSILK_INTERNAL int              _csilk_server_set_ext(csilk_server_t*          server,
                                                      const char*              key,
                                                      void*                    value,
                                                      csilk_server_teardown_fn teardown);
CSILK_INTERNAL void*            _csilk_server_ensure_ext(csilk_server_t*            server,
                                                         const char*                key,
                                                         csilk_server_ext_create_fn create_fn,
                                                         void*                      create_arg,
                                                         csilk_server_teardown_fn   teardown);
CSILK_INTERNAL csilk_io_loop_t* _csilk_server_get_loop(csilk_server_t* server);
CSILK_INTERNAL void             _csilk_server_drain_loop(csilk_io_loop_t* loop);

/* --- Worker event loop (csilk_runtime) --- */
CSILK_INTERNAL csilk_io_loop_t* _csilk_worker_get_current_loop(void);

/* --- Async client lifetime & dispatch (csilk_http) --- */
CSILK_INTERNAL void* _csilk_get_internal_client(csilk_ctx_t* c);
CSILK_INTERNAL int   _csilk_client_ref(csilk_client_t* client);
CSILK_INTERNAL int   _csilk_client_unref(csilk_client_t* client);
CSILK_INTERNAL int   _csilk_dispatch_try(csilk_ctx_t* c, void (*cb)(void* arg), void* arg);
CSILK_INTERNAL void  _csilk_send_response(csilk_ctx_t* c);
CSILK_INTERNAL int   _csilk_server_sse_send(csilk_ctx_t* c, const char* event, const char* data);

/* --- Context accessors (csilk_http) --- */
CSILK_INTERNAL csilk_storage_driver_t* _csilk_ctx_get_storage_driver(csilk_ctx_t* c);
