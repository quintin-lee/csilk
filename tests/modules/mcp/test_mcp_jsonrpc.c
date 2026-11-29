#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "modules/mcp/mcp_internal.h"

static void
test_jsonrpc_parse_request(void)
{
    const char* json = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\",\"params\":{}}";
    csilk_mcp_msg_t* msg = _csilk_mcp_msg_parse(json, strlen(json), nullptr);

    assert(msg != nullptr);
    assert(strcmp(msg->jsonrpc, "2.0") == 0);
    assert(msg->id != nullptr);
    assert(csilk_json_int_value(msg->id) == 1);
    assert(msg->method != nullptr);
    assert(strcmp(msg->method, "tools/list") == 0);

    char* out = _csilk_mcp_msg_serialize(msg, nullptr);
    assert(out != nullptr);
    assert(strstr(out, "tools/list") != nullptr);

    free(out);
    csilk_json_free(msg->id);
    if (msg->params) {
        csilk_json_free(msg->params);
    }
    free(msg->method);
    free(msg);
    printf("test_jsonrpc_parse_request passed\n");
}

static void
test_jsonrpc_create_error(void)
{
    csilk_json_t*    id = csilk_json_number(42);
    csilk_mcp_msg_t* msg =
        _csilk_mcp_msg_create_error(id, CSILK_MCP_METHOD_NOT_FOUND, "Method not found");

    assert(msg != nullptr);
    assert(msg->error != nullptr);
    csilk_json_t* code = csilk_json_get(msg->error, "code");
    assert(code != nullptr && csilk_json_int_value(code) == CSILK_MCP_METHOD_NOT_FOUND);

    char* out = _csilk_mcp_msg_serialize(msg, nullptr);
    assert(out != nullptr);
    assert(strstr(out, "Method not found") != nullptr);

    free(out);
    csilk_json_free(id);
    if (msg->id) {
        csilk_json_free(msg->id);
    }
    if (msg->error) {
        csilk_json_free(msg->error);
    }
    free(msg);
    printf("test_jsonrpc_create_error passed\n");
}

static void
test_jsonrpc_destroy_and_edge_cases(void)
{
    _csilk_mcp_msg_destroy(nullptr, nullptr);
    assert(_csilk_mcp_msg_parse(nullptr, 0, nullptr) == nullptr);
    assert(_csilk_mcp_msg_parse("{invalid json", 13, nullptr) == nullptr);
    assert(_csilk_mcp_msg_serialize(nullptr, nullptr) == nullptr);

    /* Full heap lifecycle including result, error, id, params, method */
    const char*      json = "{\"id\":\"req-1\",\"method\":\"ping\",\"params\":{\"k\":1}}";
    csilk_mcp_msg_t* msg = _csilk_mcp_msg_parse(json, strlen(json), nullptr);
    assert(msg != nullptr);
    assert(strcmp(msg->jsonrpc, "2.0") == 0); /* defaulted when absent */
    msg->result = csilk_json_object();
    msg->error = csilk_json_object();
    _csilk_mcp_msg_destroy(msg, nullptr);

    /* Create error with NULL id & NULL message, destroy via _csilk_mcp_msg_destroy */
    csilk_mcp_msg_t* err_msg = _csilk_mcp_msg_create_error(nullptr, -32603, nullptr);
    assert(err_msg != nullptr);
    char* err_out = _csilk_mcp_msg_serialize(err_msg, nullptr);
    assert(err_out != nullptr && strstr(err_out, "Unknown error") != nullptr);
    free(err_out);
    _csilk_mcp_msg_destroy(err_msg, nullptr);

    /* Arena-allocated parse & serialize path */
    csilk_arena_t* arena = csilk_arena_new(4096);
    assert(arena != nullptr);
    const char* req =
        "{\"jsonrpc\":\"2.0\",\"id\":7,\"method\":\"tools/call\",\"params\":{\"x\":2}}";
    csilk_mcp_msg_t* amsg = _csilk_mcp_msg_parse(req, strlen(req), arena);
    assert(amsg != nullptr);
    char* aout = _csilk_mcp_msg_serialize(amsg, arena);
    assert(aout != nullptr && csilk_arena_contains(arena, aout));
    _csilk_mcp_msg_destroy(amsg, arena);
    csilk_arena_free(arena);

    printf("test_jsonrpc_destroy_and_edge_cases passed\n");
}

int
main(void)
{
    test_jsonrpc_parse_request();
    test_jsonrpc_create_error();
    test_jsonrpc_destroy_and_edge_cases();
    printf("All test_mcp_jsonrpc tests passed successfully!\n");
    return 0;
}
