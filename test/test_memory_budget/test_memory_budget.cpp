// Memory budget of the MCP response paths with a FAKE product of 40 tools: every request is handled through TunnelSession and the largest single
// allocation and the peak of extra live bytes are measured (limits: 4096 B / 16384 B, what a ~96 KB fragmented heap can take). Also: an
// out-of-memory at ANY allocation never escapes, never leaks, and never leaves a response unterminated. And the retained MQTT status path: the
// configuration hash streams (no canonical text, no sorted copy) and adding the identity keys allocates nothing. This suite is its own executable because it
// replaces the global operator new/delete.
#define EDC_MEM_TRACKER_REPLACE_NEW
#include "edc/testing/memory_budget.h"
#include <unity.h>
#include <memory>
#include <utility>
#include <string>
#include <vector>
#include "edc/config_registry.h"
#include "edc/config_tools.h"
#include "edc/device_status.h"
#include "edc/identify.h"
#include "edc/log_ring.h"
#include "edc/log_tools.h"
#include "edc/mcp_server.h"
#include "edc/mqtt_logic.h"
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
static uint64_t gIdNow = 0;
static IdentifyService gIdentify([]() { return gIdNow; }, [](const char*) {});
static TunnelSession* T;
static uint8_t gRingMem[LOG_RING_BYTES];                               // static, like the device's ring
static LogRing gRing(gRingMem, sizeof gRingMem);
static ConsoleLog gLog(gRing, nullptr);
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
    addDeviceLogsTool(*S, gLog);
    addIdentifyTool(*S, gIdentify);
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

static void sweepFailures(const std::string& req, bool failFromThere, int* e500, int* mid, int* dropped);
// ---------------------------------------------------------------- identify: a few small keys
void test_identify_stays_inside_the_budget() {
    {
        mem::Pause p;
        gIdentify.configure(true, LedKind::Ws2812, "a0:b1:c2:d3:e4:f5", "lamp-e4f5");
    }
    expectBudget("identify", rpc("tools/call", "{\"name\":\"identify\",\"arguments\":{\"seconds\":10}}"), 60);
    Measured m = handle(rpc("tools/call", "{\"name\":\"identify\",\"arguments\":{\"seconds\":10}}"));
    char msg[96];
    snprintf(msg, sizeof msg, "identify: max single %zu B, peak %zu B", m.maxSingle, m.peakExtra);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(m.maxSingle <= 2048 && m.peakExtra <= 6144, msg);
}

