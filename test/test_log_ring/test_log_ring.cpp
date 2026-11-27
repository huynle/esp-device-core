// The console log ring (edc/log_ring.h): whole lines with sequence numbers in a fixed buffer, oldest evicted whole, long lines cut with a
// marker, printable ASCII only; the line assembler in front of it; and the secret scrubber, end to end with the console and the portal.
#include <unity.h>
#include <cstring>
#include <new>
#include <string>
#include <vector>
#include "edc/console.h"
#include "edc/log_ring.h"
#include "edc/portal.h"

void setUp() {
    deviceRegistry().resetProduct();
    deviceRegistry().profile().slug = "dev";
}
void tearDown() {}

static std::string line(const LogRing& r, uint32_t seq, uint32_t* ms = nullptr) {
    char b[LOG_LINE_MAX_BYTES + 8];
    size_t n = 0;
    uint32_t t = 0;
    if (!r.read(seq, b, sizeof b, &n, &t)) return "<none>";
    if (ms) *ms = t;
    return std::string(b, n);
}
static std::string all(const LogRing& r) {
    std::string s;
    for (uint32_t q = r.firstSeq(); q && q <= r.latestSeq(); q++) s += line(r, q) + "\n";
    return s;
}
static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

// ================================================================ LogRing
void test_an_empty_ring_has_no_lines() {
    static uint8_t mem[256];
    LogRing r(mem, sizeof mem);
    TEST_ASSERT_EQUAL(0, r.firstSeq());
    TEST_ASSERT_EQUAL(0, r.latestSeq());
    TEST_ASSERT_EQUAL(0, r.count());
    TEST_ASSERT_EQUAL_STRING("<none>", line(r, 1).c_str());
    TEST_ASSERT_EQUAL_STRING("<none>", line(r, 0).c_str());
}
void test_lines_get_increasing_sequence_numbers_and_keep_their_time() {
    static uint8_t mem[256];
    LogRing r(mem, sizeof mem);
    TEST_ASSERT_EQUAL(1, r.append("first", 5, 100));
    TEST_ASSERT_EQUAL(2, r.append("second", 6, 200));
    TEST_ASSERT_EQUAL(1, r.firstSeq());
    TEST_ASSERT_EQUAL(2, r.latestSeq());
    uint32_t ms = 0;
    TEST_ASSERT_EQUAL_STRING("first", line(r, 1, &ms).c_str());
    TEST_ASSERT_EQUAL(100, ms);
    TEST_ASSERT_EQUAL_STRING("second", line(r, 2, &ms).c_str());
    TEST_ASSERT_EQUAL(200, ms);
    TEST_ASSERT_EQUAL_STRING("<none>", line(r, 3).c_str());
}
void test_the_oldest_lines_are_evicted_whole_and_the_buffer_is_never_exceeded() {
    static uint8_t mem[200];
    LogRing r(mem, sizeof mem);
    for (int i = 1; i <= 100; i++) {
        char b[40];
        const int n = snprintf(b, sizeof b, "line number %d with some text", i);
        TEST_ASSERT_EQUAL(i, r.append(b, (size_t)n, (uint32_t)i));
        TEST_ASSERT_TRUE(r.usedBytes() <= r.capacity());
        // every stored line reads back exactly (none is half overwritten)
        for (uint32_t q = r.firstSeq(); q <= r.latestSeq(); q++) {
            char want[40];
            snprintf(want, sizeof want, "line number %u with some text", (unsigned)q);
            TEST_ASSERT_EQUAL_STRING(want, line(r, q).c_str());
        }
    }
    TEST_ASSERT_EQUAL(100, r.latestSeq());
    TEST_ASSERT_TRUE(r.count() >= 4 && r.count() < 10);
    TEST_ASSERT_EQUAL(r.latestSeq() - r.count() + 1, r.firstSeq());
    TEST_ASSERT_EQUAL(100 - r.count(), r.evicted());
    TEST_ASSERT_EQUAL_STRING("<none>", line(r, r.firstSeq() - 1).c_str());
}
void test_a_line_longer_than_the_cap_is_cut_with_a_marker() {
    static uint8_t mem[LOG_RING_BYTES];
    LogRing r(mem, sizeof mem);
    std::string big(LOG_LINE_MAX_BYTES + 50, 'x');
    r.append(big.data(), big.size(), 0);
    const std::string got = line(r, 1);
    TEST_ASSERT_EQUAL(LOG_LINE_MAX_BYTES, got.size());
    TEST_ASSERT_EQUAL_STRING(LOG_TRUNC_MARKER, got.substr(got.size() - strlen(LOG_TRUNC_MARKER)).c_str());
    std::string exact(LOG_LINE_MAX_BYTES, 'y');                       // exactly the cap: kept as it is
    r.append(exact.data(), exact.size(), 0);
    TEST_ASSERT_EQUAL_STRING(exact.c_str(), line(r, 2).c_str());
    r.append("short", 5, 0, true);                                     // the caller says it was cut
    TEST_ASSERT_EQUAL_STRING((std::string("short") + LOG_TRUNC_MARKER).c_str(), line(r, 3).c_str());
}
void test_a_ring_too_small_for_a_line_keeps_what_fits() {
    static uint8_t mem[64];
    LogRing r(mem, sizeof mem);
    std::string big(200, 'z');
    TEST_ASSERT_EQUAL(1, r.append(big.data(), big.size(), 0));
    TEST_ASSERT_TRUE(r.usedBytes() <= sizeof mem);
    const std::string got = line(r, 1);
    TEST_ASSERT_TRUE(got.size() > 10);
    TEST_ASSERT_TRUE(has(got, LOG_TRUNC_MARKER));
}
void test_control_and_non_ascii_bytes_are_stored_as_printable_ascii() {
    static uint8_t mem[256];
    LogRing r(mem, sizeof mem);
    const char raw[] = {'a', '\t', 'b', '\x01', '\x1b', 'c', (char)0xC3, (char)0xA9, '\x7f', '"', '\\', 0};
    r.append(raw, sizeof raw - 1, 0);
    TEST_ASSERT_EQUAL_STRING("a b??c???\"\\", line(r, 1).c_str());
}
void test_read_cuts_to_the_callers_buffer() {
    static uint8_t mem[256];
    LogRing r(mem, sizeof mem);
    r.append("0123456789", 10, 0);
    char b[5];
    size_t n = 0;
    uint32_t ms = 0;
    TEST_ASSERT_TRUE(r.read(1, b, sizeof b, &n, &ms));
    TEST_ASSERT_EQUAL(4, n);
    TEST_ASSERT_EQUAL_STRING("0123", b);
}

