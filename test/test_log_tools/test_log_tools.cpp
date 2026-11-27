// device_logs (edc/log_tools.h): the window logic (newest lines, polling with since without gaps, eviction, restart) and the tool over MCP.
#include <unity.h>
#include <ArduinoJson.h>
#include <cstring>
#include <string>
#include "edc/log_tools.h"

static uint8_t gMem[LOG_RING_BYTES];
static LogRing* R;
static ConsoleLog* L;
static McpServer* S;

void setUp() {
    delete S; delete L; delete R;
    R = new LogRing(gMem, sizeof gMem);
    L = new ConsoleLog(*R, nullptr);
    S = new McpServer();
    S->setServerInfo("fake", "1", "");
    TEST_ASSERT_TRUE(addDeviceLogsTool(*S, *L));
}
void tearDown() {}

static void logLines(int n, const char* prefix = "line") {
    for (int i = 0; i < n; i++) {
        char b[160];
        const int k = snprintf(b, sizeof b, "%s %d\n", prefix, i);
        L->write(b, (size_t)k, (uint32_t)(1000 + i));
    }
}
static ConsoleLog::Stats st(uint32_t first, uint32_t latest) { return {first, latest, first ? first - 1 : 0, first ? latest - first + 1 : 0}; }

// ================================================================ the window
void test_without_since_the_newest_lines_are_returned() {
    DeviceLogsWindow w = deviceLogsWindow(st(10, 100), false, 0, 50);
    TEST_ASSERT_EQUAL(51, w.from);
    TEST_ASSERT_EQUAL(100, w.to);
    TEST_ASSERT_EQUAL(10, w.first_seq);
    TEST_ASSERT_EQUAL(100, w.latest_seq);
    TEST_ASSERT_EQUAL(0, w.dropped);
    TEST_ASSERT_FALSE(w.more);
    w = deviceLogsWindow(st(90, 100), false, 0, 50);                  // fewer stored than asked for
    TEST_ASSERT_EQUAL(90, w.from);
    TEST_ASSERT_EQUAL(100, w.to);
}
void test_with_since_the_oldest_newer_lines_come_first_and_more_says_there_is_a_next_page() {
    DeviceLogsWindow w = deviceLogsWindow(st(10, 100), true, 20, 50);
    TEST_ASSERT_EQUAL(21, w.from);
    TEST_ASSERT_EQUAL(70, w.to);
    TEST_ASSERT_TRUE(w.more);
    TEST_ASSERT_EQUAL(0, w.dropped);
    w = deviceLogsWindow(st(10, 100), true, 70, 50);
    TEST_ASSERT_EQUAL(71, w.from);
    TEST_ASSERT_EQUAL(100, w.to);
    TEST_ASSERT_FALSE(w.more);
}
void test_polling_at_the_latest_seq_returns_nothing() {
    DeviceLogsWindow w = deviceLogsWindow(st(10, 100), true, 100, 50);
    TEST_ASSERT_TRUE(w.from > w.to);
    TEST_ASSERT_FALSE(w.more);
    TEST_ASSERT_EQUAL(0, w.dropped);
    TEST_ASSERT_FALSE(w.restarted);
}
void test_lines_evicted_since_the_last_poll_are_counted_as_dropped() {
    DeviceLogsWindow w = deviceLogsWindow(st(40, 100), true, 25, 50);
    TEST_ASSERT_EQUAL(14, w.dropped);                                  // 26..39 are gone
    TEST_ASSERT_EQUAL(40, w.from);
    TEST_ASSERT_EQUAL(89, w.to);
    TEST_ASSERT_TRUE(w.more);
    w = deviceLogsWindow(st(40, 100), true, 0, 200);                  // since=0: from the very first line of this boot
    TEST_ASSERT_EQUAL(39, w.dropped);
    TEST_ASSERT_EQUAL(40, w.from);
    TEST_ASSERT_EQUAL(100, w.to);
}
void test_a_since_beyond_the_latest_seq_means_the_device_restarted() {
    DeviceLogsWindow w = deviceLogsWindow(st(1, 30), true, 500, 50);
    TEST_ASSERT_TRUE(w.restarted);
    TEST_ASSERT_EQUAL(1, w.from);
    TEST_ASSERT_EQUAL(30, w.to);
    TEST_ASSERT_EQUAL(0, w.dropped);
}
void test_an_empty_ring_returns_nothing() {
    DeviceLogsWindow w = deviceLogsWindow(st(0, 0), false, 0, 50);
    TEST_ASSERT_TRUE(w.from > w.to);
    w = deviceLogsWindow(st(0, 0), true, 0, 50);
    TEST_ASSERT_TRUE(w.from > w.to);
    TEST_ASSERT_FALSE(w.restarted);
}

