#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "csilk/csilk.h"
#include "csilk/test/test.h"
#include "internal/internal.h"

static int messages_received = 0;

static void
on_message(csilk_ctx_t* c, const uint8_t* payload, size_t len, int opcode)
{
    (void)c;
    printf("Received WS message: %s (opcode: %d, len: %zu)\n", (char*)payload, opcode, len);
    assert(strcmp((char*)payload, "hello") == 0);
    assert(opcode == 1);
    assert(len == 5);
    messages_received++;
}

static char   last_ws_payload[512];
static size_t last_ws_len = 0;
static int    last_ws_opcode = 0;

static void
on_any_message(csilk_ctx_t* c, const uint8_t* payload, size_t len, int opcode)
{
    (void)c;
    last_ws_opcode = opcode;
    last_ws_len = len;
    size_t copy_len = len < sizeof(last_ws_payload) - 1 ? len : sizeof(last_ws_payload) - 1;
    if (copy_len > 0 && payload) {
        memcpy(last_ws_payload, payload, copy_len);
    }
    last_ws_payload[copy_len] = '\0';
    messages_received++;
}

static void
test_handshake()
{
    printf("Testing WebSocket Handshake...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_ctx_set_request_header(ctx, "Sec-WebSocket-Key", "dGhlIHNhbXBsZSBub25jZQ==");

    csilk_ws_handshake(ctx);
    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_SWITCHING_PROTOCOLS);
    assert(csilk_is_websocket(ctx) == 1);

    assert(csilk_test_ctx_count_response_headers(
               ctx, "Sec-WebSocket-Accept", "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") == 1);
    assert(csilk_test_ctx_count_response_headers(ctx, "Upgrade", "websocket") == 1);

    csilk_test_ctx_free(ctx);
    printf("Handshake test passed!\n");
}

static void
test_handshake_missing_key()
{
    printf("Testing WebSocket Handshake missing key...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_ws_handshake(ctx);
    assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_BAD_REQUEST);
    csilk_test_ctx_free(ctx);
    printf("Handshake missing key test passed!\n");
}

static void
test_handshake_invalid_key_lengths(void)
{
    printf("Testing WebSocket Handshake invalid key lengths...\n");

    /* 1. Empty key */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_ctx_set_request_header(ctx, "Sec-WebSocket-Key", "");
        csilk_ws_handshake(ctx);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_BAD_REQUEST);
        assert(csilk_is_websocket(ctx) == 0);
        csilk_test_ctx_free(ctx);
    }

    /* 2. 129-byte key (just above WS_MAX_KEY_LEN=128) */
    {
        char key[130];
        memset(key, 'A', 129);
        key[129] = '\0';
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_ctx_set_request_header(ctx, "Sec-WebSocket-Key", key);
        csilk_ws_handshake(ctx);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_BAD_REQUEST);
        assert(csilk_is_websocket(ctx) == 0);
        csilk_test_ctx_free(ctx);
    }

    /* 3. 230-byte key (previously bypassed WS_MAX_KEY_LEN=255 and truncated WS_GUID) */
    {
        char key[231];
        memset(key, 'B', 230);
        key[230] = '\0';
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        csilk_ctx_set_request_header(ctx, "Sec-WebSocket-Key", key);
        csilk_ws_handshake(ctx);
        assert(csilk_ctx_get_status(ctx) == CSILK_STATUS_BAD_REQUEST);
        assert(csilk_is_websocket(ctx) == 0);
        csilk_test_ctx_free(ctx);
    }

    printf("Handshake invalid key lengths test passed!\n");
}

static void
test_parse_frame_basic()
{
    printf("Testing WebSocket frame parse basic...\n");

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_ctx_set_on_ws_message(ctx, on_message);
    uint8_t frame[] = {0x81, 0x85, 0x00, 0x00, 0x00, 0x00, 'h', 'e', 'l', 'l', 'o'};
    csilk_ws_parse_frame(ctx, frame, sizeof(frame));
    assert(messages_received == 1);
    messages_received = 0;
    csilk_test_ctx_free(ctx);
    printf("Basic frame parse passed!\n");
}