// ================================================================ ConsoleLog: bytes in any pieces -> lines
void test_console_bytes_are_assembled_into_lines() {
    static uint8_t mem[1024];
    LogRing r(mem, sizeof mem);
    ConsoleLog log(r, nullptr);
    log.write("[boot] dev", 10, 5);
    log.write("ice fw 1.0\r\n\n[tun", 17, 6);
    log.write("nel] up\n", 8, 7);
    log.write("partial", 7, 8);
    TEST_ASSERT_EQUAL(2, r.count());                                   // the empty line is not stored, the partial one not yet
    TEST_ASSERT_EQUAL_STRING("[boot] device fw 1.0", line(r, 1).c_str());
    TEST_ASSERT_EQUAL_STRING("[tunnel] up", line(r, 2).c_str());
    log.flush(9);
    TEST_ASSERT_EQUAL_STRING("partial", line(r, 3).c_str());
    log.flush(10);
    TEST_ASSERT_EQUAL(3, r.count());
    const ConsoleLog::Stats s = log.stats();
    TEST_ASSERT_EQUAL(1, s.first_seq);
    TEST_ASSERT_EQUAL(3, s.latest_seq);
    TEST_ASSERT_EQUAL(3, s.count);
}
void test_a_long_console_line_is_cut_once_and_the_rest_dropped() {
    static uint8_t mem[2048];
    LogRing r(mem, sizeof mem);
    ConsoleLog log(r, nullptr);
    std::string big(LOG_LINE_MAX_BYTES * 2, 'q');
    log.write(big.data(), big.size(), 0);
    log.write("\nnext\n", 6, 0);
    TEST_ASSERT_EQUAL(2, r.count());
    TEST_ASSERT_TRUE(has(line(r, 1), LOG_TRUNC_MARKER));
    TEST_ASSERT_EQUAL(LOG_LINE_MAX_BYTES, line(r, 1).size());
    TEST_ASSERT_EQUAL_STRING("next", line(r, 2).c_str());
}
static int gLocks = 0, gUnlocks = 0;
void test_the_lock_hooks_wrap_every_access() {
    static uint8_t mem[256];
    LogRing r(mem, sizeof mem);
    ConsoleLog log(r, nullptr);
    gLocks = gUnlocks = 0;
    log.setLock([](void*) { gLocks++; }, [](void*) { gUnlocks++; }, nullptr);
    log.write("a\n", 2, 0);
    log.stats();
    char b[8];
    size_t n;
    uint32_t ms;
    log.read(1, b, sizeof b, &n, &ms);
    TEST_ASSERT_TRUE(gLocks >= 3);
    TEST_ASSERT_EQUAL(gLocks, gUnlocks);
}