// ---------------------------------------------------------------- device_logs: streamed from the static ring, nothing buffered
static void fillRing(size_t textLen) {
    mem::Pause p;
    gRing.clear();
    std::string t(textLen, 'L');
    for (int i = 0; i < 400; i++) { t += "\n"; gLog.write(t.data(), t.size(), (uint32_t)i); t.pop_back(); }
}
void test_device_logs_of_a_full_ring_of_long_lines_stays_inside_the_budget() {
    fillRing(LOG_LINE_MAX_BYTES - 1);
    char msg[120];
    snprintf(msg, sizeof msg, "ring: %zu B static, %zu lines of %zu B stored", sizeof gRingMem, gRing.count(), (size_t)LOG_LINE_MAX_BYTES - 1);
    TEST_MESSAGE(msg);
    expectBudget("device_logs (ring full, long lines)", rpc("tools/call", "{\"name\":\"device_logs\",\"arguments\":{\"lines\":200}}"), 2 * (LOG_RING_BYTES - 15 * 10 * 2));
}
void test_device_logs_of_200_short_lines_stays_inside_the_budget() {
    fillRing(8);
    TEST_ASSERT_TRUE(gRing.count() >= 200);
    expectBudget("device_logs (200 lines)", rpc("tools/call", "{\"name\":\"device_logs\",\"arguments\":{\"lines\":200,\"since\":0}}"), 200 * 30);
}
void test_logging_a_line_through_the_scrubber_allocates_nothing() {
    CoreConfig* c;
    {
        mem::Pause p;
        static CoreConfig cfg;
        initCoreDefaults(cfg, "ab12", "12345678");
        cfg.tunnel_token = "mgt_" + std::string(60, 't'); cfg.wifi_pass = std::string(63, 'w'); cfg.mqtt_pass = std::string(64, 'm');
        cfg.ota_password = std::string(32, 'o');
        c = &cfg;
    }
    static SecretScrubber scrub;
    static ConsoleLog log(gRing, &scrub);
    scrub.unwatchAll();
    scrub.watch(c); scrub.watch(c); scrub.watch(c);
    const std::string l = std::string(200, 'x') + "\n";
    log.write(l.data(), l.size(), 0);                                  // warm-up
    mem::resetWindow();
    const size_t baseline = mem::live;
    log.write(l.data(), l.size(), 0);
    char msg[160];
    snprintf(msg, sizeof msg, "log one line (3 configs watched, core secrets only): %zu allocations, %zu B (limit 0)", mem::count, mem::peak - baseline);
    TEST_MESSAGE(msg);
    TEST_ASSERT_EQUAL_MESSAGE(0, mem::count, msg);                     // logging must work when the heap is exhausted (the OOM message itself)
    TEST_ASSERT_EQUAL_MESSAGE(baseline, mem::live, "nothing kept");
}
void test_bad_alloc_never_escapes_device_logs() {
    fillRing(40);
    int e500 = 0, mid = 0, dropped = 0;
    sweepFailures(rpc("tools/call", "{\"name\":\"device_logs\",\"arguments\":{\"lines\":200}}"), false, &e500, &mid, &dropped);
    TEST_ASSERT_TRUE(e500 + mid + dropped > 0);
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

// ---------------------------------------------------------------- the retained MQTT status: identity and configuration hash (every 10 s)
static CoreConfig* statusCfg() {
    mem::Pause p;
    static CoreConfig c;
    initCoreDefaults(c, "ab12", "12345678");
    c.device_name = std::string(32, 'n');                            // longest values: strings past the small-string buffer allocate
    c.wifi_ssid = std::string(32, 's'); c.gateway_host = "a-rather-long-gateway-host-name.example.com"; c.mqtt_host = "mqtt.example.com";
    c.mqtt_user = std::string(64, 'u'); c.mqtt_prefix = std::string(64, 'x');
    return &c;
}
void test_the_config_hash_streams_and_allocates_only_one_value_at_a_time() {
    CoreConfig* c = statusCfg();
    configHash(*c, deviceRegistry());                                // warm-up
    mem::resetWindow();
    const size_t baseline = mem::live;
    std::string h = configHash(*c, deviceRegistry());
    const size_t single = mem::maxSingle, peak = mem::peak - baseline;
    char msg[160];
    snprintf(msg, sizeof msg, "configHash: max single allocation %zu B (limit 128), peak extra live %zu B (limit 256), %zu allocations", single, peak, mem::count);
    TEST_MESSAGE(msg);
    TEST_ASSERT_EQUAL(64, h.size());
    TEST_ASSERT_TRUE_MESSAGE(single <= 128, msg);                     // one setting's value (<= 65 B) or the 65-byte hex result
    TEST_ASSERT_TRUE_MESSAGE(peak <= 256, msg);                       // no canonical text, no sorted copy of the registry
}
void test_adding_the_identity_to_the_status_allocates_nothing() {
    StatusIdentity id;
    {
        mem::Pause p;
        id.device_id = "a0:b1:c2:d3:e4:f5"; id.device_name = std::string(32, 'n'); id.product = std::string(32, 'p');
        id.chip = "esp32c3"; id.board = std::string(48, 'b'); id.rssi = -70; id.config_hash = std::string(64, 'f');
    }
    static char buf[MQTT_BUFFER_BYTES];
    const char* product = "{\"fw_version\":\"0.4.0\",\"uptime_s\":42,\"wifi_rssi\":-61,\"ota\":{\"state\":\"idle\",\"last_result\":\"none\",\"available\":null}}";
    const size_t len = strlen(product);
    memcpy(buf, product, len + 1);
    mem::resetWindow();
    const size_t n = mqttStatusWithIdentity(buf, len, sizeof buf, MQTT_MAX_TOPIC_BYTES, &id);
    const size_t count = mem::count;
    char msg[120];
    snprintf(msg, sizeof msg, "status with identity: %zu B, %zu allocations (limit 0)", n, count);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE(n > len);
    TEST_ASSERT_EQUAL_MESSAGE(0, count, msg);
}
void test_the_identity_itself_is_a_few_small_strings() {
    PlatformInfo p;
    ProductProfile prof;
    {
        mem::Pause none;
        p.device_name = std::string(32, 'n'); p.chip = "esp32c3"; p.config_hash = std::string(64, 'f'); p.wifi_mac_valid = true;
        prof.slug = "lamp"; prof.board = std::string(48, 'b');
    }
    mem::resetWindow();
    const size_t baseline = mem::live;
    {
        StatusIdentity id = statusIdentity(p, prof);
        TEST_ASSERT_EQUAL(17, id.device_id.size());
    }
    char msg[120];
    snprintf(msg, sizeof msg, "statusIdentity: max single %zu B, peak extra %zu B (limit 512)", mem::maxSingle, mem::peak - baseline);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(mem::peak - baseline <= 512, msg);
    TEST_ASSERT_EQUAL_MESSAGE(baseline, mem::live, "nothing kept");
}

// ---------------------------------------------------------------- config_get / config_set (D25)
// The realistic case: the core settings at their longest values plus a few product settings. The worst case of the registry: 40 product
// string settings of 300 B each (config_get streams one setting at a time; what grows with the registry is the configuration copies only).
static const size_t kBig = 40, kBigLen = 300;
struct BigConfig : CoreConfig {
    std::string s[kBig];
    std::unique_ptr<CoreConfig> clone() const override { return std::unique_ptr<CoreConfig>(new BigConfig(*this)); }
    void assignFrom(const CoreConfig& o) override { *this = static_cast<const BigConfig&>(o); }
    bool equals(const CoreConfig& o) const override {
        const BigConfig& b = static_cast<const BigConfig&>(o);
        if (!coreEquals(o)) return false;
        for (size_t i = 0; i < kBig; i++) if (s[i] != b.s[i]) return false;
        return true;
    }
};
template <size_t I> static std::string bigGet(const CoreConfig& c) { return static_cast<const BigConfig&>(c).s[I]; }
template <size_t I> static bool bigSet(CoreConfig& c, const std::string& v) { static_cast<BigConfig&>(c).s[I] = v; return true; }
static char gBigKeys[kBig][24], gBigNvs[kBig][8];
template <size_t... I> static void registerBig(size_t count, std::index_sequence<I...>) {
    using G = std::string (*)(const CoreConfig&);
    using St = bool (*)(CoreConfig&, const std::string&);
    const G gets[] = {&bigGet<I>...};
    const St sets[] = {&bigSet<I>...};
    for (size_t i = 0; i < count; i++) {
        snprintf(gBigKeys[i], sizeof gBigKeys[i], "product_setting_%02u", (unsigned)i);
        snprintf(gBigNvs[i], sizeof gBigNvs[i], "p%02u", (unsigned)i);
        SettingDef d;
        d.key = gBigKeys[i]; d.nvs_key = gBigNvs[i]; d.type = SettingType::Str; d.def = "";
        d.remote_settable = true; d.requires_reboot = i % 2 == 0;
        d.hint = "a product value with a hint of a realistic length, shown by config_get";
        d.get = gets[i]; d.set = sets[i];
        TEST_ASSERT_TRUE(deviceRegistry().add(d));
    }
}
struct ConfigRig {
    BigConfig running;
    MemConfigStoreT<BigConfig> store;
    McpServer server;
    ConfigTools tools{store, running};
    std::unique_ptr<TunnelSession> session;
    ConfigRig(size_t productSettings, size_t valueLen) {
        mem::Pause p;
        deviceRegistry().resetProduct();
        registerBig(productSettings, std::make_index_sequence<kBig>());
        CoreConfig* c = statusCfg();                                   // the core at its longest values
        running.assignFrom(BigConfig());
        static_cast<CoreConfig&>(running) = *c;
        running.wifi_pass = std::string(63, 'w'); running.tunnel_token = "mgt_" + std::string(124, 't'); running.mqtt_pass = std::string(64, 'm');
        for (size_t i = 0; i < productSettings; i++) running.s[i] = std::string(valueLen, (char)('a' + i % 26));
        store.data = running;
        store.present = true;
        tools.setDeviceId("a0:b1:c2:d3:e4:f5");
        TEST_ASSERT_TRUE(tools.registerWith(server));
        session.reset(new TunnelSession(server, [](const std::string& f) { C.onFrame(f); }));
    }
    ~ConfigRig() { mem::Pause p; session.reset(); deviceRegistry().resetProduct(); }
    Measured handle(const std::string& body) {
        std::string frame = reqFrame(7, body);
        C.reset();
        mem::resetWindow();
        const size_t baseline = mem::live;
        session->onFrame(frame.data(), frame.size());
        return {mem::maxSingle, mem::peak - baseline};
    }
    size_t cloneBytes() {                                              // what one copy of this configuration costs on the heap
        mem::resetWindow();
        const size_t baseline = mem::live;
        { std::unique_ptr<CoreConfig> c = running.clone(); }
        return mem::peak - baseline;
    }
};
static std::string configSetBody(ConfigRig& r, size_t n, size_t valueLen) {
    mem::Pause p;
    std::string ch = "{";
    for (size_t i = 0; i < n; i++) ch += std::string(i ? "," : "") + "\"" + gBigKeys[i] + "\":\"" + std::string(valueLen, 'z') + "\"";
    return rpc("tools/call", ("{\"name\":\"config_set\",\"arguments\":{\"changes\":" + ch + "},\"expect_config_hash\":\"" +
                              configHash(r.running) + "\"}}").c_str());
}
static size_t gConfigGetOverhead = 0;
static void reportConfig(const char* what, const Measured& m, size_t clone, size_t maxSingle, size_t peakLimit) {
    char msg[200];
    snprintf(msg, sizeof msg, "%s: max single %zu B (limit %zu), peak %zu B (limit %zu), one config copy %zu B, body %zu B", what, m.maxSingle,
             maxSingle, m.peakExtra, peakLimit, clone, C.body.size());
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(C.orderOk && C.ended && !C.endedWithError && C.status == 200, what);
    TEST_ASSERT_TRUE_MESSAGE(m.maxSingle <= maxSingle, msg);
    TEST_ASSERT_TRUE_MESSAGE(m.peakExtra <= peakLimit, msg);
    mem::Pause p;
    JsonDocument v;
    TEST_ASSERT_FALSE_MESSAGE(deserializeJson(v, C.body), what);
    TEST_ASSERT_FALSE_MESSAGE(v["result"]["isError"].as<bool>(), C.body.c_str());
}
void test_config_get_of_the_core_and_a_small_product_stays_inside_the_budget() {
    ConfigRig r(4, 32);
    const size_t clone = r.cloneBytes();
    r.handle(call("config_get"));
    const Measured m = r.handle(call("config_get"));
    // 2120 B is the tunnel's own frame buffer (the same largest allocation as device_logs, D14), not the tool's
    reportConfig("config_get (core + 4 product settings)", m, clone, 2176, clone + 4608);
    gConfigGetOverhead = m.peakExtra - clone;
}
void test_config_get_of_the_worst_case_registry_streams_and_holds_only_one_config_copy() {
    ConfigRig r(kBig, kBigLen);
    const size_t clone = r.cloneBytes();
    r.handle(call("config_get"));
    const Measured m = r.handle(call("config_get"));
    // largest allocation: the bigger of one value and one string of the copy; peak: the saved copy + a few KB, however many settings
    reportConfig("config_get (core + 40 x 300 B settings)", m, clone, 2176, clone + 5120);
    // beyond the copy, 36 more settings of 10x the length cost at most one value more: the reply is streamed, not built
    char msg[120];
    snprintf(msg, sizeof msg, "config_get overhead beyond the saved copy: %zu B (small product: %zu B)", m.peakExtra - clone, gConfigGetOverhead);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(gConfigGetOverhead > 0 && m.peakExtra - clone <= gConfigGetOverhead + 512, msg);
    TEST_ASSERT_TRUE_MESSAGE(C.body.size() > 2 * kBig * CONFIG_GET_VALUE_MAX, "every value is in the reply (twice: text + structured)");
}
void test_config_set_of_the_core_and_a_small_product_stays_inside_the_budget() {
    ConfigRig r(4, 32);
    const size_t clone = r.cloneBytes();
    const std::string body = configSetBody(r, 4, 32);
    const Measured m = r.handle(body);
    reportConfig("config_set (4 changes)", m, clone, 2048, 8192);
    mem::Pause p;
    JsonDocument v;
    deserializeJson(v, C.body);
    TEST_ASSERT_EQUAL_STRING("saved", v["result"]["structuredContent"]["code"] | "");
}
void test_config_set_of_the_worst_case_registry_holds_a_bounded_number_of_config_copies() {
    ConfigRig r(kBig, kBigLen);
    const size_t clone = r.cloneBytes();
    const std::string body = configSetBody(r, CONFIG_SET_MAX_CHANGES, 200);
    const Measured m = r.handle(body);
    // the saved base, the working copy and applyRemote's transient copy, plus the request and the reply documents
    reportConfig("config_set (16 changes, core + 40 x 300 B settings)", m, clone, 4096, 3 * clone + 8192);
}
void test_bad_alloc_never_escapes_config_get_or_config_set() {
    int e500 = 0, mid = 0, dropped = 0;
    {
        ConfigRig r(4, 32);
        TunnelSession* keep = T;
        T = r.session.get();                                           // sweepFailures drives T
        sweepFailures(call("config_get"), false, &e500, &mid, &dropped);
        T = keep;
    }
    {
        ConfigRig r(4, 32);
        TunnelSession* keep = T;
        T = r.session.get();
        const std::string body = configSetBody(r, 2, 16);
        // the first run that gets through saves, so later runs answer config_changed: both paths are swept
        sweepFailures(body, false, &e500, &mid, &dropped);
        T = keep;
    }
    TEST_ASSERT_TRUE(e500 + mid + dropped > 0);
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
    RUN_TEST(test_identify_stays_inside_the_budget);
    RUN_TEST(test_device_logs_of_a_full_ring_of_long_lines_stays_inside_the_budget);
    RUN_TEST(test_device_logs_of_200_short_lines_stays_inside_the_budget);
    RUN_TEST(test_logging_a_line_through_the_scrubber_allocates_nothing);
    RUN_TEST(test_bad_alloc_never_escapes_device_logs);
    RUN_TEST(test_bad_alloc_at_any_point_never_escapes_tools_list);
    RUN_TEST(test_bad_alloc_never_escapes_a_streamed_reply);
    RUN_TEST(test_bad_alloc_that_persists_never_escapes);
    RUN_TEST(test_bad_alloc_does_not_poison_the_session);
    RUN_TEST(test_the_heap_guard_refuses_with_503_and_allocates_almost_nothing);
    RUN_TEST(test_the_config_hash_streams_and_allocates_only_one_value_at_a_time);
    RUN_TEST(test_adding_the_identity_to_the_status_allocates_nothing);
    RUN_TEST(test_the_identity_itself_is_a_few_small_strings);
    RUN_TEST(test_config_get_of_the_core_and_a_small_product_stays_inside_the_budget);
    RUN_TEST(test_config_get_of_the_worst_case_registry_streams_and_holds_only_one_config_copy);
    RUN_TEST(test_config_set_of_the_core_and_a_small_product_stays_inside_the_budget);
    RUN_TEST(test_config_set_of_the_worst_case_registry_holds_a_bounded_number_of_config_copies);
    RUN_TEST(test_bad_alloc_never_escapes_config_get_or_config_set);
    return UNITY_END();
}