static void
test_parse_frame_unmasked()
{
    printf("Testing WebSocket frame parse unmasked...\n");

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_ctx_set_on_ws_message(ctx, on_message);
    uint8_t frame[] = {0x81, 0x05, 'h', 'e', 'l', 'l', 'o'};
    csilk_ws_parse_frame(ctx, frame, sizeof(frame));
    assert(messages_received == 1);
    messages_received = 0;
    csilk_test_ctx_free(ctx);
    printf("Unmasked frame parse passed!\n");
}

static void
test_parse_frame_fragmented()
{
    printf("Testing WebSocket fragmented frame parse...\n");

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    messages_received = 0;
    csilk_ctx_set_on_ws_message(ctx, on_message);
    uint8_t frag1[] = {0x01, 0x83, 0x00, 0x00, 0x00, 0x00, 'h', 'e', 'l'};
    uint8_t frag2[] = {0x80, 0x82, 0x00, 0x00, 0x00, 0x00, 'l', 'o'};
    csilk_ws_parse_frame(ctx, frag1, sizeof(frag1));
    assert(messages_received == 0);
    csilk_ws_parse_frame(ctx, frag2, sizeof(frag2));
    assert(messages_received == 1);
    messages_received = 0;
    csilk_test_ctx_free(ctx);
    printf("Fragmented frame parse passed!\n");
}

static void
test_parse_frame_binary()
{
    printf("Testing WebSocket binary frame parse...\n");

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_ctx_set_on_ws_message(ctx, on_any_message);
    messages_received = 0;
    uint8_t frame[] = {0x82, 0x84, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04};
    csilk_ws_parse_frame(ctx, frame, sizeof(frame));
    assert(messages_received == 1);
    messages_received = 0;
    csilk_test_ctx_free(ctx);
    printf("Binary frame parse passed!\n");
}

static void
test_parse_frame_medium_payload()
{
    printf("Testing WebSocket frame parse medium payload (>125B)...\n");
    size_t   payload_len = 200;
    size_t   frame_len = 2 + 2 + 4 + payload_len;
    uint8_t* frame = calloc(1, frame_len);
    assert(frame != nullptr);

    frame[0] = 0x81;
    frame[1] = 0xFE; // masked, 126 extended
    frame[2] = (uint8_t)((payload_len >> 8) & 0xFF);
    frame[3] = (uint8_t)(payload_len & 0xFF);

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    messages_received = 0;
    csilk_ctx_set_on_ws_message(ctx, on_any_message);
    csilk_ws_parse_frame(ctx, frame, frame_len);
    assert(messages_received == 1);
    messages_received = 0;
    csilk_test_ctx_free(ctx);
    free(frame);
    printf("Medium payload parse passed!\n");
}

static void
test_parse_frame_ping_pong_close()
{
    printf("Testing WebSocket ping/pong/close frames...\n");

    uint8_t      ping[] = {0x89, 0x00};
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_ctx_set_on_ws_message(ctx, nullptr);
    csilk_ws_parse_frame(ctx, ping, sizeof(ping));

    uint8_t pong[] = {0x8A, 0x00};
    csilk_ws_parse_frame(ctx, pong, sizeof(pong));

    uint8_t close[] = {0x88, 0x00};
    csilk_ws_parse_frame(ctx, close, sizeof(close));

    csilk_test_ctx_free(ctx);
    printf("Ping/pong/close frames parse passed!\n");
}

static void
test_parse_frame_truncated()
{
    printf("Testing WebSocket truncated frames...\n");

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    uint8_t      short_frame[] = {0x81};
    csilk_ws_parse_frame(ctx, short_frame, sizeof(short_frame));

    uint8_t partial_frame[] = {0x81, 0x85, 0x00};
    csilk_ws_parse_frame(ctx, partial_frame, sizeof(partial_frame));

    csilk_test_ctx_free(ctx);
    printf("Truncated frame parse passed!\n");
}

