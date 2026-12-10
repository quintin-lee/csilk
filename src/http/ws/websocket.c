/**
 * @file websocket.c
 * @brief WebSocket handshake, frame encoding, and frame parsing implementation.
 *
 * Architecture:
 *   The WebSocket implementation follows RFC 6455. The handshake
 *   (csilk_ws_handshake) performs the HTTP upgrade using SHA-1 + Base64
 *   on the Sec-WebSocket-Key. Frame encoding (csilk_ws_send) constructs a
 *   raw WebSocket frame buffer per §5.2 and writes it via the I/O backend.
 *   parsing (csilk_ws_parse_frame) reads a complete frame from a buffer,
 *   unmasks client-to-server payloads, and dispatches by opcode. Close
 *   frames (csilk_ws_close) are encoded with optional status code + reason
 *   and sent asynchronously; the underlying TCP handle is closed after
 *   receiving the peer's close frame.
 *
 * Wire format (RFC 6455 §5.2, 1 byte = 8 bits):
 *   Byte 0: [FIN=1][RSV=000][opcode=xxxx]
 *   Byte 1: [MASK=1][payload len=xxxxxxx]
 *   Bytes 2+ : Extended payload length (2 or 8 bytes, if len==126 or 127)
 *   Bytes 2/4/10+: Masking key (4 bytes, if MASK==1)
 *   Remaining: Payload data (XOR-decoded with masking key if MASK==1)
 *
 * @copyright MIT License
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "internal/internal.h"
#include "internal/ctx_internal.h"
#include "internal/srv_internal.h"
#include "internal/srv_impl.h"

/** @brief WebSocket magic GUID string per RFC 6455 Section 4.2.2.
 * Appended to the client's Sec-WebSocket-Key before SHA-1 hashing to produce
 * the Sec-WebSocket-Accept response header. */
#define WS_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

/** @brief Maximum accepted Sec-WebSocket-Key length.
 *
 * RFC 6455 §4.1 mandates a 16-byte nonce base64-encoded to 24 characters.
 * Rejecting oversized keys prevents SHA-1 input buffer truncation, which
 * would silently compute an incorrect accept key.
 */
#define WS_MAX_KEY_LEN 128

/** @brief Maximum WebSocket message/frame payload size (64 MiB). */
enum { CSILK_WS_MAX_FRAME_PAYLOAD = 64 * 1024 * 1024 };
/** @brief Stack unmask buffer threshold for small frames. */
enum { CSILK_WS_STACK_PAYLOAD = 4096 };
/** @brief Maximum retained fragmentation buffer capacity across messages. */
enum { CSILK_WS_RETAIN_FRAG_CAP = 65536 };

static int  ws_utf8_valid(const uint8_t* s, size_t len);
static void ws_reset_frag(csilk_ctx_t* c);
static void ws_teardown_stream(csilk_ctx_t* c);
static void ws_protocol_fail(csilk_ctx_t* c, uint16_t close_code);
static int  ws_append_frag(csilk_ctx_t* c, const uint8_t* payload, size_t len);

/** @brief Perform the WebSocket upgrade handshake per RFC 6455.
 *
 * Validates the presence of the Sec-WebSocket-Key header, computes the
 * expected Sec-WebSocket-Accept response by concatenating the key with the
 * WebSocket GUID ("258EAFA5-E914-47DA-95CA-C5AB0DC85B11"), SHA-1 hashing
 * the result, and Base64-encoding the digest. Sets the Upgrade, Connection,
 * and Sec-WebSocket-Accept response headers, sets status to 101 Switching
 * Protocols, and marks the context as a WebSocket connection.
 *
 * @param c The request context.
 * @note After a successful handshake, the context's is_websocket flag is set
 *       and the connection is ready for frame I/O via csilk_ws_send() and
 *       csilk_ws_parse_frame(). On failure (missing Sec-WebSocket-Key), a
 *       400 Bad Request JSON error is sent. */
