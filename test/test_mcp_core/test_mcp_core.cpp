// MCP server core with a FAKE product: registry, protocol framing, schema validation, streaming, heap guard. No device code involved.
#include <unity.h>
#include <ArduinoJson.h>
#include <string>
#include <vector>
#include "edc/mcp_server.h"

void setUp() {}
void tearDown() {}

// ---------------------------------------------------------------- a fake product
struct Fake {
    int echoCalls = 0, propsCalls = 0, streamCalls = 0;
    std::string lastText;
    int64_t lastN = -1;
};
static Fake F;

static std::vector<Prop> echoProps(void* c) {
    ((Fake*)c)->propsCalls++;
    return {propStr("text", true, "Text to echo.", 8), propIntDef("n", false, "A count.", 1, 10, 3), propNum("x", false, "A number.", -1, 1),
            propBoolDef("loud", "Shout.", false), propObject("opts", "Options.", {propInt("depth", false, "Depth.", 0, 5)})};
}
static void echoRun(void* c, ToolCall& call) {
    Fake& f = *(Fake*)c;
    f.echoCalls++;
    f.lastText = call.args["text"].as<const char*>();
    f.lastN = call.args["n"].isNull() ? -1 : call.args["n"].as<int64_t>();
    call.doc()["text"] = f.lastText;
    call.doc()["quote"] = "say \"hi\"\n";
    call.reply(call.args["text"].as<std::string>() == "bad");
}
static void streamRun(void* c, ToolCall& call) {
    ((Fake*)c)->streamCalls++;
    call.replyStream([](ByteOut& o) { o.raw("{\"rows\":[1,2,\"a\\\"b\"]}"); });
}
static void silentRun(void*, ToolCall&) {}
static void noArgsRun(void*, ToolCall& call) { call.doc()["ok"] = true; call.reply(); }

static ToolDef echoTool() { return {"echo", "Echo", "Echo the text back with some options for the test.", false, true, false, false, echoProps, echoRun, &F}; }

static McpServer* S;
static void build() {
    delete S;
    F = Fake();
    S = new McpServer();
    S->setServerInfo("fake-device", "1.2.3", "Use the tools.");
    TEST_ASSERT_TRUE(S->addTool(echoTool()));
    TEST_ASSERT_TRUE(S->addTool({"stream", "Stream", "Streams a result piece by piece.", true, false, true, false, nullptr, streamRun, &F}));
    TEST_ASSERT_TRUE(S->addTool({"silent", "Silent", "A handler that forgets to reply.", true, false, false, false, nullptr, silentRun, &F}));
    TEST_ASSERT_TRUE(S->addTool({"plain", "Plain", "No arguments, open world, exempt from the heap guard.", false, false, true, true, nullptr, noArgsRun, nullptr, true}));
}

struct Resp { int http = 0; std::string raw; JsonDocument doc; };
static void post(Resp& r, const std::string& body) {
    McpHttpResponse h = S->handlePost(body);
    r.http = h.status; r.raw = h.body;
    if (!h.body.empty()) deserializeJson(r.doc, h.body);
}
static void rpc(Resp& r, const char* method, const std::string& params = "", const char* id = "1") {
    std::string b = std::string("{\"jsonrpc\":\"2.0\",\"id\":") + id + ",\"method\":\"" + method + "\"";
    if (!params.empty()) b += ",\"params\":" + params;
    post(r, b + "}");
}
static void call(Resp& r, const char* tool, const std::string& args = "") {
    std::string p = std::string("{\"name\":\"") + tool + "\"";
    if (!args.empty()) p += ",\"arguments\":" + args;
    rpc(r, "tools/call", p + "}");
}
static int rpcCode(Resp& r) { return r.doc["error"]["code"] | 0; }
static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

