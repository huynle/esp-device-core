// ota_status / ota_check / ota_update on top of IOtaApi (a fake service). Moved from the device firmware's MCP tests.
#include <unity.h>
#include <ArduinoJson.h>
#include <cstring>
#include <string>
#include "edc/mcp_ota_tools.h"

static McpServer* S;
static OtaMcpTools* T;
void setUp() {
    delete S; delete T;
    S = new McpServer();
    T = new OtaMcpTools("1.2.3");
    S->setServerInfo("fake", "1", "");
    TEST_ASSERT_TRUE(T->registerWith(*S));
}
void tearDown() {}

struct Resp { int http = 0; std::string raw; JsonDocument doc; };
static void post(Resp& r, const std::string& body) {
    McpHttpResponse h = S->handlePost(body);
    r.http = h.status; r.raw = h.body;
    if (!h.body.empty()) deserializeJson(r.doc, h.body);
}
static void rpc(Resp& r, const char* method, const std::string& params = "", const char* id = "1") {
    std::string b = std::string("{\"jsonrpc\":\"2.0\",\"id\":") + id + ",\"method\":\"" + method + "\"";
    if (!params.empty()) b += ",\"params\":" + params;
    b += "}";
    post(r, b);
}
static void call(Resp& r, const char* tool, const std::string& args = "") {
    std::string p = std::string("{\"name\":\"") + tool + "\"";
    if (!args.empty()) p += ",\"arguments\":" + args;
    p += "}";
    rpc(r, "tools/call", p);
}
static bool contains(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }
static JsonObject okTool(Resp& r) {
    TEST_ASSERT_EQUAL(200, r.http);
    TEST_ASSERT_TRUE(r.doc["result"].is<JsonObject>());
    TEST_ASSERT_FALSE(r.doc["result"]["isError"].as<bool>());
    TEST_ASSERT_TRUE(r.doc["result"]["structuredContent"].is<JsonObject>());
    return r.doc["result"]["structuredContent"].as<JsonObject>();
}
static JsonObject errTool(Resp& r) {
    TEST_ASSERT_EQUAL(200, r.http);
    TEST_ASSERT_TRUE_MESSAGE(r.doc["result"].is<JsonObject>(), "business failures are tool results, not JSON-RPC errors");
    TEST_ASSERT_TRUE(r.doc["result"]["isError"].as<bool>());
    TEST_ASSERT_TRUE(r.doc["error"].isNull());
    return r.doc["result"]["structuredContent"].as<JsonObject>();
}
static int rpcCode(Resp& r) { return r.doc["error"]["code"] | 0; }
static std::string textOf(Resp& r) { return r.doc["result"]["content"][0]["text"].as<const char*>(); }
static JsonObject findTool(Resp& r, const char* name) {
    for (JsonObject t : r.doc["result"]["tools"].as<JsonArray>())
        if (strcmp(t["name"].as<const char*>(), name) == 0) return t;
    return JsonObject();
}

struct FakeOta : IOtaApi {
    OtaCallResult chk, upd;
    std::string status = "{\"state\":\"idle\",\"current_version\":\"0.4.0\"}";
    OtaOverview ov;
    int checks = 0, updates = 0;
    std::string lastVersion;
    bool lastForce = false, lastCheckForce = false;
    OtaCallResult check(bool force) override { checks++; lastCheckForce = force; return chk; }
    OtaCallResult update(const char* v, bool force) override { updates++; lastVersion = v ? v : "<null>"; lastForce = force; return upd; }
    size_t statusJson(char* out, size_t cap) const override {
        if (status.size() + 1 > cap) return 0;
        memcpy(out, status.c_str(), status.size() + 1);
        return status.size();
    }
    OtaOverview overview() const override { return ov; }
};
static void cp(char* dst, size_t cap, const char* src) { strncpy(dst, src, cap - 1); dst[cap - 1] = 0; }

