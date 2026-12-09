/**
 * @file example_hello.c
 * @brief Minimal "Hello World" server using the csilk low-level API.
 *
 * This is the recommended starting point for new csilk applications.
 * It demonstrates:
 *   1. Creating a router (csilk_router_new)
 *   2. Registering a route (csilk_router_add)
 *   3. Creating and running a server (csilk_server_new / csilk_server_run)
 *   4. Cleaning up resources (csilk_server_free)
 *
 * Build:
 *   cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
 *   cmake --build build -j$(nproc)
 *   ./build/examples/basic/example_hello
 *
 * Then in another terminal:
 *   curl http://localhost:8080/hello
 *
 * @copyright MIT License
 */

#include <stdio.h>
#include "csilk/csilk.h"

/** Handler for GET /hello — returns a plain-text response. */
static void
hello_handler(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "Hello, csilk!");
}

int
main(void)
{
    /* 1. Create an empty router. */
    csilk_router_t* router = csilk_router_new();
    if (!router) {
        fprintf(stderr, "Failed to create router\n");
        return 1;
    }

    /* 2. Register GET /hello -> hello_handler.
     *    The handler array is terminated with NULL. csilk_router_add
     *    returns 0 on success, negative on failure. */
    if (csilk_router_add(router, "GET", "/hello", (csilk_handler_t[]){hello_handler, NULL}, 1) <
        0) {
        fprintf(stderr, "Failed to register route /hello\n");
        csilk_router_free(router);
        return 1;
    }

    /* 3. Create a server that takes ownership of the router.
     *    csilk_server_free() will also free the router. */
    csilk_server_t* server = csilk_server_new(router);
    if (!server) {
        fprintf(stderr, "Failed to create server\n");
        csilk_router_free(router);
        return 1;
    }

    /* 4. Block on the event loop, listening on port 8080.
     *    Returns when csilk_server_stop() is called or on fatal error. */
    printf("csilk server listening on http://localhost:8080/hello\n");
    fflush(stdout);

    int rc = csilk_server_run(server, 8080);

    /* 5. Release all resources. */
    csilk_server_free(server);
    return rc;
}