// ================================================================ secrets never enter the ring
static const char* WIFI = "wifiSECRET-xyz123";
static const char* TOKEN = "mgt_TOKENSECRET_abcdef0123456789";
static const char* MQTTPW = "mqttSECRET-pw";
static const char* OTAPW = "otaSECRET-pw";
static const char* PIN = "73190284";
static bool leaks(const std::string& s) {
    for (const char* x : {WIFI, TOKEN, MQTTPW, OTAPW, PIN}) if (has(s, x)) return true;
    return false;
}
static CoreConfig configured() {
    CoreConfig c;
    initCoreDefaults(c, "1a2b", PIN);
    c.wifi_ssid = "HomeNet"; c.wifi_pass = WIFI; c.gateway_host = "gw.example.org"; c.tunnel_token = TOKEN;
    c.mqtt_enabled = true; c.mqtt_host = "10.0.0.2"; c.mqtt_user = "mu"; c.mqtt_pass = MQTTPW; c.ota_password = OTAPW;
    return c;
}

void test_the_scrubber_masks_every_secret_value_of_the_watched_configs() {
    CoreConfig c = configured();
    SecretScrubber s;
    TEST_ASSERT_TRUE(s.watch(&c));
    char b[300];
    const int n = snprintf(b, sizeof b, "token=%s wifi=%s mqtt=%s ota=%s pin=%s again %s|", TOKEN, WIFI, MQTTPW, OTAPW, PIN, TOKEN);
    const size_t m = s.scrub(b, (size_t)n, sizeof b, false);
    const std::string out(b, m);
    TEST_ASSERT_FALSE_MESSAGE(leaks(out), out.c_str());
    TEST_ASSERT_EQUAL_STRING("token=*** wifi=*** mqtt=*** ota=*** pin=*** again ***|", out.c_str());
}
void test_the_scrubber_follows_changes_and_watches_several_configs() {
    CoreConfig boot = configured(), work = configured();
    SecretScrubber s;
    s.watch(&boot);
    s.watch(&work);
    work.wifi_pass = "a-new-password-typed-at-the-console";             // changed in the console copy only, not saved
    char b[200];
    int n = snprintf(b, sizeof b, "%s %s", WIFI, work.wifi_pass.c_str());
    TEST_ASSERT_EQUAL_STRING("*** ***", std::string(b, s.scrub(b, (size_t)n, sizeof b, false)).c_str());
}
void test_short_secret_values_and_ordinary_text_are_left_alone() {
    CoreConfig c = configured();
    c.mqtt_pass = "abc";                                                 // shorter than SECRET_SCRUB_MIN_LEN: not searched for
    SecretScrubber s;
    s.watch(&c);
    char b[64];
    const int n = snprintf(b, sizeof b, "abc HomeNet gw.example.org");
    TEST_ASSERT_EQUAL_STRING("abc HomeNet gw.example.org", std::string(b, s.scrub(b, (size_t)n, sizeof b, false)).c_str());
}
void test_a_product_secret_is_masked_too() {
    SettingDef d;
    d.key = "api_key"; d.nvs_key = "apik"; d.type = SettingType::Str; d.def = ""; d.secret = true;
    static std::string gKey;
    d.get = [](const CoreConfig&) { return gKey; };
    d.set = [](CoreConfig&, const std::string& v) { gKey = v; return true; };
    TEST_ASSERT_TRUE(deviceRegistry().add(d));
    gKey = "product-api-key-42";
    CoreConfig c = configured();
    SecretScrubber s;
    s.watch(&c);
    char b[64];
    const int n = snprintf(b, sizeof b, "key %s.", gKey.c_str());
    TEST_ASSERT_EQUAL_STRING("key ***.", std::string(b, s.scrub(b, (size_t)n, sizeof b, false)).c_str());
}
void test_a_cut_line_never_ends_in_the_start_of_a_secret() {
    CoreConfig c = configured();
    SecretScrubber s;
    s.watch(&c);
    static uint8_t mem[2048];
    LogRing r(mem, sizeof mem);
    ConsoleLog log(r, &s);
    // a line so long that the cut falls inside the token, for every possible split point
    for (size_t at = 1; at < strlen(TOKEN); at++) {
        std::string l(LOG_LINE_MAX_BYTES - at, '.');
        l += TOKEN;
        l += " tail\n";
        log.write(l.data(), l.size(), 0);
        const std::string got = line(r, r.latestSeq());
        TEST_ASSERT_TRUE_MESSAGE(has(got, LOG_TRUNC_MARKER), got.c_str());
        const std::string before = got.substr(0, got.size() - strlen(LOG_TRUNC_MARKER));
        for (size_t k = 1; k <= strlen(TOKEN) && k <= before.size(); k++)
            TEST_ASSERT_FALSE_MESSAGE(before.compare(before.size() - k, k, TOKEN, k) == 0, got.c_str());
        TEST_ASSERT_FALSE(has(got, TOKEN));
    }
}
void test_a_secret_that_reaches_the_log_is_masked_on_the_way_in() {
    CoreConfig c = configured();
    SecretScrubber s;
    s.watch(&c);
    static uint8_t mem[1024];
    LogRing r(mem, sizeof mem);
    ConsoleLog log(r, &s);
    const std::string bad = std::string("[debug] connecting with ") + TOKEN + " and " + WIFI + "\n";
    for (size_t i = 0; i < bad.size(); i++) log.write(&bad[i], 1, 0);   // one byte at a time: the secret is never split in the ring
    TEST_ASSERT_EQUAL_STRING("[debug] connecting with *** and ***", line(r, 1).c_str());
}

