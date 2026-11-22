// Memory budget of the MCP response paths with a FAKE product of 40 tools: every request is handled through TunnelSession and the largest single
// allocation and the peak of extra live bytes are measured (limits: 4096 B / 16384 B, what a ~96 KB fragmented heap can take). Also: an
// out-of-memory at ANY allocation never escapes, never leaks, and never leaves a response unterminated. This suite is its own executable because it
// replaces the global operator new/delete.
#define EDC_MEM_TRACKER_REPLACE_NEW
#include "edc/testing/memory_budget.h"
#include <unity.h>
#include <memory>
#include <string>
#include <vector>
#include "edc/mcp_server.h"
#include "edc/tunnel_session.h"

static const size_t MAX_SINGLE = 4096, MAX_PEAK_EXTRA = 16384;

// ---------------------------------------------------------------- the fake product: many tools with real-sized schemas, and big streamed replies
static std::vector<Prop> bigProps(void*) {
    return {propNum("volts", true, "Target voltage in volts. A description of a realistic length so the schema is about as big as a real tool's one.", 0, 125),
            propInt("amps", true, "Target current in amps, same idea: realistic length.", 0, 22),
            propIntDef("lease_s", false, "Lease in seconds before the output is switched off automatically.", 5, 3600, 60),
            propObject("cutoffs", "Device-side stop conditions.", {propNum("max_voltage_v", false, "Stop above this.", 0, 126), propInt("max_time_s", false, "Stop after this.", 1, 86400)})};
}
static void bigRun(void*, ToolCall& call) { call.doc()["ok"] = true; call.reply(); }
static void rowsRun(void*, ToolCall& call) {
    call.replyStream([](ByteOut& out) {
        out.raw("{\"samples\":[");
        for (int i = 0; i < 200; i++) {
            JsonDocument row;
            JsonArray a = row.to<JsonArray>();
            a.add(i); a.add(i * 200); a.add(12.34); a.add(1.5); a.add(18.5); a.add(1);
            if (i) out.raw(",");
            serializeJson(row, out);
        }
        out.raw("]}");
    });
}
static McpServer* S;
static TunnelSession* T;
static Collector C;
static const size_t kTools = 40;
static std::vector<std::string> gNames;

void setUp() {
    mem::Pause p;
    delete T; delete S;
    S = new McpServer();
    S->setServerInfo("fake", "1.0.0", "A fake product for the memory budget.");
    gNames.clear();
    for (size_t i = 0; i < kTools; i++) gNames.push_back("tool_" + std::to_string(i));
    for (size_t i = 0; i < kTools; i++)
        S->addTool({gNames[i].c_str(), "A tool", "A description of a realistic length for a device tool: what it does, what it refuses, and what it returns.", false, i % 3 == 0, false, false, bigProps, bigRun, nullptr});
    S->addTool({"rows", "Rows", "Streams 200 rows.", true, false, false, false, nullptr, rowsRun, nullptr});
    C.reset();
    T = new TunnelSession(*S, [](const std::string& f) { C.onFrame(f); });
    mem::failAt = -1; mem::failFromThere = false;
}
void tearDown() { mem::failAt = -1; mem::failFromThere = false; }