static void
test_parse_frame_len126_truncated()
{
    printf("Testing WebSocket 16-bit extended length truncated header...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    messages_received = 0;
    csilk_ctx_set_on_ws_message(ctx, on_any_message);
    /* byte1 == 126 requests a 2-byte extended length, but only the 2-byte base
     * header is present: nread < 4 -> early return (websocket.c:383). */
    uint8_t f[] = {0x81, 126};
    csilk_ws_parse_frame(ctx, f, sizeof(f));
    assert(messages_received == 0);
    csilk_test_ctx_free(ctx);
    printf("len126-truncated passed!\n");
}

static void
test_parse_frame_len127_truncated()
{
    printf("Testing WebSocket 64-bit extended length truncated header...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    messages_received = 0;
    csilk_ctx_set_on_ws_message(ctx, on_any_message);
    /* byte1 == 127 requests an 8-byte extended length, but fewer than 10 header
     * bytes are present: nread < 10 -> early return (websocket.c:389). */
    uint8_t f[3] = {0x81, 127, 0x00};
    csilk_ws_parse_frame(ctx, f, sizeof(f));
    assert(messages_received == 0);
    csilk_test_ctx_free(ctx);
    printf("len127-truncated passed!\n");
}

static void
test_parse_frame_oversized()
{
    printf("Testing WebSocket oversized frame (>64MB) rejected...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    messages_received = 0;
    csilk_ctx_set_on_ws_message(ctx, on_any_message);
    /* 64-bit extended length claiming 1<<30 bytes (2^30 > 64 MiB limit). The size
     * guard fires before any payload is required, so the 10-byte header alone
     * exercises the reject path (websocket.c:409-412). */
    uint8_t f[10] = {0x81, 127, 0x40, 0, 0, 0, 0, 0, 0, 0};
    csilk_ws_parse_frame(ctx, f, sizeof(f));
    assert(messages_received == 0);
    csilk_test_ctx_free(ctx);
    printf("oversized passed!\n");
}

static void
test_parse_frame_len16bit()
{
    printf("Testing WebSocket 16-bit extended length complete frame...\n");
    size_t   payload_len = 300;
    size_t   frame_len = 2 + 2 + payload_len;
    uint8_t* frame = calloc(1, frame_len);
    assert(frame != nullptr);
    frame[0] = 0x81;
    frame[1] = 126; /* unmasked, 16-bit extended length */
    frame[2] = (uint8_t)((payload_len >> 8) & 0xFF);
    frame[3] = (uint8_t)(payload_len & 0xFF);

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    messages_received = 0;
    csilk_ctx_set_on_ws_message(ctx, on_any_message);
    csilk_ws_parse_frame(ctx, frame, frame_len);
    assert(messages_received == 1);
    messages_received = 0;
    csilk_test_ctx_free(ctx);
    free(frame);
    printf("len16bit passed!\n");
}

static void
test_parse_frame_len64bit()
{
    printf("Testing WebSocket 64-bit extended length complete frame...\n");
    size_t   payload_len = 70000;
    size_t   frame_len = 2 + 8 + payload_len;
    uint8_t* frame = calloc(1, frame_len);
    assert(frame != nullptr);
    frame[0] = 0x81;
    frame[1] = 127; /* unmasked, 64-bit extended length */
    for (int i = 0; i < 8; i++) {
        frame[2 + i] = (uint8_t)((payload_len >> (56 - i * 8)) & 0xFF);
    }

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    messages_received = 0;
    csilk_ctx_set_on_ws_message(ctx, on_any_message);
    csilk_ws_parse_frame(ctx, frame, frame_len);
    assert(messages_received == 1);
    messages_received = 0;
    csilk_test_ctx_free(ctx);
    free(frame);
    printf("len64bit passed!\n");
}

static void
test_parse_frame_partial_payload()
{
    printf("Testing WebSocket partial payload...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    messages_received = 0;
    csilk_ctx_set_on_ws_message(ctx, on_any_message);
    /* Masked text frame declaring a 5-byte payload but only 2 payload bytes are
     * present after the 2-byte header + 4-byte mask: nread < offset + len ->
     * early return (websocket.c:415-417). */
    uint8_t f[] = {0x81, 0x85, 0x00, 0x00, 0x00, 0x00, 'h', 'e'};
    csilk_ws_parse_frame(ctx, f, sizeof(f));
    assert(messages_received == 0);
    csilk_test_ctx_free(ctx);
    printf("partial payload passed!\n");
}

static void
test_ws_send_null()
{
    printf("Testing csilk_ws_send with nullptr context/client...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_ws_send(nullptr, (uint8_t*)"hi", 2, 1);
    csilk_ws_send(ctx, (uint8_t*)"hi", 2, 1);
    csilk_test_ctx_free(ctx);
    printf("csilk_ws_send null safe passed!\n");
}

static void
test_parse_frame_large_payload()
{
    printf("Testing WebSocket large payload (>65535B)...\n");
    size_t   payload_len = 70000;
    size_t   frame_len = 2 + 8 + 4 + payload_len;
    uint8_t* frame = calloc(1, frame_len);
    assert(frame != nullptr);

    frame[0] = 0x81;
    frame[1] = 0xFF; // masked, 127 extended
    for (int i = 0; i < 8; i++) {
        frame[2 + i] = (uint8_t)((payload_len >> (56 - i * 8)) & 0xFF);
    }

    csilk_ctx_t* ctx = csilk_test_ctx_new();
    messages_received = 0;
    csilk_ctx_set_on_ws_message(ctx, on_any_message);
    csilk_ws_parse_frame(ctx, frame, frame_len);
    assert(messages_received == 1);
    messages_received = 0;
    csilk_test_ctx_free(ctx);
    free(frame);
    printf("Large payload parse passed!\n");
}

static void
test_ws_close_normal()
{
    printf("Testing WebSocket close normal...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_ws_close(ctx, 1000, "normal closure");
    /* The frame should have been written, no crash */

    csilk_test_ctx_free(ctx);
    printf("WebSocket close normal passed!\n");
}

static void
test_ws_close_no_reason()
{
    printf("Testing WebSocket close without reason...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    csilk_ws_close(ctx, 1000, nullptr);

    csilk_test_ctx_free(ctx);
    printf("WebSocket close no reason passed!\n");
}

static void
test_ws_close_null()
{
    printf("Testing WebSocket close nullptr context...\n");
    csilk_ws_close(nullptr, 1000, "test");
    printf("WebSocket close null passed!\n");
}

static void
test_ws_close_handshake()
{
    printf("Testing WebSocket close handshake...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();

    /* No real client handle — csilk_ws_parse_frame will still detect the
     * close opcode and return without sending (csilk_ws_close checks
     * _internal_client and skips if nullptr). The payload is freed internally. */
    uint8_t close_frame[] = {0x88, 0x02, 0x03, 0xE8};
    csilk_ws_parse_frame(ctx, close_frame, sizeof(close_frame));

    csilk_test_ctx_free(ctx);
    printf("WebSocket close handshake test passed!\n");
}

static void
test_handshake_large_headers(void)
{
    printf("Testing WebSocket Handshake with large custom headers (>1024 bytes)...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_ctx_set_request_header(ctx, "Sec-WebSocket-Key", "dGhlIHNhbXBsZSBub25jZQ==");
    csilk_ws_handshake(ctx);

    /* Add multiple large headers that exceed the old 1024-byte limit */
    char val[200];
    memset(val, 'A', sizeof(val) - 1);
    val[sizeof(val) - 1] = '\0';
    for (int i = 0; i < 10; i++) {
        char key[32];
        snprintf(key, sizeof(key), "X-Large-Header-%d", i);
        csilk_ctx_set_header(ctx, key, val);
    }

    _csilk_send_response(ctx);
    csilk_test_ctx_free(ctx);
    printf("Handshake large headers test passed!\n");
}

static void
test_parse_coalesced_and_tcp_fragmented(void)
{
    printf("Testing WebSocket coalesced frames & TCP fragmentation reassembly...\n");
    csilk_ctx_t* ctx = csilk_test_ctx_new();
    csilk_ctx_set_on_ws_message(ctx, on_any_message);
    messages_received = 0;

    /* 1. Coalesced: two unmasked text frames ("hi" + "yo") in one buffer */
    uint8_t coalesced[] = {0x81, 0x02, 'h', 'i', 0x81, 0x02, 'y', 'o'};
    csilk_ws_parse_frame(ctx, coalesced, sizeof(coalesced));
    assert(messages_received == 2);
    messages_received = 0;

    /* 2. TCP Fragmented: frame with 5 bytes payload split across two calls */
    uint8_t part1[] = {0x81, 0x05, 'h', 'e'};
    uint8_t part2[] = {'l', 'l', 'o'};
    csilk_ws_parse_frame(ctx, part1, sizeof(part1));
    assert(messages_received == 0); /* incomplete */
    csilk_ws_parse_frame(ctx, part2, sizeof(part2));
    assert(messages_received == 1); /* complete now */
    messages_received = 0;

    csilk_test_ctx_free(ctx);
    printf("Coalesced & TCP fragmentation test passed!\n");
}

static void
test_ws_rfc6455_fragmentation_and_validation(void)
{
    printf("Testing WebSocket RFC 6455 fragmentation, interleaved control, and validation...\n");

    /* 1. 3-part fragmented text message ("foo" + "bar" + "baz") */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        messages_received = 0;
        csilk_ctx_set_on_ws_message(ctx, on_any_message);
        uint8_t f1[] = {0x01, 0x03, 'f', 'o', 'o'};
        uint8_t f2[] = {0x00, 0x03, 'b', 'a', 'r'};
        uint8_t f3[] = {0x80, 0x03, 'b', 'a', 'z'};
        csilk_ws_parse_frame(ctx, f1, sizeof(f1));
        assert(messages_received == 0);
        csilk_ws_parse_frame(ctx, f2, sizeof(f2));
        assert(messages_received == 0);
        csilk_ws_parse_frame(ctx, f3, sizeof(f3));
        assert(messages_received == 1);
        assert(last_ws_opcode == 0x01);
        assert(last_ws_len == 9);
        assert(strcmp(last_ws_payload, "foobarbaz") == 0);
        csilk_test_ctx_free(ctx);
    }

    /* 2. Fragmented binary message with interleaved Ping & Pong */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        messages_received = 0;
        csilk_ctx_set_on_ws_message(ctx, on_any_message);
        uint8_t stream[] = {
            0x02,
            0x02,
            0xAA,
            0xBB, /* binary start */
            0x89,
            0x02,
            'p',
            '1', /* interleaved ping */
            0x8A,
            0x02,
            'p',
            '2', /* interleaved pong */
            0x80,
            0x02,
            0xCC,
            0xDD, /* binary final */
        };
        csilk_ws_parse_frame(ctx, stream, sizeof(stream));
        assert(messages_received == 1);
        assert(last_ws_opcode == 0x02);
        assert(last_ws_len == 4);
        assert((uint8_t)last_ws_payload[0] == 0xAA && (uint8_t)last_ws_payload[3] == 0xDD);
        csilk_test_ctx_free(ctx);
    }

    /* 3. Coalesced 3-frame batch (cursor advance) */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        messages_received = 0;
        csilk_ctx_set_on_ws_message(ctx, on_any_message);
        uint8_t batch[] = {
            0x81,
            0x01,
            'a',
            0x81,
            0x01,
            'b',
            0x81,
            0x01,
            'c',
        };
        csilk_ws_parse_frame(ctx, batch, sizeof(batch));
        assert(messages_received == 3);
        assert(strcmp(last_ws_payload, "c") == 0);
        csilk_test_ctx_free(ctx);
    }

    /* 4. Reject invalid protocol frames & invalid UTF-8 */
    {
        /* Non-zero RSV */
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        messages_received = 0;
        csilk_ctx_set_on_ws_message(ctx, on_any_message);
        uint8_t rsv_bad[] = {0xC1, 0x02, 'o', 'k'};
        csilk_ws_parse_frame(ctx, rsv_bad, sizeof(rsv_bad));
        assert(messages_received == 0);
        csilk_test_ctx_free(ctx);

        /* Unexpected continuation without active fragment */
        ctx = csilk_test_ctx_new();
        messages_received = 0;
        csilk_ctx_set_on_ws_message(ctx, on_any_message);
        uint8_t cont_bad[] = {0x80, 0x02, 'o', 'k'};
        csilk_ws_parse_frame(ctx, cont_bad, sizeof(cont_bad));
        assert(messages_received == 0);
        csilk_test_ctx_free(ctx);

        /* Nested data frame while fragmenting */
        ctx = csilk_test_ctx_new();
        messages_received = 0;
        csilk_ctx_set_on_ws_message(ctx, on_any_message);
        uint8_t nested[] = {0x01, 0x01, 'a', 0x81, 0x01, 'b'};
        csilk_ws_parse_frame(ctx, nested, sizeof(nested));
        assert(messages_received == 0);
        csilk_test_ctx_free(ctx);

        /* Fragmented control frame (FIN=0, ping) */
        ctx = csilk_test_ctx_new();
        messages_received = 0;
        csilk_ctx_set_on_ws_message(ctx, on_any_message);
        uint8_t frag_ctrl[] = {0x09, 0x00, 0x81, 0x01, 'x'};
        csilk_ws_parse_frame(ctx, frag_ctrl, sizeof(frag_ctrl));
        assert(messages_received == 0);
        csilk_test_ctx_free(ctx);

        /* Oversized control frame (len == 126) */
        ctx = csilk_test_ctx_new();
        messages_received = 0;
        csilk_ctx_set_on_ws_message(ctx, on_any_message);
        uint8_t big_ctrl[130] = {0x89, 126, 0x00, 126};
        csilk_ws_parse_frame(ctx, big_ctrl, sizeof(big_ctrl));
        assert(messages_received == 0);
        csilk_test_ctx_free(ctx);

        /* Invalid UTF-8 in single text frame */
        ctx = csilk_test_ctx_new();
        messages_received = 0;
        csilk_ctx_set_on_ws_message(ctx, on_any_message);
        uint8_t bad_utf8[] = {0x81, 0x02, 0xFF, 0xFE};
        csilk_ws_parse_frame(ctx, bad_utf8, sizeof(bad_utf8));
        assert(messages_received == 0);
        csilk_test_ctx_free(ctx);

        /* Valid multi-byte UTF-8 split across fragment boundary ("中" = E4 B8 AD) */
        ctx = csilk_test_ctx_new();
        messages_received = 0;
        csilk_ctx_set_on_ws_message(ctx, on_any_message);
        uint8_t u1[] = {0x01, 0x01, 0xE4};
        uint8_t u2[] = {0x80, 0x02, 0xB8, 0xAD};
        csilk_ws_parse_frame(ctx, u1, sizeof(u1));
        assert(messages_received == 0);
        csilk_ws_parse_frame(ctx, u2, sizeof(u2));
        assert(messages_received == 1);
        assert(last_ws_len == 3);
        csilk_test_ctx_free(ctx);
    }

    printf("RFC 6455 fragmentation & validation passed!\n");
}

int
main()
{
    test_handshake();
    test_handshake_large_headers();
    test_parse_coalesced_and_tcp_fragmented();
    test_handshake_missing_key();
    test_handshake_invalid_key_lengths();
    test_parse_frame_basic();
    test_parse_frame_unmasked();
    test_parse_frame_fragmented();
    test_parse_frame_binary();
    test_parse_frame_medium_payload();
    test_parse_frame_ping_pong_close();
    test_parse_frame_truncated();
    test_parse_frame_len126_truncated();
    test_parse_frame_len127_truncated();
    test_parse_frame_oversized();
    test_parse_frame_len16bit();
    test_parse_frame_len64bit();
    test_parse_frame_partial_payload();
    test_ws_send_null();
    test_parse_frame_large_payload();
    test_ws_close_normal();
    test_ws_close_no_reason();
    test_ws_close_null();
    test_ws_close_handshake();
    test_ws_rfc6455_fragmentation_and_validation();

    /* Regression: reject oversized receive chunk without integer overflow / OOM. */
    {
        csilk_ctx_t* ctx = csilk_test_ctx_new();
        messages_received = 0;
        csilk_ctx_set_on_ws_message(ctx, on_message);
        uint8_t dummy[16] = {0x81, 0x05, 'h', 'e', 'l', 'l', 'o'};
        csilk_ws_parse_frame(ctx, dummy, SIZE_MAX);
        assert(messages_received == 0);
        csilk_ws_parse_frame(ctx, dummy, 7);
        assert(messages_received == 1);
        messages_received = 0;
        csilk_test_ctx_free(ctx);
    }

    printf("test_ws: ALL PASSED\n");
    return 0;
}
