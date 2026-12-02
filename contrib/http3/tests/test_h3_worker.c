#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/core/h3_spi.h"
#include "csilk/core/plugin_spi.h"
#include "csilk/csilk.h"
#include "csilk/protocols/h3.h"
#include "http3_internal.h"

static const csilk_h3_transport_spi_t*
_wtest_spi(void)
{
    return (const csilk_h3_transport_spi_t*)csilk_plugin_get_capability(CSILK_CAP_H3_TRANSPORT_SPI);
}

static void
test_worker_pool_h3_fields_and_reset(void)
{
    printf("Testing worker_pool_t HTTP/3 fields and hot-state reset...\n");

    csilk_server_t* server = csilk_server_new(NULL);
    assert(server != NULL);

    const csilk_h3_transport_spi_t* spi = _wtest_spi();
    assert(spi != NULL);

    /* Verify server H3 state fields exist */
    assert(csilk_h3_set_enabled(server, 4433) == 0);
    assert(spi->server_get_port(server) == 4433);
    assert(spi->server_get_ssl_ctx(server) == NULL);

    /* Setup a dummy worker pool */
    void* wp = spi->worker_pool_new_test(server, 0, NULL);
    assert(wp != NULL);
    assert(spi->worker_udp_active(wp) == 0);
    assert(spi->worker_get_h3_transport(wp) == NULL);

    /* Acquire client and attach dummy h3_conn */
    int   dummy_h3 = 42;
    void* client = spi->client_acquire(server, wp, &dummy_h3);
    assert(client != NULL);
    assert(spi->client_get_generation(client) >= 1);
    assert(spi->client_is_h3(client));
    assert(spi->client_get_h3_conn(client) == &dummy_h3);

    /* Release to pool; hot reset must clear h3_conn and protocol */
    spi->client_release(server, wp, client);
    assert(spi->client_get_h3_conn(client) == NULL);
    assert(!spi->client_is_h3(client));

    /* Re-acquire client from pool */
    void* recycled = spi->client_acquire(server, wp, NULL);
    assert(recycled == client);
    assert(spi->client_get_h3_conn(recycled) == NULL);

    spi->client_release(server, wp, recycled);
    spi->worker_pool_free_test(wp);
    csilk_server_free(server);

    printf("test_worker_pool_h3_fields_and_reset: PASS\n");
}

#ifdef CSILK_HAS_NGTCP2
static void
test_h3_conn_pool_lifecycle(void)
{
    printf("Testing HTTP/3 connection pool integration and generation tracking...\n");

    csilk_server_t* server = csilk_server_new(NULL);
    assert(server != NULL);

    const csilk_h3_transport_spi_t* spi = _wtest_spi();
    assert(spi != NULL);
    void* wp = spi->worker_pool_new_test(server, 0, NULL);
    assert(wp != NULL);
    spi->worker_set_current_pool(wp);

    csilk_h3_transport_t t;
    memset(&t, 0, sizeof(t));
    t.server = server;
    t.wp = wp;

    ngtcp2_cid dcid;
    dcid.datalen = 8;
    memcpy(dcid.data, "12345678", 8);

    struct sockaddr_in remote;
    memset(&remote, 0, sizeof(remote));
    remote.sin_family = AF_INET;
    remote.sin_port = htons(12345);

    /* 1. Allocate a new HTTP/3 connection under worker pool */
    struct csilk_h3_conn_s* conn =
        _h3_new_conn(&t, &dcid, (struct sockaddr*)&remote, sizeof(remote));
    assert(conn != NULL);
    assert(conn->client != NULL);

    void* cl = conn->client;
    assert(spi->client_is_h3(cl));
    assert(spi->client_get_wp(cl) == wp);
    assert(spi->client_get_server(cl) == server);
    assert(spi->client_get_h3_conn(cl) == conn);
    assert(spi->client_get_generation(cl) >= 1);
    assert(spi->worker_pool_active_conns(wp) == 1);
    assert(spi->worker_pool_first_active_client(wp) == cl);

    /* 2. Free connection: must set CLOSING, unlink from active, and return to pool */
    _h3_del_conn(&t, conn);
    assert(spi->worker_pool_active_conns(wp) == 0);
    assert(spi->worker_pool_first_active_client(wp) == NULL);
    assert(spi->worker_pool_cached_clients(wp) == 1);

    spi->worker_set_current_pool(NULL);
    spi->worker_pool_free_test(wp);
    csilk_server_free(server);

    printf("test_h3_conn_pool_lifecycle: PASS\n");
}