static std::string reqFrame(uint64_t id, const std::string& jsonBody) {
    mem::Pause p;
    return "{\"t\":\"req\",\"id\":" + std::to_string(id) + ",\"m\":\"POST\",\"p\":\"/mcp\",\"h\":{},\"d\":\"" + base64Encode((const uint8_t*)jsonBody.data(), jsonBody.size()) + "\"}";
}
static std::string rpc(const char* method, const char* params = nullptr) {
    std::string s = std::string("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"") + method + "\"";
    if (params) s += std::string(",\"params\":") + params;
    return s + "}";
}
static std::string call(const char* tool) { return rpc("tools/call", (std::string("{\"name\":\"") + tool + "\",\"arguments\":{}}").c_str()); }
struct Measured { size_t maxSingle, peakExtra; };
static Measured handle(const std::string& body) {
    std::string frame = reqFrame(7, body);
    C.reset();
    mem::resetWindow();
    const size_t baseline = mem::live;
    T->onFrame(frame.data(), frame.size());
    return {mem::maxSingle, mem::peak - baseline};
}
static void expectBudget(const char* what, const std::string& body, size_t minBody) {
    handle(body);                                    // warm-up
    Measured m = handle(body);
    char msg[160];
    snprintf(msg, sizeof msg, "%s: max single allocation %zu B (limit %zu), peak extra live %zu B (limit %zu), body %zu B", what, m.maxSingle, MAX_SINGLE, m.peakExtra, MAX_PEAK_EXTRA, C.body.size());
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(C.orderOk && C.ended && !C.endedWithError && C.status == 200, what);
    TEST_ASSERT_TRUE_MESSAGE(C.body.size() >= minBody, what);
    TEST_ASSERT_TRUE_MESSAGE(m.maxSingle <= MAX_SINGLE, msg);
    TEST_ASSERT_TRUE_MESSAGE(m.peakExtra <= MAX_PEAK_EXTRA, msg);
    mem::Pause p;
    JsonDocument v;
    TEST_ASSERT_FALSE_MESSAGE(deserializeJson(v, C.body), what);
    TEST_ASSERT_EQUAL_STRING("2.0", v["jsonrpc"].as<const char*>());
}

void test_tools_list_of_40_tools_stays_inside_the_budget() { expectBudget("tools/list (40 tools)", rpc("tools/list"), 20000); }
void test_a_streamed_200_row_reply_stays_inside_the_budget() { expectBudget("rows (200)", call("rows"), 4000); }
void test_a_plain_tool_call_and_initialize_stay_inside_the_budget() {
    expectBudget("tool_0 call", call("tool_0"), 40);
    expectBudget("initialize", rpc("initialize", "{\"protocolVersion\":\"2025-06-18\"}"), 100);
}
void test_a_big_reply_spans_many_small_wire_frames() {
    handle(rpc("tools/list"));
    TEST_ASSERT_TRUE(C.orderOk && C.ended);
    TEST_ASSERT_TRUE_MESSAGE(C.dataFrames >= 10, "a 20+ KB reply must span many small data frames");
    TEST_ASSERT_TRUE_MESSAGE(C.maxFrame <= 3072, "one wire frame (base64 of a chunk plus envelope) stays under 3 KiB");
    TEST_ASSERT_TRUE(TunnelSession::kDefaultChunkBytes <= 2048 && TunnelSession::kDefaultChunkBytes >= 512);
    TEST_ASSERT_EQUAL_MESSAGE(0, TunnelSession::kDefaultChunkBytes % 3, "only the last frame carries base64 padding");
}
void test_the_registry_itself_is_a_few_pointers_per_tool_and_schemas_are_not_kept() {
    std::vector<const char*> names;
    for (int i = 0; i < 40; i++) names.push_back(i % 2 ? "an_odd_tool" : "an_even_tool");
    static const char* uniq[40];
    static char store[40][16];
    for (int i = 0; i < 40; i++) { snprintf(store[i], sizeof store[i], "t%d", i); uniq[i] = store[i]; }
    McpServer* s;
    {
        mem::Pause none;
        s = new McpServer();                                  // the object itself is not what is measured
    }
    mem::resetWindow();
    const size_t before = mem::live;
    for (int i = 0; i < 40; i++) TEST_ASSERT_TRUE(s->addTool({uniq[i], "T", "A description.", false, false, false, false, bigProps, bigRun, nullptr}));
    const size_t grown = mem::live - before;
    char msg[120];
    snprintf(msg, sizeof msg, "registry of 40 tools: %zu B live (%zu B per tool, capacity included)", grown, grown / 40);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(grown > 0, "the measurement must really see the registry (else this test proves nothing)");
    TEST_ASSERT_TRUE_MESSAGE(grown / 40 < 200, msg);          // a ToolDef, not a schema: the schema is built on demand
    {
        mem::Pause none;
        delete s;
    }
}

// ---------------------------------------------------------------- out of memory at ANY allocation
static void sweepFailures(const std::string& req, bool failFromThere, int* e500, int* mid, int* dropped) {
    handle(req);
    const size_t total = mem::count;
    TEST_ASSERT_TRUE(total > 3);
    for (size_t n = 1; n <= total + 2; n++) {
        std::string frame = reqFrame(7, req);
        C.reset();
        const size_t baseline = mem::live;
        mem::resetWindow();
        mem::failAt = (long)n;
        mem::failFromThere = failFromThere;
        bool escaped = false;
        try { T->onFrame(frame.data(), frame.size()); } catch (...) { escaped = true; }
        mem::failAt = -1;
        mem::failFromThere = false;
        char msg[120];
        snprintf(msg, sizeof msg, "failing allocation #%zu of %zu%s", n, total, failFromThere ? " (and all after)" : "");
        TEST_ASSERT_FALSE_MESSAGE(escaped, msg);                    // std::bad_alloc must never leave onFrame()
        TEST_ASSERT_EQUAL_MESSAGE(baseline, mem::live, msg);        // and nothing leaks
        TEST_ASSERT_TRUE_MESSAGE(C.orderOk, msg);
        if (!C.sawHead) { (*dropped)++; TEST_ASSERT_FALSE_MESSAGE(C.ended, msg); continue; }
        TEST_ASSERT_TRUE_MESSAGE(C.ended, msg);                     // a started response is always terminated
        if (C.endedWithError) { (*mid)++; continue; }
        mem::Pause p;
        JsonDocument v;
        TEST_ASSERT_FALSE_MESSAGE(deserializeJson(v, C.body), msg); // otherwise the body is complete valid JSON
        if (C.status == 500) (*e500)++;
        else TEST_ASSERT_EQUAL_MESSAGE(200, C.status, msg);
    }
}
void test_bad_alloc_at_any_point_never_escapes_tools_list() {
    int e500 = 0, mid = 0, dropped = 0;
    sweepFailures(rpc("tools/list"), false, &e500, &mid, &dropped);
    TEST_ASSERT_TRUE_MESSAGE(e500 > 0, "some failures must produce a graceful 500 response");
    TEST_ASSERT_TRUE_MESSAGE(mid > 0, "some failures hit after the head was sent: end frame with an error class");
}
void test_bad_alloc_never_escapes_a_streamed_reply() {
    int e500 = 0, mid = 0, dropped = 0;
    sweepFailures(call("rows"), false, &e500, &mid, &dropped);
    TEST_ASSERT_TRUE(e500 + mid + dropped > 0);
}
void test_bad_alloc_that_persists_never_escapes() {
    int e500 = 0, mid = 0, dropped = 0;
    sweepFailures(rpc("tools/list"), true, &e500, &mid, &dropped);   // memory stays exhausted: even the error reply may not fit
    TEST_ASSERT_TRUE(e500 + mid + dropped > 0);
}
void test_bad_alloc_does_not_poison_the_session() {
    int e500 = 0, mid = 0, dropped = 0;
    sweepFailures(call("tool_1"), false, &e500, &mid, &dropped);
    expectBudget("tools/list after the sweep", rpc("tools/list"), 20000);
}

// ---------------------------------------------------------------- the low-memory guard
void test_the_heap_guard_refuses_with_503_and_allocates_almost_nothing() {
    size_t largest = 1000;
    S->setHeapGuard([&largest]() { return largest; }, 8192);
    handle(rpc("tools/list"));
    TEST_ASSERT_EQUAL(503, C.status);
    TEST_ASSERT_TRUE(C.ended && C.orderOk);
    {
        mem::Pause p;
        JsonDocument v;
        TEST_ASSERT_FALSE(deserializeJson(v, C.body));
        TEST_ASSERT_EQUAL(-32000, v["error"]["code"].as<int>());
        TEST_ASSERT_TRUE(strstr(v["error"]["message"].as<const char*>(), "memory") != nullptr);
    }
    handle(call("tool_2"));
    TEST_ASSERT_EQUAL(503, C.status);
    largest = 9000;
    handle(rpc("tools/list"));
    TEST_ASSERT_EQUAL(200, C.status);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_tools_list_of_40_tools_stays_inside_the_budget);
    RUN_TEST(test_a_streamed_200_row_reply_stays_inside_the_budget);
    RUN_TEST(test_a_plain_tool_call_and_initialize_stay_inside_the_budget);
    RUN_TEST(test_a_big_reply_spans_many_small_wire_frames);
    RUN_TEST(test_the_registry_itself_is_a_few_pointers_per_tool_and_schemas_are_not_kept);
    RUN_TEST(test_bad_alloc_at_any_point_never_escapes_tools_list);
    RUN_TEST(test_bad_alloc_never_escapes_a_streamed_reply);
    RUN_TEST(test_bad_alloc_that_persists_never_escapes);
    RUN_TEST(test_bad_alloc_does_not_poison_the_session);
    RUN_TEST(test_the_heap_guard_refuses_with_503_and_allocates_almost_nothing);
    return UNITY_END();
}