void test_every_core_secret_has_a_by_reference_accessor_so_masking_allocates_nothing() {
    CoreConfig c = configured();
    for (const SettingDef& d : deviceRegistry().all()) {
        if (!d.secret) continue;
        TEST_ASSERT_NOT_NULL_MESSAGE(d.ref, d.key);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(d.get(c).c_str(), d.ref(c)->c_str(), d.key);
    }
}
void test_a_secret_that_cannot_be_read_drops_the_line_instead_of_risking_it() {
    SettingDef d;
    d.key = "api_key"; d.nvs_key = "apik"; d.type = SettingType::Str; d.def = ""; d.secret = true;
    d.get = [](const CoreConfig&) -> std::string { throw std::bad_alloc(); };
    d.set = [](CoreConfig&, const std::string&) { return true; };
    TEST_ASSERT_TRUE(deviceRegistry().add(d));
    CoreConfig c = configured();
    SecretScrubber s;
    s.watch(&c);
    static uint8_t mem[512];
    LogRing r(mem, sizeof mem);
    ConsoleLog log(r, &s);
    const char* l = "[tunnel] out of memory, maybe with a secret in it\n";
    log.write(l, strlen(l), 0);                                       // must not throw
    TEST_ASSERT_EQUAL(1, r.count());
    TEST_ASSERT_EQUAL_STRING(LOG_SCRUB_FAILED_TEXT, line(r, 1).c_str());
}

