// identify (edc/identify.h): the blink pattern and its timer, the LED frame (identify over the normal LED, then back), the writer that only
// touches the LED on a change, the service (argument range, console line, result), the MCP tool and the console command.
#include <unity.h>
#include <ArduinoJson.h>
#include <string>
#include <vector>
#include "edc/console.h"
#include "edc/identify.h"

static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

struct FakeLed : ILedDriver {
    std::vector<LedColor> writes;
    void write(LedColor c) override { writes.push_back(c); }
};
static uint64_t gNow = 0;
static std::vector<std::string> gLines;
static IdentifyService* SVC;
static McpServer* S;

static void configure(bool led, LedKind kind = LedKind::Ws2812) {
    SVC->configure(led, kind, "a0:b1:c2:d3:e4:f5", "lamp-e4f5");
}
void setUp() {
    gNow = 1000;
    gLines.clear();
    delete S; delete SVC;
    SVC = new IdentifyService([]() { return gNow; }, [](const char* l) { gLines.push_back(l); });
    configure(true);
    S = new McpServer();
    S->setServerInfo("fake", "1", "");
}
void tearDown() {}

// ---------------------------------------------------------------- kinds
void test_led_kind_names() {
    TEST_ASSERT_EQUAL_STRING("active_high", ledKindName(LedKind::ActiveHigh));
    TEST_ASSERT_EQUAL_STRING("active_low", ledKindName(LedKind::ActiveLow));
    TEST_ASSERT_EQUAL_STRING("ws2812", ledKindName(LedKind::Ws2812));
}
void test_a_single_colour_led_is_on_for_any_colour_and_active_low_inverts() {
    TEST_ASSERT_TRUE(ledPinHigh(LedKind::ActiveHigh, LED_NORMAL_ON));
    TEST_ASSERT_FALSE(ledPinHigh(LedKind::ActiveHigh, LED_OFF));
    TEST_ASSERT_FALSE(ledPinHigh(LedKind::ActiveLow, LED_NORMAL_ON));
    TEST_ASSERT_TRUE(ledPinHigh(LedKind::ActiveLow, LED_OFF));
    TEST_ASSERT_TRUE(ledPinHigh(LedKind::ActiveHigh, LED_IDENTIFY));
}

// ---------------------------------------------------------------- the pattern: 3 fast blinks, then a pause
void test_the_pattern_is_three_fast_blinks_and_a_pause() {
    IdentifyBlinker b;
    b.start(0, 10);
    const bool want[] = {1, 0, 1, 0, 1, 0, 0, 0, 0, 0};   // 120 ms steps over one 1200 ms cycle
    for (int i = 0; i < 10; i++) TEST_ASSERT_EQUAL_MESSAGE(want[i], b.level(i * 120 + 60), std::to_string(i).c_str());
    for (int i = 0; i < 10; i++) TEST_ASSERT_EQUAL(want[i], b.level(IDENTIFY_CYCLE_MS * 3 + i * 120 + 60));   // and it repeats
}
void test_the_timer_runs_out_and_a_restart_extends_it() {
    IdentifyBlinker b;
    TEST_ASSERT_FALSE(b.active(0));
    b.start(1000, 10);
    TEST_ASSERT_TRUE(b.active(1000));
    TEST_ASSERT_TRUE(b.active(10999));
    TEST_ASSERT_FALSE(b.active(11000));
    TEST_ASSERT_FALSE(b.level(11060));
    b.start(5000, 10);                                    // restart: a fresh 10 s from now, pattern from its start
    TEST_ASSERT_TRUE(b.active(14999));
    TEST_ASSERT_FALSE(b.active(15000));
    TEST_ASSERT_TRUE(b.level(5060));
    b.stop();
    TEST_ASSERT_FALSE(b.active(6000));
}

