#pragma once
/**
 * @file openapi.h
 * @brief OpenAPI 3.0 specification generator and Swagger UI serving (T2 module `csilk_openapi`).
 *
 * Built when CSILK_ENABLE_OPENAPI=ON (default with CSILK_BUILD_STABLE=ON);
 * guarded by CSILK_HAS_OPENAPI in the umbrella header csilk/csilk.h.
 * Link against csilk::openapi.
 *
 * @copyright MIT License
 */

#include "csilk/core/types.h"
#include "csilk/core/json/json.h"
#include "csilk/core/ctx/context.h"
#include "csilk/core/router.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Generate an OpenAPI 3.0 specification JSON from the router.
 *
 * Traverses all registered routes and uses the reflection system to build
 * JSON schemas for request bodies and responses.  Produces a complete
 * OpenAPI document suitable for use with Swagger UI, Redoc, etc.
 *
 * @param router      The router instance.
 * @param title       API title for the OpenAPI info block.
 * @param version     API version for the OpenAPI info block.
 * @param description API description (optional — pass NULL to omit).
 * @return A JSON object representing the full OpenAPI spec.  Caller must
 *         free with csilk_json_free.
 */
csilk_json_t* csilk_generate_openapi_json(csilk_router_t* router,
                                          const char*     title,
                                          const char*     version,
                                          const char*     description);

/**
 * @brief Serve the OpenAPI JSON specification as the response.
 *
 * Intended to be called from within a handler to expose the API spec.
 *
 * @code
 * void openapi_handler(csilk_ctx_t* c) {
 *     csilk_serve_openapi(c, router, "My API", "1.0.0", "API Description");
 * }
 * @endcode
 *
 * @param c           The request context.
 * @param r           The router instance whose routes will be documented.
 * @param title       API title.
 * @param version     API version.
 * @param description API description (optional, pass NULL to omit).
 */
void csilk_serve_openapi(csilk_ctx_t*    c,
                         csilk_router_t* r,
                         const char*     title,
                         const char*     version,
                         const char*     description);

/**
 * @brief Serve the embedded Swagger UI page with a custom OpenAPI spec URL.
 *
 * @param c        The request context.
 * @param spec_url URL of the OpenAPI spec (e.g. "/openapi.json"). Pass NULL for default.
 */
void csilk_serve_swagger_ui_ext(csilk_ctx_t* c, const char* spec_url);

/**
 * @brief Serve the embedded Swagger UI page.
 *
 * The UI loads the OpenAPI spec from /openapi.json (the client fetches it
 * separately).  Register a handler for GET /openapi.json that calls
 * csilk_serve_openapi.
 *
 * @code
 * void docs_handler(csilk_ctx_t* c) {
 *     csilk_serve_swagger_ui(c);
 * }
 * @endcode
 *
 * @param c  The request context.
 */
void csilk_serve_swagger_ui(csilk_ctx_t* c);

#ifdef __cplusplus
}
#endif
