#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../test_compat.h"

#include "csilk/csilk.h"

void
test_mq_wal_write()
{
    printf("Testing MQ WAL Write...\n");
    const char* wal_path = "test_publish.wal";
    csilk_unlink(wal_path);

    csilk_router_t* router = csilk_router_new();
    csilk_server_t* server = csilk_server_new(router);
    csilk_mq_t*     mq = csilk_server_get_mq(server);

    int rc = csilk_mq_set_persistence(mq, wal_path);
    assert(rc == 0);

    const char* topic = "test.topic";
    const char* payload = "hello wal";
    size_t      payload_len = strlen(payload);

    rc = csilk_mq_publish(mq, topic, payload, payload_len);
    assert(rc == 0);

    /* Verify WAL file content */
    extern int _mq_wal_flush(void);
    assert(_mq_wal_flush() == 0);

    int fd = csilk_open_fd(wal_path, O_RDONLY | CSILK_O_BINARY, 0);
    assert(fd >= 0);

    uint32_t tlen = 0, plen = 0, checksum = 0;
    assert(csilk_read_fd(fd, &tlen, 4) == 4);
    assert(tlen == (uint32_t)strlen(topic));

    char* tbuf = malloc(tlen + 1);
    assert((size_t)csilk_read_fd(fd, tbuf, tlen) == tlen);
    tbuf[tlen] = '\0';
    assert(strcmp(tbuf, topic) == 0);

    assert(csilk_read_fd(fd, &plen, 4) == 4);
    assert(plen == (uint32_t)payload_len);

    char* pbuf = malloc(plen + 1);
    assert((size_t)csilk_read_fd(fd, pbuf, plen) == plen);
    pbuf[plen] = '\0';
    assert(strcmp(pbuf, payload) == 0);

    assert(read(fd, &checksum, 4) == 4);

    /* Verify checksum */
    extern uint32_t mq_wal_checksum(
        const char* topic, uint32_t topic_len, const void* payload, uint32_t payload_len);
    uint32_t expected_checksum = mq_wal_checksum(topic, tlen, payload, plen);
    assert(checksum == expected_checksum);

    csilk_close_fd(fd);
    free(tbuf);
    free(pbuf);

    csilk_server_free(server);
    csilk_router_free(router);
    csilk_unlink(wal_path);
    printf("test_mq_wal_write: PASS\n");
}

int
main()
{
    test_mq_wal_write();
    return 0;
}