// ---------------------------------------------------------------- registry
void test_add_tool_rejects_bad_definitions_and_duplicates() {
    build();
    TEST_ASSERT_EQUAL(4, (int)S->toolCount());
    TEST_ASSERT_FALSE(S->addTool({"echo", "Again", "Duplicate name.", false, false, false, false, nullptr, silentRun, nullptr}));
    TEST_ASSERT_FALSE(S->addTool({"", "Empty", "Empty name.", false, false, false, false, nullptr, silentRun, nullptr}));
    TEST_ASSERT_FALSE(S->addTool({nullptr, "Null", "Null name.", false, false, false, false, nullptr, silentRun, nullptr}));
    TEST_ASSERT_FALSE(S->addTool({"norun", "NoRun", "Missing run function.", false, false, false, false, nullptr, nullptr, nullptr}));
    TEST_ASSERT_EQUAL_MESSAGE(4, (int)S->toolCount(), "nothing registered by a refused definition");
    Resp r; rpc(r, "tools/list");
    TEST_ASSERT_EQUAL(4, (int)r.doc["result"]["tools"].size());
}
void test_tools_list_is_in_registration_order_with_schema_and_annotations() {
    build();
    Resp r; rpc(r, "tools/list");
    TEST_ASSERT_EQUAL(200, r.http);
    JsonArray t = r.doc["result"]["tools"];
    TEST_ASSERT_EQUAL_STRING("echo", t[0]["name"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("stream", t[1]["name"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("silent", t[2]["name"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("plain", t[3]["name"].as<const char*>());
    JsonObject e = t[0];
    TEST_ASSERT_EQUAL_STRING("Echo", e["title"].as<const char*>());
    JsonObject sc = e["inputSchema"];
    TEST_ASSERT_EQUAL_STRING("object", sc["type"].as<const char*>());
    TEST_ASSERT_FALSE(sc["additionalProperties"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("string", sc["properties"]["text"]["type"].as<const char*>());
    TEST_ASSERT_EQUAL(8, sc["properties"]["text"]["maxLength"].as<int>());
    TEST_ASSERT_TRUE(sc["properties"]["text"]["minimum"].isNull());
    TEST_ASSERT_EQUAL_STRING("integer", sc["properties"]["n"]["type"].as<const char*>());
    TEST_ASSERT_EQUAL(1, sc["properties"]["n"]["minimum"].as<int>());
    TEST_ASSERT_EQUAL(10, sc["properties"]["n"]["maximum"].as<int>());
    TEST_ASSERT_EQUAL(3, sc["properties"]["n"]["default"].as<int>());
    TEST_ASSERT_EQUAL_STRING("number", sc["properties"]["x"]["type"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("boolean", sc["properties"]["loud"]["type"].as<const char*>());
    TEST_ASSERT_FALSE(sc["properties"]["loud"]["default"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("object", sc["properties"]["opts"]["type"].as<const char*>());
    TEST_ASSERT_FALSE(sc["properties"]["opts"]["additionalProperties"].as<bool>());
    TEST_ASSERT_EQUAL(1, (int)sc["required"].size());
    TEST_ASSERT_EQUAL_STRING("text", sc["required"][0].as<const char*>());
    JsonObject a = e["annotations"];
    TEST_ASSERT_FALSE(a["readOnlyHint"].as<bool>());
    TEST_ASSERT_TRUE(a["destructiveHint"].as<bool>());
    TEST_ASSERT_FALSE(a["idempotentHint"].as<bool>());
    TEST_ASSERT_FALSE(a["openWorldHint"].as<bool>());
    JsonObject ro = t[1]["annotations"];
    TEST_ASSERT_TRUE(ro["readOnlyHint"].as<bool>());
    TEST_ASSERT_TRUE_MESSAGE(ro["destructiveHint"].isNull(), "a read-only tool carries no destructive/idempotent hints");
    TEST_ASSERT_TRUE(ro["idempotentHint"].isNull());
    TEST_ASSERT_TRUE(t[3]["annotations"]["openWorldHint"].as<bool>());
    TEST_ASSERT_EQUAL(0, (int)t[3]["inputSchema"]["properties"].size());
    TEST_ASSERT_TRUE(t[3]["inputSchema"]["required"].isNull());
}
void test_schemas_are_built_on_demand_only_for_the_tool_in_question() {
    build();
    TEST_ASSERT_EQUAL_MESSAGE(0, F.propsCalls, "registering a tool builds nothing");
    Resp r; rpc(r, "tools/list");
    TEST_ASSERT_EQUAL(1, F.propsCalls);
    Resp c; call(c, "plain");
    TEST_ASSERT_EQUAL_MESSAGE(1, F.propsCalls, "calling another tool does not build echo's schema");
    Resp e; call(e, "echo", "{\"text\":\"hi\"}");
    TEST_ASSERT_EQUAL(2, F.propsCalls);
}

// ---------------------------------------------------------------- protocol
void test_initialize_negotiates_the_version_and_reports_the_server_info() {
    build();
    Resp r; rpc(r, "initialize", "{\"protocolVersion\":\"2025-03-26\"}");
    TEST_ASSERT_EQUAL_STRING("2025-03-26", r.doc["result"]["protocolVersion"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("fake-device", r.doc["result"]["serverInfo"]["name"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("1.2.3", r.doc["result"]["serverInfo"]["version"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("Use the tools.", r.doc["result"]["instructions"].as<const char*>());
    TEST_ASSERT_FALSE(r.doc["result"]["capabilities"]["tools"]["listChanged"].as<bool>());
    Resp u; rpc(u, "initialize", "{\"protocolVersion\":\"1999-01-01\"}");
    TEST_ASSERT_EQUAL_STRING("2025-06-18", u.doc["result"]["protocolVersion"].as<const char*>());
    S->setInstanceName("bench");
    Resp i; rpc(i, "initialize");
    TEST_ASSERT_EQUAL_STRING("fake-device-bench", i.doc["result"]["serverInfo"]["name"].as<const char*>());
}
void test_ping_unknown_method_notification_and_malformed_requests() {
    build();
    Resp p; rpc(p, "ping");
    TEST_ASSERT_TRUE(p.doc["result"].is<JsonObject>());
    Resp m; rpc(m, "nope/never");
    TEST_ASSERT_EQUAL(-32601, rpcCode(m));
    Resp n; post(n, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}");
    TEST_ASSERT_EQUAL(202, n.http);
    TEST_ASSERT_TRUE(n.raw.empty());
    Resp bad; post(bad, "{nope");
    TEST_ASSERT_EQUAL(400, bad.http); TEST_ASSERT_EQUAL(-32700, rpcCode(bad));
    Resp batch; post(batch, "[{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"ping\"}]");
    TEST_ASSERT_EQUAL(400, batch.http); TEST_ASSERT_EQUAL(-32600, rpcCode(batch));
    Resp ver; post(ver, "{\"jsonrpc\":\"1.0\",\"id\":1,\"method\":\"ping\"}");
    TEST_ASSERT_EQUAL(-32600, rpcCode(ver));
    Resp nometh; post(nometh, "{\"jsonrpc\":\"2.0\",\"id\":1}");
    TEST_ASSERT_EQUAL(-32600, rpcCode(nometh));
    Resp resp; post(resp, "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":{}}");
    TEST_ASSERT_EQUAL(202, resp.http);
}

// ---------------------------------------------------------------- tools/call
void test_call_runs_the_handler_and_returns_text_and_structured_content() {
    build();
    Resp r; call(r, "echo", "{\"text\":\"hi\",\"n\":7}");
    TEST_ASSERT_EQUAL(200, r.http);
    TEST_ASSERT_EQUAL(1, F.echoCalls);
    TEST_ASSERT_EQUAL_STRING("hi", F.lastText.c_str());
    TEST_ASSERT_EQUAL(7, (int)F.lastN);
    TEST_ASSERT_FALSE(r.doc["result"]["isError"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("hi", r.doc["result"]["structuredContent"]["text"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("text", r.doc["result"]["content"][0]["type"].as<const char*>());
    JsonDocument t; deserializeJson(t, r.doc["result"]["content"][0]["text"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("say \"hi\"\n", t["quote"].as<const char*>());       // escaping survives the round trip
    TEST_ASSERT_EQUAL_STRING("2.0", r.doc["jsonrpc"].as<const char*>());
    TEST_ASSERT_EQUAL(1, r.doc["id"].as<int>());
}
void test_the_handler_decides_isError_and_ids_are_echoed_verbatim() {
    build();
    Resp r;
    rpc(r, "tools/call", "{\"name\":\"echo\",\"arguments\":{\"text\":\"bad\"}}", "\"abc\"");
    TEST_ASSERT_TRUE(r.doc["result"]["isError"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("abc", r.doc["id"].as<const char*>());
}
void test_replyStream_emits_the_same_value_in_text_and_structured_content() {
    build();
    Resp r; call(r, "stream");
    TEST_ASSERT_EQUAL(1, F.streamCalls);
    TEST_ASSERT_EQUAL(3, (int)r.doc["result"]["structuredContent"]["rows"].size());
    JsonDocument t; deserializeJson(t, r.doc["result"]["content"][0]["text"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("a\"b", t["rows"][2].as<const char*>());
    TEST_ASSERT_FALSE(r.doc["result"]["isError"].as<bool>());
}
void test_a_handler_that_never_replies_is_an_internal_error() {
    build();
    Resp r; call(r, "silent");
    TEST_ASSERT_EQUAL(-32603, rpcCode(r));
}
void test_unknown_tool_and_bad_params_are_invalid_params() {
    build();
    Resp a; call(a, "missing");
    TEST_ASSERT_EQUAL(-32602, rpcCode(a));
    TEST_ASSERT_TRUE(has(a.doc["error"]["message"].as<const char*>(), "Unknown tool: missing"));
    Resp b; rpc(b, "tools/call", "[]");
    TEST_ASSERT_EQUAL(-32602, rpcCode(b));
    Resp c; rpc(c, "tools/call", "{\"arguments\":{}}");
    TEST_ASSERT_EQUAL(-32602, rpcCode(c));
    Resp d; rpc(d, "tools/call", "{\"name\":\"plain\",\"arguments\":5}");
    TEST_ASSERT_EQUAL(-32602, rpcCode(d));
    TEST_ASSERT_EQUAL(0, F.echoCalls);
}
void test_arguments_are_validated_against_the_declared_schema_before_the_handler_runs() {
    build();
    const char* bad[] = {"{}", "{\"text\":5}", "{\"text\":null}", "{\"text\":\"123456789\"}", "{\"text\":\"a\",\"n\":\"x\"}", "{\"text\":\"a\",\"n\":1.5}",
                         "{\"text\":\"a\",\"x\":\"s\"}", "{\"text\":\"a\",\"loud\":1}", "{\"text\":\"a\",\"opts\":3}", "{\"text\":\"a\",\"opts\":{\"depth\":\"d\"}}",
                         "{\"text\":\"a\",\"opts\":{\"extra\":1}}", "{\"text\":\"a\",\"extra\":1}"};
    for (const char* b : bad) {
        Resp r; call(r, "echo", b);
        TEST_ASSERT_EQUAL_MESSAGE(-32602, rpcCode(r), b);
    }
    TEST_ASSERT_EQUAL_MESSAGE(0, F.echoCalls, "no handler ran");
    Resp ok; call(ok, "echo", "{\"text\":\"12345678\",\"n\":10,\"x\":0.5,\"loud\":true,\"opts\":{\"depth\":2}}");
    TEST_ASSERT_FALSE(ok.doc["result"]["isError"].as<bool>());
    Resp none; call(none, "plain");                       // arguments may be omitted when nothing is required
    TEST_ASSERT_TRUE(none.doc["result"]["structuredContent"]["ok"].as<bool>());
    Resp noArgObj; call(noArgObj, "plain", "{}");
    TEST_ASSERT_TRUE(noArgObj.doc["result"]["structuredContent"]["ok"].as<bool>());
}

// ---------------------------------------------------------------- heap guard
void test_heap_guard_refuses_with_503_before_executing_anything_except_the_exempt_tool() {
    build();
    size_t largest = 100000;
    S->setHeapGuard([&]() { return largest; }, 8192);
    Resp ok; call(ok, "echo", "{\"text\":\"a\"}");
    TEST_ASSERT_EQUAL(200, ok.http);
    largest = 4000;
    Resp r; call(r, "echo", "{\"text\":\"a\"}");
    TEST_ASSERT_EQUAL(503, r.http);
    TEST_ASSERT_EQUAL(-32000, rpcCode(r));
    TEST_ASSERT_TRUE(has(r.doc["error"]["message"].as<const char*>(), "low memory"));
    TEST_ASSERT_TRUE(has(r.doc["error"]["message"].as<const char*>(), "4000"));
    TEST_ASSERT_EQUAL_MESSAGE(1, F.echoCalls, "the refused call did not run");
    Resp l; rpc(l, "tools/list");
    TEST_ASSERT_EQUAL(503, l.http);
    Resp ex; call(ex, "plain");
    TEST_ASSERT_EQUAL(200, ex.http);
    TEST_ASSERT_TRUE(ex.doc["result"]["structuredContent"]["ok"].as<bool>());
    Resp other; call(other, "stream");
    TEST_ASSERT_EQUAL(503, other.http);
    Resp n; post(n, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}");
    TEST_ASSERT_EQUAL_MESSAGE(202, n.http, "notifications are never answered with an error");
    largest = 8192;
    Resp edge; call(edge, "echo", "{\"text\":\"a\"}");
    TEST_ASSERT_EQUAL_MESSAGE(200, edge.http, "exactly at the threshold is allowed");
}
void test_no_heap_guard_by_default_and_only_a_tool_that_declares_heapExempt_passes_it() {
    build();
    Resp r; call(r, "echo", "{\"text\":\"a\"}");
    TEST_ASSERT_EQUAL(200, r.http);
    S->setHeapGuard([]() { return (size_t)1; }, 8192);
    Resp g; call(g, "echo", "{\"text\":\"a\"}");
    TEST_ASSERT_EQUAL(503, g.http);
    Resp x; call(x, "plain");
    TEST_ASSERT_EQUAL_MESSAGE(200, x.http, "the exemption belongs to the tool definition");
    Resp s; call(s, "stream");
    TEST_ASSERT_EQUAL(503, s.http);
    Resp p; rpc(p, "tools/list");                              // the exemption is for tools/call of that tool only
    TEST_ASSERT_EQUAL(503, p.http);
    Resp other; rpc(other, "tools/call", "{\"name\":\"nope\"}");
    TEST_ASSERT_EQUAL(503, other.http);
}

// ---------------------------------------------------------------- a free-form map argument (config_set's `changes`)
static int mapCalls = 0;
static std::vector<Prop> mapProps(void*) { return {propMap("changes", true, "key -> value.")}; }
static void mapRun(void*, ToolCall& call) { mapCalls++; call.doc()["n"] = call.args["changes"].as<JsonObjectConst>().size(); call.reply(); }
void test_a_map_property_takes_any_key_with_a_scalar_value_and_says_so_in_its_schema() {
    build();
    mapCalls = 0;
    TEST_ASSERT_TRUE(S->addTool({"map", "Map", "Takes a map.", false, false, false, false, mapProps, mapRun, nullptr}));
    Resp l; rpc(l, "tools/list");
    JsonObject m = l.doc["result"]["tools"][4]["inputSchema"]["properties"]["changes"];
    TEST_ASSERT_EQUAL_STRING("object", m["type"].as<const char*>());
    JsonArray types = m["additionalProperties"]["type"];
    TEST_ASSERT_EQUAL(3, (int)types.size());
    TEST_ASSERT_EQUAL_STRING("string", types[0].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("integer", types[1].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("boolean", types[2].as<const char*>());
    TEST_ASSERT_EQUAL(1, m["minProperties"].as<int>());
    TEST_ASSERT_TRUE(m["properties"].isNull());
    Resp r; call(r, "map", "{\"changes\":{\"a\":\"x\",\"b\":5,\"c\":true}}");
    TEST_ASSERT_EQUAL_MESSAGE(3, r.doc["result"]["structuredContent"]["n"].as<int>(), r.raw.c_str());
    TEST_ASSERT_EQUAL(1, mapCalls);
    // the value type is the tool's business (it answers per key); the core still insists on an object
    Resp bad; call(bad, "map", "{\"changes\":[1]}");
    TEST_ASSERT_EQUAL(-32602, rpcCode(bad));
    TEST_ASSERT_EQUAL(1, mapCalls);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_add_tool_rejects_bad_definitions_and_duplicates);
    RUN_TEST(test_tools_list_is_in_registration_order_with_schema_and_annotations);
    RUN_TEST(test_schemas_are_built_on_demand_only_for_the_tool_in_question);
    RUN_TEST(test_initialize_negotiates_the_version_and_reports_the_server_info);
    RUN_TEST(test_ping_unknown_method_notification_and_malformed_requests);
    RUN_TEST(test_call_runs_the_handler_and_returns_text_and_structured_content);
    RUN_TEST(test_the_handler_decides_isError_and_ids_are_echoed_verbatim);
    RUN_TEST(test_replyStream_emits_the_same_value_in_text_and_structured_content);
    RUN_TEST(test_a_handler_that_never_replies_is_an_internal_error);
    RUN_TEST(test_unknown_tool_and_bad_params_are_invalid_params);
    RUN_TEST(test_arguments_are_validated_against_the_declared_schema_before_the_handler_runs);
    RUN_TEST(test_heap_guard_refuses_with_503_before_executing_anything_except_the_exempt_tool);
    RUN_TEST(test_no_heap_guard_by_default_and_only_a_tool_that_declares_heapExempt_passes_it);
    RUN_TEST(test_a_map_property_takes_any_key_with_a_scalar_value_and_says_so_in_its_schema);
    return UNITY_END();
}