// ---------------------------------------------------------------- the frame: identify over the normal LED, then back
void test_the_frame_is_white_blinks_while_identifying_then_the_normal_led() {
    IdentifyBlinker b;
    TEST_ASSERT_TRUE(ledFrame(b, 0, true) == LED_NORMAL_ON);
    TEST_ASSERT_TRUE(ledFrame(b, 0, false) == LED_OFF);
    b.start(0, 1);
    TEST_ASSERT_TRUE(ledFrame(b, 60, false) == LED_IDENTIFY);
    TEST_ASSERT_TRUE_MESSAGE(ledFrame(b, 180, true) == LED_OFF, "the gaps are dark even if the normal LED is on");
    TEST_ASSERT_TRUE_MESSAGE(ledFrame(b, 1000, true) == LED_NORMAL_ON, "after the time: normal behaviour");
    TEST_ASSERT_TRUE(LED_IDENTIFY.r == LED_IDENTIFY.g && LED_IDENTIFY.g == LED_IDENTIFY.b && LED_IDENTIFY.r > LED_NORMAL_ON.r);
}
void test_the_writer_touches_the_led_only_on_a_change() {
    FakeLed led;
    LedWriter w(led);
    w.show(LED_OFF);
    TEST_ASSERT_EQUAL_MESSAGE(1, (int)led.writes.size(), "the first frame is always written");
    w.show(LED_OFF);
    w.show(LED_OFF);
    TEST_ASSERT_EQUAL(1, (int)led.writes.size());
    w.show(LED_IDENTIFY);
    w.show(LED_IDENTIFY);
    w.show(LED_NORMAL_ON);
    TEST_ASSERT_EQUAL(3, (int)led.writes.size());
    TEST_ASSERT_TRUE(led.writes[1] == LED_IDENTIFY);
}
void test_the_service_drives_the_frame() {
    FakeLed led;
    LedWriter w(led);
    TEST_ASSERT_TRUE(SVC->frame(false) == LED_OFF);
    SVC->request(true, 2);
    gNow += 60;
    TEST_ASSERT_TRUE(SVC->frame(false) == LED_IDENTIFY);
    gNow += 2000;
    TEST_ASSERT_TRUE(SVC->frame(true) == LED_NORMAL_ON);
    TEST_ASSERT_FALSE(SVC->active());
}

// ---------------------------------------------------------------- the service
void test_a_request_starts_the_blink_and_prints_the_line() {
    IdentifyResult r = SVC->request(false, 0);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_TRUE(r.blinking);
    TEST_ASSERT_EQUAL(IDENTIFY_DEFAULT_S, r.seconds);
    TEST_ASSERT_TRUE(SVC->active());
    TEST_ASSERT_EQUAL(1, (int)gLines.size());
    TEST_ASSERT_EQUAL_STRING("[identify] a0:b1:c2:d3:e4:f5 lamp-e4f5 for 10 s", gLines[0].c_str());
    gNow += 9999;
    TEST_ASSERT_TRUE(SVC->active());
    gNow += 1;
    TEST_ASSERT_FALSE(SVC->active());
}
void test_a_second_request_restarts_the_timer() {
    SVC->request(true, 5);
    gNow += 4000;
    SVC->request(true, 5);
    gNow += 4000;
    TEST_ASSERT_TRUE(SVC->active());
    gNow += 1000;
    TEST_ASSERT_FALSE(SVC->active());
    TEST_ASSERT_EQUAL(2, (int)gLines.size());
}
void test_out_of_range_seconds_are_refused_and_start_nothing() {
    for (int64_t s : {(int64_t)0, (int64_t)-1, (int64_t)61, (int64_t)100000}) {
        IdentifyResult r = SVC->request(true, s);
        TEST_ASSERT_FALSE(r.ok);
        TEST_ASSERT_EQUAL_STRING("bad_argument", r.code);
    }
    TEST_ASSERT_FALSE(SVC->active());
    TEST_ASSERT_EQUAL(0, (int)gLines.size());
    TEST_ASSERT_TRUE(SVC->request(true, 1).ok);
    TEST_ASSERT_TRUE(SVC->request(true, 60).ok);
}
void test_no_led_is_not_an_error_and_still_prints_the_line() {
    configure(false);
    IdentifyResult r = SVC->request(true, 7);
    TEST_ASSERT_TRUE(r.ok);
    TEST_ASSERT_FALSE(r.blinking);
    TEST_ASSERT_FALSE(SVC->active());
    TEST_ASSERT_EQUAL(1, (int)gLines.size());
    TEST_ASSERT_EQUAL_STRING("[identify] a0:b1:c2:d3:e4:f5 lamp-e4f5 for 7 s (no LED on this board)", gLines[0].c_str());
}
void test_an_unknown_device_id_is_printed_as_unknown() {
    SVC->configure(true, LedKind::ActiveHigh, "", "lamp-e4f5");
    SVC->request(false, 0);
    TEST_ASSERT_EQUAL_STRING("[identify] unknown lamp-e4f5 for 10 s", gLines[0].c_str());
}