// ---- end to end: what the runtime prints for the console and the portal goes through ConsoleLog; no secret may reach the ring ----
struct Host : IConsoleHost {
    std::string statusText() override { return "device=dev-1a2b fw=1.0 mode=normal\nwifi=connected ip=10.0.0.5 rssi=-60 tunnel=up"; }
    void requestReboot() override {}
    void requestPortal() override {}
    void requestFactoryReset() override {}
};
using MemConfigStore = MemConfigStoreT<CoreConfig>;
static void print(ConsoleLog& log, const std::string& s) {         // what DeviceRuntime does with a console reply: the text, then CRLF
    log.write(s.data(), s.size(), 0);
    log.write("\r\n", 2, 0);
}
void test_console_and_portal_output_never_puts_a_secret_in_the_ring() {
    CoreConfig boot = configured(), work = configured(), portalCfg = configured();
    MemConfigStore store;
    Host host;
    SecretScrubber s;
    s.watch(&boot); s.watch(&work); s.watch(&portalCfg);
    static uint8_t mem[LOG_RING_BYTES];
    LogRing r(mem, sizeof mem);
    ConsoleLog log(r, &s);
    Console con(work, store, host);

    const std::string NEWWIFI = "brand-new-wifi-pass", NEWTOKEN = "mgt_NEWTOKEN_9876543210", NEWMQTT = "new-mqtt-secret";
    for (const std::string& cmd : {std::string("show"), std::string("status"), std::string("set wifi_pass ") + NEWWIFI,
                                   std::string("set tunnel_token ") + NEWTOKEN, std::string("set mqtt_pass ") + NEWMQTT,
                                   std::string("wifi HomeNet ") + WIFI, std::string("token ") + TOKEN, std::string("mqtt 10.0.0.2 8883 mu ") + MQTTPW,
                                   std::string("set ota_password x"), std::string("show"), std::string("save"), std::string("pin"), std::string("help"),
                                   std::string("set wifi_pass short")}) {
        print(log, "> " + Console::redactForLog(cmd));                   // even a logged command line is the redacted form
        print(log, con.handle(cmd));
    }
    PortalLogic portal(portalCfg, store, "1.0");
    HttpRequest get; get.method = "GET"; get.path = "/";
    HttpRequest status; status.method = "GET"; status.path = "/status";
    HttpRequest save; save.method = "POST"; save.path = "/save"; save.contentType = "application/x-www-form-urlencoded";
    save.body = std::string("device_name=dev-1a2b&wifi_ssid=HomeNet&wifi_pass=") + WIFI + "&gateway_host=gw.example.org&gateway_port=443&tunnel_token=" +
                TOKEN + "&mqtt_enabled=on&mqtt_host=10.0.0.2&mqtt_port=8883&mqtt_user=mu&mqtt_pass=" + MQTTPW;
    for (const HttpRequest* q : {&get, &status, &save, &status}) {
        const HttpResponse resp = portal.handle(*q, 100000);
        print(log, resp.body);                                           // worst case: the whole page went to the console
    }
    log.flush(0);
    const std::string ring = all(r);
    TEST_ASSERT_TRUE_MESSAGE(r.count() > 20, "the test really logged something");
    TEST_ASSERT_TRUE(has(ring, "saved"));
    for (const std::string& x : {std::string(WIFI), std::string(TOKEN), std::string(MQTTPW), std::string(OTAPW), std::string(PIN), NEWWIFI, NEWTOKEN, NEWMQTT})
        TEST_ASSERT_FALSE_MESSAGE(has(ring, x.c_str()), x.c_str());
    TEST_ASSERT_TRUE_MESSAGE(has(ring, "setup pin: ***"), "the pin command's reply is stored masked");
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_an_empty_ring_has_no_lines);
    RUN_TEST(test_lines_get_increasing_sequence_numbers_and_keep_their_time);
    RUN_TEST(test_the_oldest_lines_are_evicted_whole_and_the_buffer_is_never_exceeded);
    RUN_TEST(test_a_line_longer_than_the_cap_is_cut_with_a_marker);
    RUN_TEST(test_a_ring_too_small_for_a_line_keeps_what_fits);
    RUN_TEST(test_control_and_non_ascii_bytes_are_stored_as_printable_ascii);
    RUN_TEST(test_read_cuts_to_the_callers_buffer);
    RUN_TEST(test_console_bytes_are_assembled_into_lines);
    RUN_TEST(test_a_long_console_line_is_cut_once_and_the_rest_dropped);
    RUN_TEST(test_the_lock_hooks_wrap_every_access);
    RUN_TEST(test_the_scrubber_masks_every_secret_value_of_the_watched_configs);
    RUN_TEST(test_the_scrubber_follows_changes_and_watches_several_configs);
    RUN_TEST(test_short_secret_values_and_ordinary_text_are_left_alone);
    RUN_TEST(test_a_product_secret_is_masked_too);
    RUN_TEST(test_a_cut_line_never_ends_in_the_start_of_a_secret);
    RUN_TEST(test_a_secret_that_reaches_the_log_is_masked_on_the_way_in);
    RUN_TEST(test_every_core_secret_has_a_by_reference_accessor_so_masking_allocates_nothing);
    RUN_TEST(test_a_secret_that_cannot_be_read_drops_the_line_instead_of_risking_it);
    RUN_TEST(test_console_and_portal_output_never_puts_a_secret_in_the_ring);
    return UNITY_END();
}