void
csilk_ws_handshake(csilk_ctx_t* c)
{
    const char* key = csilk_ctx_get_header(c, "Sec-WebSocket-Key");
    if (!key) {
        csilk_json_error(
            c, CSILK_STATUS_BAD_REQUEST, "Upgrade Required: Sec-WebSocket-Key missing");
        return;
    }

    /* Reject empty or oversized keys to prevent SHA-1 input truncation (CWE-20).
     * RFC 6455 §4.1 mandates a 16-byte nonce base64-encoded to 24 chars; anything
     * over WS_MAX_KEY_LEN is malformed and would risk truncating WS_GUID. */
    size_t key_len = strlen(key);
    if (key_len == 0 || key_len > WS_MAX_KEY_LEN) {
        CSILK_LOG_W("WebSocket: invalid Sec-WebSocket-Key length (%zu bytes); rejecting handshake",
                    key_len);
        csilk_json_error(c, CSILK_STATUS_BAD_REQUEST, "Bad Handshake: invalid key length");
        return;
    }

    char combined[WS_MAX_KEY_LEN + sizeof(WS_GUID)];
    int  combined_len = snprintf(combined, sizeof(combined), "%s%s", key, WS_GUID);
    if (combined_len < 0 || (size_t)combined_len >= sizeof(combined)) {
        csilk_json_error(c, CSILK_STATUS_BAD_REQUEST, "Bad Handshake: key formatting error");
        return;
    }

    csilk_sha1_ctx sha_ctx;
    uint8_t        digest[20];
    csilk_sha1_init(&sha_ctx);
    csilk_sha1_update(&sha_ctx, (uint8_t*)combined, (uint32_t)combined_len);
    csilk_sha1_final(&sha_ctx, digest);

    char accept_key[32];
    csilk_base64_encode(digest, 20, accept_key);
    explicit_bzero(digest, sizeof(digest));

    csilk_ctx_set_header(c, "Upgrade", "websocket");
    csilk_ctx_set_header(c, "Connection", "Upgrade");
    csilk_ctx_set_header(c, "Sec-WebSocket-Accept", accept_key);
    explicit_bzero(accept_key, sizeof(accept_key));

    csilk_status(c, CSILK_STATUS_SWITCHING_PROTOCOLS);
    csilk_ctx_set_websocket(c, 1);
    csilk_client_t* client = (csilk_client_t*)c->_internal_client;
    if (client) {
        _csilk_conn_set_state(client, CSILK_CONN_STREAMING);
    }
    csilk_server_t* server = csilk_ctx_get_server(c);
    if (server) {
        server->ws_parse_cb = csilk_ws_parse_frame;
        server->ws_close_cb = csilk_ws_close;
    }
}

/** @brief Write completion callback for WebSocket frame sends.
 *
 * Frees the frame buffer and the write request structure. Errors are
 * silently ignored.
 *
 * @param req    The completed write request (freed by this callback).
 * @param status UV status code (ignored). */
static void
on_ws_write(csilk_io_write_t* req, int status)
{
    (void)status;
    csilk_client_t* client = NULL;
    if (req->handle) {
        client = (csilk_client_t*)req->handle->data;
    }
    if (req->data) {
        free(req->data);
    }
    free(req);

    if (client) {
        _csilk_check_and_trigger_drain(client);
        _csilk_client_pending_io_dec(client);
        _csilk_client_unref(client);
    }
}

/** @brief Send a WebSocket data frame (text or binary opcode) per RFC 6455
 * §5.2.
 *
 * Constructs a WebSocket frame with the FIN bit set (final fragment), the
 * specified opcode (0x01 for text, 0x02 for binary), and no masking
 * (server-to-client frames are unmasked per RFC 6455). Supports payload
 * lengths up to 2^64-1 using 7-bit, 16-bit, or 64-bit extended length
 * fields as appropriate.
 *
 * @param c       The request context (must have _internal_client set).
 * @param payload Frame payload data.
 * @param len     Payload length in bytes.
 * @param opcode  WebSocket opcode (0x01 for text, 0x02 for binary).
 * @note The payload is copied into a heap-allocated frame buffer which is
 *       freed by the write completion callback. This function returns
 *       immediately; the write happens asynchronously. */