static void
test_h3_multi_worker_udp_reuseport(void)
{
    printf("Testing HTTP/3 multi-worker SO_REUSEPORT binding & teardown...\n");

    csilk_server_t* server = csilk_server_new(NULL);
    assert(server != NULL);
    assert(csilk_h3_set_enabled(server, 24433) == 0);

    const csilk_h3_transport_spi_t* spi = _wtest_spi();
    assert(spi != NULL);
    csilk_h3_worker_init_fn worker_init = spi->server_get_worker_init(server);
    csilk_h3_worker_stop_fn worker_stop = spi->server_get_worker_stop(server);
    assert(worker_init != NULL);
    assert(worker_stop != NULL);

    csilk_io_loop_t loop0;
    csilk_io_loop_init(&loop0);
    csilk_io_loop_t loop1;
    csilk_io_loop_init(&loop1);

    void* wp0 = spi->worker_pool_new_test(server, 0, &loop0);
    void* wp1 = spi->worker_pool_new_test(server, 1, &loop1);
    assert(wp0 != NULL && wp1 != NULL);

    /* Bind worker 0 */
    int r0 = worker_init(server, wp0, &loop0);
    assert(r0 == 0);
    assert(spi->worker_udp_active(wp0) == 1);
    assert(spi->worker_get_h3_transport(wp0) != NULL);

    /* Bind worker 1 to the same port using SO_REUSEPORT */
    int r1 = worker_init(server, wp1, &loop1);
    assert(r1 == 0);
    assert(spi->worker_udp_active(wp1) == 1);
    assert(spi->worker_get_h3_transport(wp1) != NULL);

    /* Stop both workers */
    worker_stop(wp0);
    assert(spi->worker_udp_active(wp0) == 0);
    assert(spi->worker_get_h3_transport(wp0) == NULL);

    worker_stop(wp1);
    assert(spi->worker_udp_active(wp1) == 0);
    assert(spi->worker_get_h3_transport(wp1) == NULL);

    for (int i = 0; i < 10 && csilk_io_loop_alive(&loop0); i++) {
        csilk_io_run(&loop0, CSILK_IO_RUN_NOWAIT);
    }
    csilk_io_loop_close(&loop0);
    for (int i = 0; i < 10 && csilk_io_loop_alive(&loop1); i++) {
        csilk_io_run(&loop1, CSILK_IO_RUN_NOWAIT);
    }
    csilk_io_loop_close(&loop1);

    spi->worker_pool_free_test(wp0);
    spi->worker_pool_free_test(wp1);
    csilk_server_free(server);
    printf("test_h3_multi_worker_udp_reuseport: PASS\n");
}

static void
test_h3_shutdown_drain_active_clients(void)
{
    printf("Testing HTTP/3 graceful shutdown active client draining...\n");

    csilk_server_t* server = csilk_server_new(NULL);
    assert(server != NULL);
    assert(csilk_h3_set_enabled(server, 24434) == 0);

    const csilk_h3_transport_spi_t* spi = _wtest_spi();
    assert(spi != NULL);
    csilk_h3_worker_init_fn worker_init = spi->server_get_worker_init(server);
    csilk_h3_worker_stop_fn worker_stop = spi->server_get_worker_stop(server);
    assert(worker_init != NULL);
    assert(worker_stop != NULL);

    csilk_io_loop_t loop;
    csilk_io_loop_init(&loop);

    void* wp = spi->worker_pool_new_test(server, 0, &loop);
    assert(wp != NULL);
    spi->worker_set_current_pool(wp);

    int r = worker_init(server, wp, &loop);
    assert(r == 0);

    ngtcp2_cid dcid;
    dcid.datalen = 8;
    memcpy(dcid.data, "87654321", 8);

    struct sockaddr_in remote;
    memset(&remote, 0, sizeof(remote));
    remote.sin_family = AF_INET;
    remote.sin_port = htons(54321);

    /* Allocate an H3 connection */
    struct csilk_h3_conn_s* conn = _h3_new_conn((csilk_h3_transport_t*)spi->worker_get_h3_transport(wp),
                                                &dcid,
                                                (struct sockaddr*)&remote,
                                                sizeof(remote));
    assert(conn != NULL);
    void* cl = spi->worker_pool_first_active_client(wp);
    assert(cl != NULL);
    assert(spi->client_is_h3(cl));

    /* Simulate shutdown closing active clients via csilk_h3_conn_close */
    csilk_h3_conn_close(cl);
    assert(spi->worker_pool_first_active_client(wp) == NULL);
    assert(spi->worker_pool_cached_clients(wp) == 1);

    worker_stop(wp);
    for (int i = 0; i < 10 && csilk_io_loop_alive(&loop); i++) {
        csilk_io_run(&loop, CSILK_IO_RUN_NOWAIT);
    }
    csilk_io_loop_close(&loop);

    spi->worker_set_current_pool(NULL);
    spi->worker_pool_free_test(wp);
    csilk_server_free(server);

    printf("test_h3_shutdown_drain_active_clients: PASS\n");
}
#endif

int
main(void)
{
    test_worker_pool_h3_fields_and_reset();
#ifdef CSILK_HAS_NGTCP2
    test_h3_conn_pool_lifecycle();
    test_h3_multi_worker_udp_reuseport();
    test_h3_shutdown_drain_active_clients();
#endif
    printf("All HTTP/3 worker pool infrastructure tests passed!\n");
    return 0;
}