// ---------------------------------------------------------------- the MCP tool
struct Resp { std::string raw; JsonDocument doc; };
static void callTool(Resp& r, const std::string& args) {
    McpHttpResponse h = S->handlePost("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"identify\",\"arguments\":" + args + "}}");
    r.raw = h.body;
    TEST_ASSERT_FALSE_MESSAGE(deserializeJson(r.doc, h.body), h.body.c_str());
}
void test_identify_is_listed_read_only_with_its_argument() {
    TEST_ASSERT_TRUE(addIdentifyTool(*S, *SVC));
    TEST_ASSERT_FALSE_MESSAGE(addIdentifyTool(*S, *SVC), "registered once");
    McpHttpResponse h = S->handlePost("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}");
    JsonDocument d;
    deserializeJson(d, h.body);
    JsonObject t = d["result"]["tools"][0];
    TEST_ASSERT_EQUAL_STRING("identify", t["name"]);
    TEST_ASSERT_TRUE(t["annotations"]["readOnlyHint"].as<bool>());
    TEST_ASSERT_TRUE_MESSAGE(t["annotations"]["destructiveHint"].isNull(), "read-only: the core leaves out destructive / idempotent (MCP)");
    TEST_ASSERT_FALSE(t["annotations"]["openWorldHint"].as<bool>());
    JsonObject p = t["inputSchema"]["properties"]["seconds"];
    TEST_ASSERT_EQUAL_STRING("integer", p["type"]);
    TEST_ASSERT_EQUAL(1, p["minimum"].as<int>());
    TEST_ASSERT_EQUAL(60, p["maximum"].as<int>());
    TEST_ASSERT_EQUAL(10, p["default"].as<int>());
    TEST_ASSERT_TRUE(t["inputSchema"]["required"].isNull());
}
void test_the_tool_starts_the_blink_and_returns_the_kind() {
    addIdentifyTool(*S, *SVC);
    Resp r;
    callTool(r, "{\"seconds\":20}");
    JsonObject s = r.doc["result"]["structuredContent"];
    TEST_ASSERT_FALSE(r.doc["result"]["isError"].as<bool>());
    TEST_ASSERT_TRUE(s["blinking"].as<bool>());
    TEST_ASSERT_EQUAL(20, s["seconds"].as<int>());
    TEST_ASSERT_EQUAL_STRING("ws2812", s["led_kind"]);
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", s["device_id"]);
    TEST_ASSERT_EQUAL_STRING("lamp-e4f5", s["device_name"]);
    TEST_ASSERT_TRUE(SVC->active());
    callTool(r, "{}");
    TEST_ASSERT_EQUAL(10, r.doc["result"]["structuredContent"]["seconds"].as<int>());
}
void test_the_tool_without_an_led_says_so() {
    configure(false);
    addIdentifyTool(*S, *SVC);
    Resp r;
    callTool(r, "{}");
    JsonObject s = r.doc["result"]["structuredContent"];
    TEST_ASSERT_FALSE(r.doc["result"]["isError"].as<bool>());
    TEST_ASSERT_FALSE(s["blinking"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("no LED on this board", s["reason"]);
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", s["device_id"]);
    TEST_ASSERT_EQUAL_STRING("lamp-e4f5", s["device_name"]);
    TEST_ASSERT_EQUAL(1, (int)gLines.size());
}
void test_the_tool_refuses_out_of_range_seconds() {
    addIdentifyTool(*S, *SVC);
    Resp r;
    callTool(r, "{\"seconds\":\"x\"}");
    TEST_ASSERT_EQUAL(-32602, r.doc["error"]["code"].as<int>());   // the core checks the type
    for (const char* a : {"{\"seconds\":0}", "{\"seconds\":61}", "{\"seconds\":-5}"}) {
        callTool(r, a);
        TEST_ASSERT_TRUE_MESSAGE(r.doc["result"]["isError"].as<bool>(), a);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("bad_argument", r.doc["result"]["structuredContent"]["code"], a);
    }
    TEST_ASSERT_FALSE(SVC->active());
}

// ---------------------------------------------------------------- the console
void test_the_console_command_text() {
    TEST_ASSERT_TRUE(has(identifyConsoleCommand(*SVC, true, 15), "identify: blinking the ws2812 LED for 15 s"));
    TEST_ASSERT_TRUE(SVC->active());
    TEST_ASSERT_TRUE(has(identifyConsoleCommand(*SVC, true, 99), "error: identify seconds must be a whole number 1..60"));
    configure(false);
    TEST_ASSERT_TRUE(has(identifyConsoleCommand(*SVC, false, 0), "identify: no LED on this board (a0:b1:c2:d3:e4:f5 lamp-e4f5)"));
}
struct Host : IConsoleHost {
    std::vector<std::string> calls;
    std::string statusText() override { return ""; }
    void requestReboot() override {}
    void requestPortal() override {}
    void requestFactoryReset() override {}
    std::string identifyCommand(bool hasSeconds, int64_t seconds) override { calls.push_back(std::to_string(hasSeconds) + "|" + std::to_string(seconds)); return "ok"; }
};
struct MemStore : IConfigStore {
    bool load(CoreConfig&) override { return false; }
    bool save(const CoreConfig&) override { return true; }
    void erase() override {}
};
void test_the_console_parses_identify_and_its_seconds() {
    CoreConfig c; MemStore st; Host h;
    Console con(c, st, h);
    TEST_ASSERT_EQUAL_STRING("ok", con.handle("identify").c_str());
    TEST_ASSERT_EQUAL_STRING("ok", con.handle("IDENTIFY 30").c_str());
    TEST_ASSERT_EQUAL_STRING("ok", con.handle("identify 0").c_str());   // the range is the service's
    TEST_ASSERT_EQUAL(3, (int)h.calls.size());
    TEST_ASSERT_EQUAL_STRING("0|0", h.calls[0].c_str());
    TEST_ASSERT_EQUAL_STRING("1|30", h.calls[1].c_str());
    TEST_ASSERT_EQUAL_STRING("1|0", h.calls[2].c_str());
    TEST_ASSERT_TRUE(has(con.handle("identify abc"), "error: usage: identify [seconds]"));
    TEST_ASSERT_TRUE(has(con.handle("identify 1 2"), "error: usage: identify [seconds]"));
    TEST_ASSERT_TRUE(has(con.handle("identify 99999999999"), "error: usage: identify [seconds]"));
    TEST_ASSERT_EQUAL(3, (int)h.calls.size());
    TEST_ASSERT_TRUE(has(con.handle("help"), "identify [seconds]"));
}
void test_a_host_without_identify_says_so() {
    struct Bare : IConsoleHost {
        std::string statusText() override { return ""; }
        void requestReboot() override {}
        void requestPortal() override {}
        void requestFactoryReset() override {}
    };
    CoreConfig c; MemStore st; Bare h;
    Console con(c, st, h);
    TEST_ASSERT_EQUAL_STRING("error: identify not available", con.handle("identify").c_str());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_led_kind_names);
    RUN_TEST(test_a_single_colour_led_is_on_for_any_colour_and_active_low_inverts);
    RUN_TEST(test_the_pattern_is_three_fast_blinks_and_a_pause);
    RUN_TEST(test_the_timer_runs_out_and_a_restart_extends_it);
    RUN_TEST(test_the_frame_is_white_blinks_while_identifying_then_the_normal_led);
    RUN_TEST(test_the_writer_touches_the_led_only_on_a_change);
    RUN_TEST(test_the_service_drives_the_frame);
    RUN_TEST(test_a_request_starts_the_blink_and_prints_the_line);
    RUN_TEST(test_a_second_request_restarts_the_timer);
    RUN_TEST(test_out_of_range_seconds_are_refused_and_start_nothing);
    RUN_TEST(test_no_led_is_not_an_error_and_still_prints_the_line);
    RUN_TEST(test_an_unknown_device_id_is_printed_as_unknown);
    RUN_TEST(test_identify_is_listed_read_only_with_its_argument);
    RUN_TEST(test_the_tool_starts_the_blink_and_returns_the_kind);
    RUN_TEST(test_the_tool_without_an_led_says_so);
    RUN_TEST(test_the_tool_refuses_out_of_range_seconds);
    RUN_TEST(test_the_console_command_text);
    RUN_TEST(test_the_console_parses_identify_and_its_seconds);
    RUN_TEST(test_a_host_without_identify_says_so);
    return UNITY_END();
}