int
csilk_ws_send(csilk_ctx_t* c, const uint8_t* payload, size_t len, int opcode)
{
    if (!c) {
        return -1;
    }

    if (c->on_ws_send) {
        c->on_ws_send(c, payload, len, opcode);
    }

    void* internal_client = _csilk_get_internal_client(c);
    if (!internal_client) {
        return -1;
    }

    csilk_client_t* cl = (csilk_client_t*)internal_client;
    _csilk_conn_set_state(cl, CSILK_CONN_STREAMING);
    size_t q = _csilk_client_get_write_queue_size(cl);

    size_t header_len = 2;
    if (len > 125 && len <= 65535) {
        header_len += 2;
    } else if (len > 65535) {
        header_len += 8;
    }

    if (len > SIZE_MAX - header_len) {
        return -1;
    }

    size_t frame_len = header_len + len;
    if (c->max_write_buffer_size > 0 &&
        (frame_len > c->max_write_buffer_size || q > c->max_write_buffer_size - frame_len)) {
        CSILK_LOG_E("WebSocket: max write buffer exceeded (%zu + %zu > %zu)",
                    q,
                    frame_len,
                    c->max_write_buffer_size);
        return -1;
    }

    uint8_t* frame = malloc(frame_len);
    if (!frame) {
        return -1;
    }

    /* Byte 0: FIN bit (0x80) OR'd with the opcode nibble (lower 4 bits).
   *   FIN=1 signals the final fragment of a message (fragmentation not used
   *   in this implementation).  RSV bits (0x70) remain 0 since no extension
   *   is negotiated.  Opcode: 0x1 = text, 0x2 = binary, 0x8 = close. */
    frame[0] = 0x80 | (opcode & 0x0F);

    /* Byte 1: MASK=0 (server-to-client frames are unmasked per RFC 6455 §5.1)
   *   plus payload length in the lower 7 bits.  Extended length encoding:
   *     len <= 125:   stored directly in byte 1
   *     126..65535:   byte 1 = 126, next 2 bytes = big-endian len
   *     > 65535:      byte 1 = 127, next 8 bytes = big-endian len
   *   This is a variable-length integer encoding (similar to QUIC varint). */
    if (len <= 125) {
        frame[1] = (uint8_t)len;
    } else if (len <= 65535) {
        frame[1] = 126;
        frame[2] = (uint8_t)((len >> 8) & 0xFF);
        frame[3] = (uint8_t)(len & 0xFF);
    } else {
        frame[1] = 127;
        for (int i = 0; i < 8; i++) {
            frame[2 + i] = (uint8_t)((len >> (56 - i * 8)) & 0xFF);
        }
    }
    memcpy(frame + header_len, payload, len);

    _csilk_conn_set_state(cl, CSILK_CONN_STREAMING);
    _csilk_send_data_owned(c, (char*)frame, frame_len);

    q = _csilk_client_get_write_queue_size(cl);
    if (c->write_high_water_mark > 0 && q >= c->write_high_water_mark) {
        c->write_paused = 1;
        return 0;
    }

    return 1;
}

void
csilk_ws_close(csilk_ctx_t* c, uint16_t status_code, const char* reason)
{
    if (!c) {
        return;
    }
    void* internal_client = _csilk_get_internal_client(c);
    if (!internal_client) {
        return;
    }

    size_t reason_len = reason ? strlen(reason) : 0;
    size_t payload_len = (status_code > 0) ? (2 + reason_len) : reason_len;

    size_t header_len = 2;
    if (payload_len > 125) {
        return;
    }

    size_t   frame_len = header_len + payload_len;
    uint8_t* frame = malloc(frame_len);
    if (!frame) {
        return;
    }

    frame[0] = 0x88;
    frame[1] = (uint8_t)payload_len;

    size_t offset = 2;
    if (status_code > 0) {
        frame[offset++] = (uint8_t)((status_code >> 8) & 0xFF);
        frame[offset++] = (uint8_t)(status_code & 0xFF);
    }
    if (reason && reason_len > 0) {
        memcpy(frame + offset, reason, reason_len);
    }

    csilk_client_t* cl = (csilk_client_t*)internal_client;
    _csilk_conn_set_state(cl, CSILK_CONN_STREAMING);
    _csilk_send_data_owned(c, (char*)frame, frame_len);
}

