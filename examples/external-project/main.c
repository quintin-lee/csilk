/**
 * @file main.c
 * @brief Minimal application linking against an installed csilk library.
 *
 * This file is intended to be copied into your own project as a starting
 * point for integrating csilk as an external dependency.
 *
 * Build (from this directory):
 *   cmake -B build -S .
 *   cmake --build build -j$(nproc)
 *   ./build/my_service
 *
 * Then:
 *   curl http://localhost:8080/ping
 *
 * @copyright MIT License
 */

#include <stdio.h>

#include "csilk/csilk.h"

/** Handler for GET /ping. */
static void
ping_handler(csilk_ctx_t* c)
{
    csilk_string(c, CSILK_STATUS_OK, "pong");
}

int
main(void)
{
    csilk_router_t* router = csilk_router_new();
    if (!router) {
        fprintf(stderr, "Failed to create router\n");
        return 1;
    }

    if (csilk_router_add(router, "GET", "/ping", (csilk_handler_t[]){ping_handler, NULL}, 1) < 0) {
        fprintf(stderr, "Failed to register route /ping\n");
        csilk_router_free(router);
        return 1;
    }

    csilk_server_t* server = csilk_server_new(router);
    if (!server) {
        fprintf(stderr, "Failed to create server\n");
        csilk_router_free(router);
        return 1;
    }

    printf("my_service listening on http://localhost:8080/ping\n");
    fflush(stdout);

    int rc = csilk_server_run(server, 8080);

    csilk_server_free(server);
    return rc;
}