// ================================================================ the tool
struct Resp { int http = 0; std::string raw; JsonDocument doc; };
static void callTool(Resp& r, const std::string& args) {
    const std::string body = "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/call\",\"params\":{\"name\":\"device_logs\",\"arguments\":" + args + "}}";
    McpHttpResponse h = S->handlePost(body);
    r.http = h.status;
    r.raw = h.body;
    TEST_ASSERT_FALSE_MESSAGE(deserializeJson(r.doc, h.body), h.body.c_str());
}

void test_device_logs_is_listed_read_only_with_its_arguments() {
    McpHttpResponse h = S->handlePost("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"tools/list\"}");
    JsonDocument d;
    deserializeJson(d, h.body);
    JsonObject t = d["result"]["tools"][0];
    TEST_ASSERT_EQUAL_STRING("device_logs", t["name"]);
    TEST_ASSERT_TRUE(t["annotations"]["readOnlyHint"].as<bool>());
    TEST_ASSERT_FALSE(t["annotations"]["openWorldHint"].as<bool>());
    TEST_ASSERT_EQUAL(DEVICE_LOGS_MAX_LINES, t["inputSchema"]["properties"]["lines"]["maximum"].as<int>());
    TEST_ASSERT_EQUAL(DEVICE_LOGS_DEFAULT_LINES, t["inputSchema"]["properties"]["lines"]["default"].as<int>());
    TEST_ASSERT_EQUAL(0, t["inputSchema"]["properties"]["since"]["minimum"].as<int>());
    TEST_ASSERT_TRUE(t["inputSchema"]["required"].isNull());
    TEST_ASSERT_FALSE_MESSAGE(addDeviceLogsTool(*S, *L), "registered once");
}
void test_device_logs_returns_lines_oldest_first_with_seq_time_and_text() {
    logLines(80);
    Resp r;
    callTool(r, "{}");
    TEST_ASSERT_EQUAL(200, r.http);
    JsonObject s = r.doc["result"]["structuredContent"];
    TEST_ASSERT_FALSE(r.doc["result"]["isError"].as<bool>());
    TEST_ASSERT_EQUAL(1, s["first_seq"].as<int>());
    TEST_ASSERT_EQUAL(80, s["latest_seq"].as<int>());
    TEST_ASSERT_EQUAL(0, s["dropped"].as<int>());
    TEST_ASSERT_FALSE(s["more"].as<bool>());
    TEST_ASSERT_FALSE(s["restarted"].as<bool>());
    JsonArray lines = s["lines"];
    TEST_ASSERT_EQUAL(DEVICE_LOGS_DEFAULT_LINES, lines.size());
    TEST_ASSERT_EQUAL(31, lines[0]["seq"].as<int>());
    TEST_ASSERT_EQUAL(1030, lines[0]["ms"].as<int>());
    TEST_ASSERT_EQUAL_STRING("line 30", lines[0]["text"]);
    TEST_ASSERT_EQUAL(80, lines[49]["seq"].as<int>());
    // the text content is the same JSON
    JsonDocument t;
    TEST_ASSERT_FALSE(deserializeJson(t, r.doc["result"]["content"][0]["text"].as<const char*>()));
    TEST_ASSERT_EQUAL(80, t["lines"][49]["seq"].as<int>());
}
void test_polling_with_since_sees_every_line_exactly_once() {
    uint32_t since = 0, expect = 1;
    int total = 0;
    for (int round = 0; round < 6; round++) {
        logLines(37, "r");
        for (;;) {
            Resp r;
            callTool(r, "{\"since\":" + std::to_string(since) + ",\"lines\":20}");
            JsonObject s = r.doc["result"]["structuredContent"];
            TEST_ASSERT_EQUAL(0, s["dropped"].as<int>());
            for (JsonObject l : s["lines"].as<JsonArray>()) {
                TEST_ASSERT_EQUAL(expect, l["seq"].as<uint32_t>());
                expect++;
                total++;
                since = l["seq"];
            }
            if (!s["more"].as<bool>()) break;
        }
    }
    TEST_ASSERT_EQUAL(6 * 37, total);
}
void test_a_slow_poller_is_told_how_many_lines_it_missed() {
    logLines(10);
    for (int i = 0; i < 400; i++) logLines(1, "a fairly long console line to fill the ring quickly with text");
    Resp r;
    callTool(r, "{\"since\":10}");
    JsonObject s = r.doc["result"]["structuredContent"];
    const uint32_t first = s["first_seq"];
    TEST_ASSERT_TRUE(first > 11);
    TEST_ASSERT_EQUAL(first - 11, s["dropped"].as<uint32_t>());
    TEST_ASSERT_EQUAL(first, s["lines"][0]["seq"].as<uint32_t>());
}
void test_quotes_and_backslashes_in_a_line_stay_valid_json() {
    const char* l = "say \"hi\" C:\\path\n";
    L->write(l, strlen(l), 0);
    Resp r;
    callTool(r, "{}");
    TEST_ASSERT_EQUAL_STRING("say \"hi\" C:\\path", r.doc["result"]["structuredContent"]["lines"][0]["text"]);
}
void test_bad_arguments_are_refused() {
    Resp r;
    callTool(r, "{\"since\":\"x\"}");                                // the core checks the types
    TEST_ASSERT_EQUAL(-32602, r.doc["error"]["code"].as<int>());
    for (const char* a : {"{\"lines\":0}", "{\"lines\":201}", "{\"since\":-1}"}) {   // the tool checks the ranges (the core does not)
        callTool(r, a);
        TEST_ASSERT_TRUE_MESSAGE(r.doc["result"]["isError"].as<bool>(), a);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("bad_argument", r.doc["result"]["structuredContent"]["code"], a);
        TEST_ASSERT_TRUE_MESSAGE(r.doc["result"]["structuredContent"]["lines"].isNull(), a);
    }
}
void test_an_empty_log_is_an_empty_list() {
    Resp r;
    callTool(r, "{}");
    JsonObject s = r.doc["result"]["structuredContent"];
    TEST_ASSERT_EQUAL(0, s["lines"].as<JsonArray>().size());
    TEST_ASSERT_EQUAL(0, s["latest_seq"].as<int>());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_without_since_the_newest_lines_are_returned);
    RUN_TEST(test_with_since_the_oldest_newer_lines_come_first_and_more_says_there_is_a_next_page);
    RUN_TEST(test_polling_at_the_latest_seq_returns_nothing);
    RUN_TEST(test_lines_evicted_since_the_last_poll_are_counted_as_dropped);
    RUN_TEST(test_a_since_beyond_the_latest_seq_means_the_device_restarted);
    RUN_TEST(test_an_empty_ring_returns_nothing);
    RUN_TEST(test_device_logs_is_listed_read_only_with_its_arguments);
    RUN_TEST(test_device_logs_returns_lines_oldest_first_with_seq_time_and_text);
    RUN_TEST(test_polling_with_since_sees_every_line_exactly_once);
    RUN_TEST(test_a_slow_poller_is_told_how_many_lines_it_missed);
    RUN_TEST(test_quotes_and_backslashes_in_a_line_stay_valid_json);
    RUN_TEST(test_bad_arguments_are_refused);
    RUN_TEST(test_an_empty_log_is_an_empty_list);
    return UNITY_END();
}