static int
ws_utf8_valid(const uint8_t* s, size_t len)
{
    size_t i = 0;
    while (i < len) {
        uint8_t b0 = s[i];
        if (b0 <= 0x7F) {
            i++;
        } else if (b0 >= 0xC2 && b0 <= 0xDF) {
            if (i + 1 >= len || (s[i + 1] & 0xC0) != 0x80) {
                return 0;
            }
            i += 2;
        } else if (b0 >= 0xE0 && b0 <= 0xEF) {
            if (i + 2 >= len) {
                return 0;
            }
            uint8_t b1 = s[i + 1];
            uint8_t b2 = s[i + 2];
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80) {
                return 0;
            }
            if ((b0 == 0xE0 && b1 < 0xA0) || (b0 == 0xED && b1 > 0x9F)) {
                return 0;
            }
            i += 3;
        } else if (b0 >= 0xF0 && b0 <= 0xF4) {
            if (i + 3 >= len) {
                return 0;
            }
            uint8_t b1 = s[i + 1];
            uint8_t b2 = s[i + 2];
            uint8_t b3 = s[i + 3];
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80) {
                return 0;
            }
            if ((b0 == 0xF0 && b1 < 0x90) || (b0 == 0xF4 && b1 > 0x8F)) {
                return 0;
            }
            i += 4;
        } else {
            return 0;
        }
    }
    return 1;
}

static void
ws_reset_frag(csilk_ctx_t* c)
{
    if (c->ws_frag_buf) {
        free(c->ws_frag_buf);
        c->ws_frag_buf = NULL;
    }
    c->ws_frag_len = 0;
    c->ws_frag_cap = 0;
    c->ws_frag_opcode = 0;
}

static void
ws_teardown_stream(csilk_ctx_t* c)
{
    void* internal_client = _csilk_get_internal_client(c);
    if (!internal_client) {
        return;
    }
    csilk_client_t*    cl = (csilk_client_t*)internal_client;
    csilk_conn_state_t st = _csilk_conn_get_state(cl);
    if (st != CSILK_CONN_CLOSING && st != CSILK_CONN_CLOSED) {
        _csilk_conn_set_state(cl, CSILK_CONN_CLOSING);
    }
    csilk_io_stream_t* stream = (csilk_io_stream_t*)&cl->handle;
    if (!csilk_io_is_closing((csilk_io_handle_t*)stream)) {
        csilk_io_close((csilk_io_handle_t*)stream, on_close);
    }
}

static void
ws_protocol_fail(csilk_ctx_t* c, uint16_t close_code)
{
    csilk_ws_close(c, close_code, NULL);
    ws_teardown_stream(c);
    c->ws_buf_off = 0;
    c->ws_buf_len = 0;
    ws_reset_frag(c);
}

static int
ws_append_frag(csilk_ctx_t* c, const uint8_t* payload, size_t len)
{
    if (len > (size_t)CSILK_WS_MAX_FRAME_PAYLOAD - c->ws_frag_len) {
        return -1;
    }
    size_t needed = c->ws_frag_len + len + 1;
    if (needed > c->ws_frag_cap) {
        size_t new_cap = c->ws_frag_cap ? c->ws_frag_cap : 4096;
        size_t max_cap = (size_t)CSILK_WS_MAX_FRAME_PAYLOAD + 1;
        while (new_cap < needed) {
            if (new_cap > max_cap / 2) {
                new_cap = max_cap;
                break;
            }
            new_cap *= 2;
        }
        uint8_t* nb = realloc(c->ws_frag_buf, new_cap);
        if (!nb) {
            return -2;
        }
        c->ws_frag_buf = nb;
        c->ws_frag_cap = new_cap;
    }
    if (len > 0) {
        memcpy(c->ws_frag_buf + c->ws_frag_len, payload, len);
        c->ws_frag_len += len;
    }
    c->ws_frag_buf[c->ws_frag_len] = '\0';
    return 0;
}