void test_ota_tools_are_listed_with_the_documented_schemas_and_annotations() {
    Resp r;
    rpc(r, "tools/list");
    JsonObject st = findTool(r, "ota_status");
    JsonObject ck = findTool(r, "ota_check");
    JsonObject up = findTool(r, "ota_update");
    TEST_ASSERT_FALSE(st.isNull()); TEST_ASSERT_FALSE(ck.isNull()); TEST_ASSERT_FALSE(up.isNull());
    TEST_ASSERT_TRUE(st["annotations"]["readOnlyHint"].as<bool>());
    TEST_ASSERT_FALSE(st["annotations"]["openWorldHint"].as<bool>());
    TEST_ASSERT_FALSE(ck["annotations"]["readOnlyHint"].as<bool>());
    TEST_ASSERT_FALSE(ck["annotations"]["destructiveHint"].as<bool>());
    TEST_ASSERT_TRUE(ck["annotations"]["idempotentHint"].as<bool>());
    TEST_ASSERT_TRUE(ck["annotations"]["openWorldHint"].as<bool>());
    TEST_ASSERT_FALSE(up["annotations"]["readOnlyHint"].as<bool>());
    TEST_ASSERT_TRUE_MESSAGE(up["annotations"]["destructiveHint"].as<bool>(), "an install replaces the running firmware");
    TEST_ASSERT_FALSE(up["annotations"]["idempotentHint"].as<bool>());
    TEST_ASSERT_TRUE(up["annotations"]["openWorldHint"].as<bool>());
    TEST_ASSERT_EQUAL(0, st["inputSchema"]["properties"].size());
    TEST_ASSERT_EQUAL(0, ck["inputSchema"]["properties"].size());
    JsonObject v = up["inputSchema"]["properties"]["version"];
    TEST_ASSERT_EQUAL_STRING("string", v["type"].as<const char*>());
    TEST_ASSERT_EQUAL(32, v["maxLength"].as<int>());
    TEST_ASSERT_EQUAL(2, up["inputSchema"]["properties"].size());
    JsonObject f = up["inputSchema"]["properties"]["force"];
    TEST_ASSERT_EQUAL_STRING("boolean", f["type"].as<const char*>());
    TEST_ASSERT_FALSE_MESSAGE(f["default"].as<bool>(), "force defaults to false");
    TEST_ASSERT_TRUE(f["default"].is<bool>());
    TEST_ASSERT_EQUAL_STRING("retry a version that previously failed its self-test or rolled back on this device", f["description"].as<const char*>());
    TEST_ASSERT_EQUAL(1, up["inputSchema"]["required"].size());
    TEST_ASSERT_EQUAL_STRING("version", up["inputSchema"]["required"][0].as<const char*>());
    TEST_ASSERT_TRUE(contains(up["description"].as<const char*>(), "ota_check"));
    TEST_ASSERT_TRUE(contains(up["description"].as<const char*>(), "ota_status"));    // progress is read there
}
void test_ota_status_returns_the_service_status() {
    FakeOta f; T->setApi(&f);
    Resp r;
    call(r, "ota_status");
    JsonObject o = okTool(r);
    TEST_ASSERT_EQUAL_STRING("idle", o["state"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("0.4.0", o["current_version"].as<const char*>());
    TEST_ASSERT_EQUAL(0, f.checks); TEST_ASSERT_EQUAL(0, f.updates);
    JsonDocument t; deserializeJson(t, textOf(r));
    TEST_ASSERT_EQUAL_STRING("idle", t["state"].as<const char*>());                     // text and structuredContent carry the same value
}
void test_ota_tools_without_a_service_report_ota_unavailable() {
    for (const char* tool : {"ota_status", "ota_check"}) {
        Resp r;
        call(r, tool);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("ota_unavailable", errTool(r)["code"].as<const char*>(), tool);
    }
    Resp u;
    call(u, "ota_update", "{\"version\":\"0.4.1\"}");
    TEST_ASSERT_EQUAL_STRING("ota_unavailable", errTool(u)["code"].as<const char*>());
}
void test_ota_status_passes_a_worst_case_sized_status_through() {
    FakeOta f; T->setApi(&f);
    f.status = "{\"device_id\":\"a0:b1:c2:d3:e4:f5\",\"pad\":\"" + std::string(OTA_STATUS_JSON_MAX - 64, 'p') + "\"}";
    TEST_ASSERT_TRUE(f.status.size() > 768);                            // larger than the 0.5.0 buffer
    Resp r;
    call(r, "ota_status");
    JsonObject o = okTool(r);
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", o["device_id"].as<const char*>());
}
void test_ota_status_that_does_not_fit_is_an_error_not_a_truncated_document() {
    FakeOta f; f.status = std::string(2000, 'x'); T->setApi(&f);
    Resp r;
    call(r, "ota_status");
    JsonObject e = errTool(r);
    TEST_ASSERT_EQUAL_STRING("status_too_large", e["code"].as<const char*>());
}
void test_ota_check_reports_the_available_version_and_never_installs() {
    FakeOta f; T->setApi(&f);
    f.chk.ok = true; f.chk.code = "none"; f.chk.update_available = true; cp(f.chk.available, sizeof f.chk.available, "0.4.1");
    Resp r;
    call(r, "ota_check");
    JsonObject o = okTool(r);
    TEST_ASSERT_TRUE(o["update_available"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("0.4.1", o["available_version"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("none", o["code"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("1.2.3", o["current_version"].as<const char*>());
    TEST_ASSERT_EQUAL(1, f.checks);
    TEST_ASSERT_EQUAL_MESSAGE(0, f.updates, "ota_check never installs");
}
void test_ota_check_up_to_date_is_not_an_error_but_a_failed_verification_is() {
    FakeOta f; T->setApi(&f);
    f.chk.ok = false; f.chk.code = "not_newer";
    Resp a;
    call(a, "ota_check");
    JsonObject o = okTool(a);
    TEST_ASSERT_FALSE(o["update_available"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("not_newer", o["code"].as<const char*>());
    TEST_ASSERT_TRUE(o["available_version"].isNull());
    for (const char* bad : {"signature_invalid", "manifest_fetch_failed", "below_floor", "busy", "host_not_allowed"}) {
        f.chk.code = bad;
        Resp b;
        call(b, "ota_check");
        JsonObject e = errTool(b);
        TEST_ASSERT_EQUAL_STRING(bad, e["code"].as<const char*>());
        TEST_ASSERT_FALSE(e["update_available"].as<bool>());
    }
}
void test_ota_update_requires_an_exact_version_argument() {
    FakeOta f; T->setApi(&f);
    Resp a; call(a, "ota_update");
    TEST_ASSERT_EQUAL(-32602, rpcCode(a));
    Resp b; call(b, "ota_update", "{}");
    TEST_ASSERT_EQUAL(-32602, rpcCode(b));
    Resp c; call(c, "ota_update", "{\"version\":1}");
    TEST_ASSERT_EQUAL(-32602, rpcCode(c));
    Resp d; call(d, "ota_update", "{\"version\":null}");
    TEST_ASSERT_EQUAL(-32602, rpcCode(d));
    Resp e; call(e, "ota_update", "{\"version\":\"0.4.1\",\"latest\":true}");
    TEST_ASSERT_EQUAL(-32602, rpcCode(e));
    Resp e2; call(e2, "ota_update", "{\"version\":\"0.4.1\",\"force\":\"yes\"}");
    TEST_ASSERT_EQUAL_MESSAGE(-32602, rpcCode(e2), "force is a boolean");
    Resp g; call(g, "ota_update", "{\"version\":\"0.4.1-aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"}");
    TEST_ASSERT_EQUAL_MESSAGE(-32602, rpcCode(g), "longer than maxLength 32");
    TEST_ASSERT_EQUAL_MESSAGE(0, f.updates, "nothing reached the service");
    TEST_ASSERT_EQUAL(0, f.checks);
}
void test_ota_update_passes_the_exact_string_and_returns_started() {
    FakeOta f; T->setApi(&f);
    f.upd.ok = true; f.upd.code = "started"; cp(f.upd.available, sizeof f.upd.available, "0.4.1");
    Resp r;
    call(r, "ota_update", "{\"version\":\"0.4.1\"}");
    JsonObject o = okTool(r);
    TEST_ASSERT_TRUE(o["started"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("0.4.1", o["version"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("started", o["code"].as<const char*>());
    TEST_ASSERT_TRUE(contains(o["note"].as<const char*>(), "ota_status"));
    TEST_ASSERT_EQUAL(1, f.updates);
    TEST_ASSERT_EQUAL_STRING("0.4.1", f.lastVersion.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(0, f.checks, "the tool itself does not fetch anything: the download runs in the device loop");
}
void test_ota_update_forwards_the_callers_version_not_a_constant() {
    FakeOta f; T->setApi(&f);
    f.upd.ok = false; f.upd.code = "version_mismatch";
    for (const char* v : {"9.9.9", "0.4.1-beta.2", "1.0.0"}) {
        Resp r;
        call(r, "ota_update", std::string("{\"version\":\"") + v + "\"}");
        errTool(r);
        TEST_ASSERT_EQUAL_STRING(v, f.lastVersion.c_str());                    // whatever the caller typed reaches the service verbatim
    }
    f.upd.ok = true; f.upd.code = "started";
    Resp r;
    call(r, "ota_update", "{\"version\":\"7.7.7\"}");
    TEST_ASSERT_EQUAL_STRING("7.7.7", okTool(r)["version"].as<const char*>());
}
void test_ota_update_refusals_are_tool_errors_with_the_reason() {
    FakeOta f; T->setApi(&f);
    f.upd.ok = false; f.upd.code = "device_refused"; cp(f.upd.detail, sizeof f.upd.detail, "output_on");
    Resp a; call(a, "ota_update", "{\"version\":\"0.4.1\"}");
    JsonObject e = errTool(a);
    TEST_ASSERT_EQUAL_STRING("device_refused", e["code"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("output_on", e["detail"].as<const char*>());
    TEST_ASSERT_FALSE(e["started"].as<bool>());
    for (const char* c : {"version_mismatch", "version_required", "no_update_available", "busy"}) {
        f.upd.code = c; f.upd.detail[0] = 0;
        Resp b; call(b, "ota_update", "{\"version\":\"0.4.1\"}");
        TEST_ASSERT_EQUAL_STRING(c, errTool(b)["code"].as<const char*>());
    }
    Resp empty; call(empty, "ota_update", "{\"version\":\"\"}");
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)(empty.http == 200), "an empty version is a tool error from the service, not a transport error");
    TEST_ASSERT_TRUE(empty.doc["result"]["isError"].as<bool>());
}

void test_ota_update_force_is_passed_to_the_service_and_defaults_to_false() {
    FakeOta f; T->setApi(&f);
    f.upd.ok = true; f.upd.code = "started";
    Resp a; call(a, "ota_update", "{\"version\":\"0.4.1\"}");
    okTool(a);
    TEST_ASSERT_FALSE(f.lastForce);
    f.upd.forced = true;
    Resp b; call(b, "ota_update", "{\"version\":\"0.4.1\",\"force\":true}");
    JsonObject o = okTool(b);
    TEST_ASSERT_TRUE(f.lastForce);
    TEST_ASSERT_TRUE(o["forced"].as<bool>());
    Resp c; call(c, "ota_update", "{\"version\":\"0.4.1\",\"force\":false}");
    okTool(c);
    TEST_ASSERT_FALSE(f.lastForce);
    TEST_ASSERT_EQUAL(3, f.updates);
}
void test_a_rejected_version_is_explained_by_check_and_update() {
    FakeOta f; T->setApi(&f);
    f.chk.ok = false; f.chk.code = "rejected";
    Resp a; call(a, "ota_check");
    JsonObject e = errTool(a);
    TEST_ASSERT_EQUAL_STRING("rejected", e["code"].as<const char*>());
    TEST_ASSERT_TRUE(contains(e["hint"].as<const char*>(), "force"));
    TEST_ASSERT_FALSE_MESSAGE(f.lastCheckForce, "ota_check never forces");
    f.upd.ok = false; f.upd.code = "rejected";
    Resp b; call(b, "ota_update", "{\"version\":\"0.4.1\"}");
    JsonObject u = errTool(b);
    TEST_ASSERT_EQUAL_STRING("rejected", u["code"].as<const char*>());
    TEST_ASSERT_TRUE(contains(u["hint"].as<const char*>(), "self-test"));
    TEST_ASSERT_TRUE(contains(u["error"].as<const char*>(), "rejected"));
}
void test_registration_order_and_a_second_registration_is_refused() {
    Resp r; rpc(r, "tools/list");
    TEST_ASSERT_EQUAL(3, (int)r.doc["result"]["tools"].size());
    TEST_ASSERT_EQUAL_STRING("ota_status", r.doc["result"]["tools"][0]["name"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("ota_check", r.doc["result"]["tools"][1]["name"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("ota_update", r.doc["result"]["tools"][2]["name"].as<const char*>());
    OtaMcpTools again("1.2.3");
    TEST_ASSERT_FALSE(again.registerWith(*S));
    TEST_ASSERT_EQUAL(3, (int)S->toolCount());
}
void test_a_product_can_replace_the_descriptions() {
    McpServer s;
    OtaToolText txt;
    txt.status = "S-TEXT"; txt.check = "C-TEXT"; txt.update = "U-TEXT";
    OtaMcpTools t("1.0.0", txt);
    TEST_ASSERT_TRUE(t.registerWith(s));
    McpHttpResponse h = s.handlePost("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}");
    JsonDocument d; deserializeJson(d, h.body);
    TEST_ASSERT_EQUAL_STRING("S-TEXT", d["result"]["tools"][0]["description"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("C-TEXT", d["result"]["tools"][1]["description"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("U-TEXT", d["result"]["tools"][2]["description"].as<const char*>());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_ota_tools_are_listed_with_the_documented_schemas_and_annotations);
    RUN_TEST(test_ota_status_returns_the_service_status);
    RUN_TEST(test_ota_tools_without_a_service_report_ota_unavailable);
    RUN_TEST(test_ota_status_passes_a_worst_case_sized_status_through);
    RUN_TEST(test_ota_status_that_does_not_fit_is_an_error_not_a_truncated_document);
    RUN_TEST(test_ota_check_reports_the_available_version_and_never_installs);
    RUN_TEST(test_ota_check_up_to_date_is_not_an_error_but_a_failed_verification_is);
    RUN_TEST(test_ota_update_requires_an_exact_version_argument);
    RUN_TEST(test_ota_update_passes_the_exact_string_and_returns_started);
    RUN_TEST(test_ota_update_forwards_the_callers_version_not_a_constant);
    RUN_TEST(test_ota_update_refusals_are_tool_errors_with_the_reason);
    RUN_TEST(test_ota_update_force_is_passed_to_the_service_and_defaults_to_false);
    RUN_TEST(test_a_rejected_version_is_explained_by_check_and_update);
    RUN_TEST(test_registration_order_and_a_second_registration_is_refused);
    RUN_TEST(test_a_product_can_replace_the_descriptions);
    return UNITY_END();
}