/** @brief Parse and dispatch incoming WebSocket frames per RFC 6455 §5.2. */
void
csilk_ws_parse_frame(csilk_ctx_t* c, const uint8_t* buf, size_t nread)
{
    if (!c) {
        return;
    }

    if (buf && nread > 0) {
        enum { CSILK_WS_MAX_BUF = (64 * 1024 * 1024) + 16 };
        size_t unread = c->ws_buf_len - c->ws_buf_off;
        if (unread == 0) {
            c->ws_buf_off = 0;
            c->ws_buf_len = 0;
        }
        if (nread > CSILK_WS_MAX_BUF || unread > CSILK_WS_MAX_BUF - nread) {
            CSILK_LOG_W("WebSocket: receive buffer overflow (%zu + %zu > %zu)",
                        unread,
                        nread,
                        (size_t)CSILK_WS_MAX_BUF);
            c->ws_buf_off = 0;
            c->ws_buf_len = 0;
            return;
        }
        if (c->ws_buf_len + nread > c->ws_buf_cap) {
            if (c->ws_buf_off > 0 && unread > 0) {
                memmove(c->ws_buf, c->ws_buf + c->ws_buf_off, unread);
                c->ws_buf_off = 0;
                c->ws_buf_len = unread;
            }
            size_t needed = c->ws_buf_len + nread;
            if (needed > c->ws_buf_cap) {
                size_t new_cap = c->ws_buf_cap ? c->ws_buf_cap : 4096;
                while (new_cap < needed) {
                    if (new_cap > (size_t)CSILK_WS_MAX_BUF / 2) {
                        new_cap = CSILK_WS_MAX_BUF;
                        break;
                    }
                    new_cap *= 2;
                }
                uint8_t* new_buf = realloc(c->ws_buf, new_cap);
                if (!new_buf) {
                    return;
                }
                c->ws_buf = new_buf;
                c->ws_buf_cap = new_cap;
            }
        }
        memcpy(c->ws_buf + c->ws_buf_len, buf, nread);
        c->ws_buf_len += nread;
    }

    while (c->ws_buf_len - c->ws_buf_off >= 2) {
        size_t   avail = c->ws_buf_len - c->ws_buf_off;
        uint8_t* cur = c->ws_buf + c->ws_buf_off;
        uint8_t  fin = (cur[0] >> 7) & 0x01;
        uint8_t  rsv = (cur[0] >> 4) & 0x07;
        uint8_t  opcode = cur[0] & 0x0F;
        uint8_t  masked = (cur[1] >> 7) & 0x01;
        uint64_t payload_len = cur[1] & 0x7F;

        if (rsv != 0) {
            ws_protocol_fail(c, 1002);
            return;
        }
        if ((opcode >= 0x03 && opcode <= 0x07) || opcode >= 0x0B) {
            ws_protocol_fail(c, 1002);
            return;
        }
        if (opcode >= 0x08 && (!fin || payload_len > 125)) {
            ws_protocol_fail(c, 1002);
            return;
        }

        size_t offset = 2;
        if (payload_len == 126) {
            if (avail < 4) {
                break;
            }
            payload_len = ((uint64_t)cur[2] << 8) | cur[3];
            offset = 4;
        } else if (payload_len == 127) {
            if (avail < 10) {
                break;
            }
            payload_len = 0;
            for (int i = 0; i < 8; i++) {
                payload_len = (payload_len << 8) | cur[2 + i];
            }
            offset = 10;
        }

        uint8_t mask[4] = {0};
        if (masked) {
            if (avail < offset + 4) {
                break;
            }
            memcpy(mask, cur + offset, 4);
            offset += 4;
        }

        /* Check against integer overflow and enforce maximum frame payload size limit (CWE-190, CWE-122) */
        if (payload_len > CSILK_WS_MAX_FRAME_PAYLOAD || payload_len > SIZE_MAX - offset - 1) {
            CSILK_LOG_W("WebSocket: Frame payload length (%llu) exceeds maximum limit",
                        (unsigned long long)payload_len);
            ws_protocol_fail(c, 1009);
            return;
        }

        size_t total_frame_len = offset + (size_t)payload_len;
        if (avail < total_frame_len) {
            break;
        }

        uint8_t  stack_payload[CSILK_WS_STACK_PAYLOAD + 1];
        uint8_t* heap_payload = NULL;
        uint8_t* payload = stack_payload;
        if (payload_len > CSILK_WS_STACK_PAYLOAD) {
            heap_payload = malloc((size_t)payload_len + 1);
            if (!heap_payload) {
                return;
            }
            payload = heap_payload;
        }
        if (payload_len > 0) {
            memcpy(payload, cur + offset, (size_t)payload_len);
        }

        if (masked) {
            for (uint64_t i = 0; i < payload_len; i++) {
                payload[i] ^= mask[i % 4];
            }
        }
        payload[payload_len] = '\0';

        c->ws_buf_off += total_frame_len;
        if (c->ws_buf_off == c->ws_buf_len) {
            c->ws_buf_off = 0;
            c->ws_buf_len = 0;
        }

        if (opcode == 0x08) {
            uint16_t close_code = 1005;
            if (payload_len == 1) {
                close_code = 1002;
            } else if (payload_len >= 2) {
                close_code = (uint16_t)(((uint16_t)payload[0] << 8) | payload[1]);
            }
            csilk_ws_close(c, close_code, NULL);
            ws_teardown_stream(c);
            free(heap_payload);
            c->ws_buf_off = 0;
            c->ws_buf_len = 0;
            ws_reset_frag(c);
            return;
        } else if (opcode == 0x09) {
            int pong_rc = csilk_ws_send(c, payload, (size_t)payload_len, 0x0A);
            if (pong_rc < 0 && _csilk_get_internal_client(c) != NULL) {
                ws_teardown_stream(c);
                free(heap_payload);
                c->ws_buf_off = 0;
                c->ws_buf_len = 0;
                ws_reset_frag(c);
                return;
            }
        } else if (opcode == 0x0A) {
            /* Pong frame - do nothing */
        } else {
            void (*on_ws_msg)(csilk_ctx_t*, const uint8_t*, size_t, int) =
                csilk_ctx_get_on_ws_message(c);

            if (opcode == 0x00) {
                if (c->ws_frag_opcode == 0) {
                    free(heap_payload);
                    ws_protocol_fail(c, 1002);
                    return;
                }
                int app_rc = ws_append_frag(c, payload, (size_t)payload_len);
                free(heap_payload);
                if (app_rc != 0) {
                    ws_protocol_fail(c, (app_rc == -1) ? 1009 : 1011);
                    return;
                }
                if (fin) {
                    uint8_t  msg_op = c->ws_frag_opcode;
                    uint8_t* msg_buf = c->ws_frag_buf;
                    size_t   msg_len = c->ws_frag_len;
                    size_t   msg_cap = c->ws_frag_cap;
                    c->ws_frag_buf = NULL;
                    c->ws_frag_len = 0;
                    c->ws_frag_cap = 0;
                    c->ws_frag_opcode = 0;

                    if (msg_op == 0x01 && !ws_utf8_valid(msg_buf, msg_len)) {
                        free(msg_buf);
                        ws_protocol_fail(c, 1007);
                        return;
                    }
                    if (on_ws_msg) {
                        on_ws_msg(c, msg_buf, msg_len, msg_op);
                    }
                    if (!c->ws_frag_buf && msg_cap <= CSILK_WS_RETAIN_FRAG_CAP) {
                        c->ws_frag_buf = msg_buf;
                        c->ws_frag_cap = msg_cap;
                    } else {
                        free(msg_buf);
                    }
                }
                continue;
            }

            /* Data opcode 0x01 (text) or 0x02 (binary) */
            if (c->ws_frag_opcode != 0) {
                free(heap_payload);
                ws_protocol_fail(c, 1002);
                return;
            }

            if (!fin) {
                c->ws_frag_opcode = opcode;
                c->ws_frag_len = 0;
                int app_rc = ws_append_frag(c, payload, (size_t)payload_len);
                free(heap_payload);
                if (app_rc != 0) {
                    ws_protocol_fail(c, (app_rc == -1) ? 1009 : 1011);
                    return;
                }
                continue;
            }

            if (opcode == 0x01 && !ws_utf8_valid(payload, (size_t)payload_len)) {
                free(heap_payload);
                ws_protocol_fail(c, 1007);
                return;
            }
            if (on_ws_msg) {
                on_ws_msg(c, payload, (size_t)payload_len, opcode);
            }
        }

        free(heap_payload);
    }
}
