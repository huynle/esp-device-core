// The identity in the retained MQTT status message (device_id, device_name, product, chip, board, rssi, config_hash), the configuration hash
// and the portable SHA-256 under it. Keys are only ever added to the product's document: these tests pin that.
#include <unity.h>
#include <ArduinoJson.h>
#include <cstring>
#include <string>
#include "edc/config_registry.h"
#include "edc/crash_record.h"
#include "edc/device_status.h"
#include "edc/sha256.h"

struct LampConfig : CoreConfig {
    uint16_t brightness = 50;
    std::string api_key;
    std::unique_ptr<CoreConfig> clone() const override { return std::unique_ptr<CoreConfig>(new LampConfig(*this)); }
    void assignFrom(const CoreConfig& o) override { *this = static_cast<const LampConfig&>(o); }
    bool equals(const CoreConfig& o) const override {
        const LampConfig& l = static_cast<const LampConfig&>(o);
        return coreEquals(o) && brightness == l.brightness && api_key == l.api_key;
    }
};
static LampConfig& L(CoreConfig& c) { return static_cast<LampConfig&>(c); }
static const LampConfig& L(const CoreConfig& c) { return static_cast<const LampConfig&>(c); }

static SettingDef brightnessDef() {
    SettingDef b;
    b.key = "brightness"; b.nvs_key = "bri"; b.type = SettingType::U16; b.def = "50"; b.min = 1; b.max = 100;
    b.get = [](const CoreConfig& c) { return std::to_string(L(c).brightness); };
    b.set = [](CoreConfig& c, const std::string& v) { L(c).brightness = (uint16_t)std::stoul(v); return true; };
    return b;
}
static SettingDef apiKeyDef() {
    SettingDef k;
    k.key = "api_key"; k.nvs_key = "ak"; k.type = SettingType::Str; k.def = ""; k.secret = true;
    k.get = [](const CoreConfig& c) { return L(c).api_key; };
    k.set = [](CoreConfig& c, const std::string& v) { L(c).api_key = v; return true; };
    return k;
}

void setUp() {
    deviceRegistry().resetProduct();
    deviceRegistry().profile().slug = "lamp";
    TEST_ASSERT_TRUE(deviceRegistry().add(brightnessDef()));
    TEST_ASSERT_TRUE(deviceRegistry().add(apiKeyDef()));
}
void tearDown() { deviceRegistry().resetProduct(); }

static LampConfig good() {
    LampConfig c;
    initCoreDefaults(c, "ab12", "12345678");
    c.wifi_ssid = "Net"; c.wifi_pass = "wifi-password-1"; c.gateway_host = "gw.example.com"; c.tunnel_token = "mgt_abcdefgh";
    c.mqtt_pass = "mqtt-pass"; c.ota_password = "ota-password"; c.api_key = "lamp-API-SECRET-77";
    return c;
}
static bool isLowerHex64(const std::string& h) {
    if (h.size() != 64) return false;
    for (char ch : h) if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
    return true;
}

// ================================================================ SHA-256 (FIPS 180-4 test vectors)
void test_sha256_of_the_standard_vectors() {
    TEST_ASSERT_EQUAL_STRING("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", sha256Hex("", 0).c_str());
    TEST_ASSERT_EQUAL_STRING("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", sha256Hex(std::string("abc")).c_str());
    TEST_ASSERT_EQUAL_STRING("248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1",
                             sha256Hex(std::string("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")).c_str());
    // 112 bytes: the padding needs a second block
    TEST_ASSERT_EQUAL_STRING("cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1",
                             sha256Hex(std::string("abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu")).c_str());
}
void test_sha256_streamed_in_odd_chunks_equals_one_shot() {
    Sha256 h;
    const std::string chunk(7, 'a');
    size_t done = 0;
    while (done < 1000000) {                       // one million 'a', in 7-byte pieces (never aligned to a block)
        const size_t n = 1000000 - done < 7 ? 1000000 - done : 7;
        h.update(chunk.data(), n);
        done += n;
    }
    char hex[65];
    h.finishHex(hex);
    TEST_ASSERT_EQUAL_STRING("cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0", hex);
}
void test_sha256_boundary_lengths_55_56_63_64() {
    // a value that crosses the 55/56-byte padding boundary and the block edge must still hash like the reference
    const char* expect[] = {"9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318",   // 55 x 'a'
                            "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a",   // 56
                            "7d3e74a05d7db15bce4ad9ec0658ea98e3f06eeecf16b4c6fff2da457ddc2f34",   // 63
                            "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb"};  // 64
    const size_t lens[] = {55, 56, 63, 64};
    for (int i = 0; i < 4; i++) TEST_ASSERT_EQUAL_STRING(expect[i], sha256Hex(std::string(lens[i], 'a')).c_str());
}

// ================================================================ device id
void test_the_mac_is_lowercase_hex_with_colons_octet_zero_first() {
    const uint8_t mac[6] = {0xA0, 0xB1, 0xC2, 0xD3, 0xE4, 0xF5};
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", formatMac(mac).c_str());
    const uint8_t zero[6] = {0, 1, 2, 3, 4, 0x0f};
    TEST_ASSERT_EQUAL_STRING("00:01:02:03:04:0f", formatMac(zero).c_str());
}

// ================================================================ configuration hash
void test_the_canonical_text_has_the_format_version_sorted_keys_type_tags_and_lengths() {
    LampConfig c = good();
    const std::string t = configCanonical(c, deviceRegistry());
    TEST_ASSERT_EQUAL_STRING_LEN("edc-config-v1\n", t.c_str(), 14);
    TEST_ASSERT_TRUE(t.find("\nbrightness:u16:2:50\n") != std::string::npos);
    TEST_ASSERT_TRUE(t.find("\ndevice_name:s:9:lamp-ab12\n") != std::string::npos);
    TEST_ASSERT_TRUE(t.find("\nmqtt_tls:b:1:1\n") != std::string::npos);
    TEST_ASSERT_TRUE(t.find("\nota_interval_h:u32:2:24\n") != std::string::npos);
    TEST_ASSERT_TRUE(t.find("\ngateway_auth:u8:1:0\n") != std::string::npos);
    TEST_ASSERT_TRUE(t.find("\nmqtt_user:s:0:\n") != std::string::npos);
    // byte order of the keys, whatever the registry's display order
    std::string prev;
    size_t at = 14;
    int lines = 0;
    while (at < t.size()) {
        const size_t colon = t.find(':', at);
        const std::string key = t.substr(at, colon - at);
        TEST_ASSERT_TRUE_MESSAGE(prev < key, key.c_str());
        prev = key;
        at = t.find('\n', at) + 1;
        lines++;
    }
    TEST_ASSERT_EQUAL_MESSAGE(15, lines, "14 non-secret core settings + brightness");
}
void test_no_secret_key_or_value_is_in_the_canonical_text() {
    LampConfig c = good();
    const std::string t = configCanonical(c, deviceRegistry());
    for (const char* k : {"wifi_pass", "tunnel_token", "mqtt_pass", "ota_password", "setup_pin", "api_key"})
        TEST_ASSERT_TRUE_MESSAGE(t.find(std::string("\n") + k + ":") == std::string::npos, k);
    for (const char* v : {"wifi-password-1", "mgt_abcdefgh", "mqtt-pass", "ota-password", "12345678", "lamp-API-SECRET-77"})
        TEST_ASSERT_TRUE_MESSAGE(t.find(v) == std::string::npos, v);
}
void test_the_hash_is_the_sha256_of_the_canonical_text_and_is_stable() {
    LampConfig a = good(), b = good();
    const std::string h = configHash(a, deviceRegistry());
    TEST_ASSERT_TRUE(isLowerHex64(h));
    TEST_ASSERT_EQUAL_STRING(sha256Hex(configCanonical(a, deviceRegistry())).c_str(), h.c_str());
    TEST_ASSERT_EQUAL_STRING(h.c_str(), configHash(b, deviceRegistry()).c_str());       // same config (e.g. after a reboot): same hash
    TEST_ASSERT_EQUAL_STRING(h.c_str(), configHash(a).c_str());                        // the process-wide registry overload
}
void test_any_non_secret_change_changes_the_hash() {
    const LampConfig base = good();
    const std::string h = configHash(base, deviceRegistry());
    LampConfig c = base; c.device_name = "lamp-ab13";      TEST_ASSERT_TRUE(h != configHash(c, deviceRegistry()));
    c = base; c.mqtt_port = 1883;                          TEST_ASSERT_TRUE(h != configHash(c, deviceRegistry()));
    c = base; c.mqtt_tls = false;                          TEST_ASSERT_TRUE(h != configHash(c, deviceRegistry()));
    c = base; c.ota_channel = "beta";                      TEST_ASSERT_TRUE(h != configHash(c, deviceRegistry()));
    c = base; c.wifi_ssid = "Net2";                        TEST_ASSERT_TRUE(h != configHash(c, deviceRegistry()));
    c = base; c.brightness = 51;                           TEST_ASSERT_TRUE(h != configHash(c, deviceRegistry()));
}
void test_changing_only_secrets_keeps_the_hash() {
    const LampConfig base = good();
    const std::string h = configHash(base, deviceRegistry());
    LampConfig c = base;
    c.wifi_pass = "another-wifi-pass"; c.tunnel_token = "mgt_zzzzzzzzzz"; c.mqtt_pass = "x"; c.ota_password = "another-ota"; c.setup_pin = "87654321";
    c.api_key = "rotated";
    TEST_ASSERT_EQUAL_STRING(h.c_str(), configHash(c, deviceRegistry()).c_str());
}
void test_the_hash_does_not_depend_on_the_order_product_settings_were_registered() {
    LampConfig c = good();
    const std::string h = configHash(c, deviceRegistry());
    deviceRegistry().resetProduct();
    deviceRegistry().profile().slug = "lamp";
    TEST_ASSERT_TRUE(deviceRegistry().add(apiKeyDef()));
    TEST_ASSERT_TRUE(deviceRegistry().add(brightnessDef()));
    TEST_ASSERT_EQUAL_STRING(h.c_str(), configHash(c, deviceRegistry()).c_str());
}
void test_a_string_value_cannot_imitate_another_setting() {
    // without the length prefix, "Net\nwifi_x:s:0:" in the SSID could collide with a different config
    LampConfig a = good(), b = good();
    a.wifi_ssid = "a"; a.mqtt_user = "";
    b.wifi_ssid = ""; b.mqtt_user = "a";
    TEST_ASSERT_TRUE(configHash(a, deviceRegistry()) != configHash(b, deviceRegistry()));
}

// ================================================================ identity
static PlatformInfo fakePlatform() {
    PlatformInfo p;
    p.device_name = "lamp-ab12";
    const uint8_t mac[6] = {0xa0, 0xb1, 0xc2, 0xd3, 0xe4, 0xf5};
    memcpy(p.wifi_mac, mac, 6);
    p.wifi_mac_valid = true;
    p.chip = "esp32c3";
    p.wifi_rssi = -61;
    p.config_hash = std::string(64, 'c');
    return p;
}
class FakePlatform : public IPlatformInfo {
public:
    PlatformInfo get() override { return fakePlatform(); }
};

void test_the_identity_comes_from_the_platform_and_the_product_profile() {
    FakePlatform fp;
    ProductProfile prof;
    prof.slug = "lamp"; prof.product = "toy-lamp"; prof.board = "esp32-c3-devkitm-1";
    StatusIdentity id = statusIdentity(fp.get(), prof);
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", id.device_id.c_str());
    TEST_ASSERT_EQUAL_STRING("lamp-ab12", id.device_name.c_str());
    TEST_ASSERT_EQUAL_STRING("toy-lamp", id.product.c_str());
    TEST_ASSERT_EQUAL_STRING("esp32c3", id.chip.c_str());
    TEST_ASSERT_EQUAL_STRING("esp32-c3-devkitm-1", id.board.c_str());
    TEST_ASSERT_EQUAL(-61, id.rssi);
    TEST_ASSERT_EQUAL_STRING(std::string(64, 'c').c_str(), id.config_hash.c_str());
}
void test_the_product_defaults_to_the_slug_the_board_to_empty_and_no_mac_to_empty() {
    PlatformInfo p = fakePlatform();
    p.wifi_mac_valid = false;
    ProductProfile prof;
    prof.slug = "lamp";
    StatusIdentity id = statusIdentity(p, prof);
    TEST_ASSERT_EQUAL_STRING("lamp", id.product.c_str());
    TEST_ASSERT_EQUAL_STRING("", id.board.c_str());
    TEST_ASSERT_EQUAL_STRING("", id.device_id.c_str());
}

// ================================================================ appending to the product's status document
static StatusIdentity sampleId() {
    ProductProfile prof;
    prof.slug = "lamp"; prof.board = "esp32-c3-devkitm-1";
    PlatformInfo p = fakePlatform();
    LampConfig c = good();
    p.config_hash = configHash(c, deviceRegistry());
    return statusIdentity(p, prof);
}
static size_t put(char* buf, size_t cap, const char* s) { strncpy(buf, s, cap); buf[cap - 1] = 0; return strlen(buf); }
static size_t countOf(const std::string& s, const std::string& sub) {
    size_t n = 0, at = 0;
    while ((at = s.find(sub, at)) != std::string::npos) { n++; at += sub.size(); }
    return n;
}

void test_identity_keys_are_added_and_every_existing_key_keeps_its_value_and_type() {
    char buf[1024];
    const char* product = "{\"fw_version\":\"0.4.0\",\"uptime_s\":42,\"wifi_rssi\":-61,\"ota\":{\"state\":\"idle\",\"last_result\":\"none\",\"available\":null}}";
    size_t n = put(buf, sizeof buf, product);
    n = statusAppendIdentity(buf, n, sizeof buf, sampleId());
    TEST_ASSERT_EQUAL(strlen(buf), n);
    TEST_MESSAGE(buf);
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, buf, n));
    TEST_ASSERT_EQUAL_STRING("0.4.0", d["fw_version"].as<const char*>());
    TEST_ASSERT_EQUAL(42, d["uptime_s"].as<int>());
    TEST_ASSERT_EQUAL(-61, d["wifi_rssi"].as<int>());
    TEST_ASSERT_EQUAL_STRING("idle", d["ota"]["state"].as<const char*>());
    TEST_ASSERT_TRUE(d["ota"]["available"].isNull());
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", d["device_id"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("lamp-ab12", d["device_name"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("lamp", d["product"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("esp32c3", d["chip"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("esp32-c3-devkitm-1", d["board"].as<const char*>());
    TEST_ASSERT_TRUE(d["rssi"].is<int>());
    TEST_ASSERT_EQUAL(-61, d["rssi"].as<int>());
    TEST_ASSERT_TRUE(isLowerHex64(d["config_hash"].as<std::string>()));
    // the product's bytes are untouched: the old document is a prefix (minus the closing brace)
    TEST_ASSERT_EQUAL_STRING_LEN(product, buf, strlen(product) - 1);
}
void test_an_empty_board_is_an_empty_string_not_a_missing_key() {
    StatusIdentity id = sampleId();
    id.board = "";
    char buf[512];
    size_t n = statusAppendIdentity(buf, put(buf, sizeof buf, "{\"a\":1}"), sizeof buf, id);
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, buf, n));
    TEST_ASSERT_TRUE(d["board"].is<const char*>());
    TEST_ASSERT_EQUAL_STRING("", d["board"].as<const char*>());
}
void test_an_empty_object_gets_the_keys_without_a_leading_comma() {
    char buf[512];
    size_t n = statusAppendIdentity(buf, put(buf, sizeof buf, "{}"), sizeof buf, sampleId());
    TEST_ASSERT_EQUAL('{', buf[0]);
    TEST_ASSERT_EQUAL('"', buf[1]);
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, buf, n));
    TEST_ASSERT_EQUAL(8, d.as<JsonObject>().size());
}
void test_a_key_the_product_already_has_is_never_duplicated_or_overwritten() {
    char buf[512];
    size_t n = statusAppendIdentity(buf, put(buf, sizeof buf, "{\"device_name\":\"own\",\"rssi\":-1}"), sizeof buf, sampleId());
    const std::string s(buf, n);
    TEST_ASSERT_EQUAL(1, countOf(s, "\"device_name\""));
    TEST_ASSERT_EQUAL(1, countOf(s, "\"rssi\""));
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, buf, n));
    TEST_ASSERT_EQUAL_STRING("own", d["device_name"].as<const char*>());
    TEST_ASSERT_EQUAL(-1, d["rssi"].as<int>());
    TEST_ASSERT_EQUAL_STRING("esp32c3", d["chip"].as<const char*>());
}
void test_only_top_level_keys_count_as_present() {
    char buf[768];
    // "rssi" nested and "chip" inside a string value (with an escaped quote) are not top-level keys
    size_t n = statusAppendIdentity(buf, put(buf, sizeof buf, "{\"x\":{\"rssi\":1},\"note\":\"say \\\"chip\\\":1\",\"arr\":[{\"board\":2}]}"), sizeof buf, sampleId());
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, buf, n));
    TEST_ASSERT_EQUAL(-61, d["rssi"].as<int>());
    TEST_ASSERT_EQUAL_STRING("esp32c3", d["chip"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("esp32-c3-devkitm-1", d["board"].as<const char*>());
    TEST_ASSERT_EQUAL(1, d["x"]["rssi"].as<int>());
}
void test_trailing_whitespace_after_the_object_is_fine() {
    char buf[512];
    size_t n = statusAppendIdentity(buf, put(buf, sizeof buf, " {\"a\":1} \n"), sizeof buf, sampleId());
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, buf, n));
    TEST_ASSERT_EQUAL(1, d["a"].as<int>());
    TEST_ASSERT_EQUAL_STRING("esp32c3", d["chip"].as<const char*>());
}
void test_not_an_object_is_left_alone() {
    for (const char* s : {"", "[1,2]", "\"text\"", "{\"a\":1", "42", "{\"a\":\"}"}) {
        char buf[256];
        const size_t len = put(buf, sizeof buf, s);
        TEST_ASSERT_EQUAL_MESSAGE(len, statusAppendIdentity(buf, len, sizeof buf, sampleId()), s);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(s, buf, s);
    }
    TEST_ASSERT_EQUAL(0, statusAppendIdentity(nullptr, 0, 0, sampleId()));
}
void test_when_the_result_would_not_fit_the_product_payload_goes_out_unchanged() {
    char buf[64];
    const size_t len = put(buf, sizeof buf, "{\"fw_version\":\"0.4.0\"}");
    TEST_ASSERT_EQUAL(len, statusAppendIdentity(buf, len, sizeof buf, sampleId()));
    TEST_ASSERT_EQUAL_STRING("{\"fw_version\":\"0.4.0\"}", buf);
    // exactly at the limit: fits without the NUL as well
    char big[512];
    const size_t l2 = put(big, sizeof big, "{\"a\":1}");
    char probe[512];
    memcpy(probe, big, l2 + 1);
    const size_t full = statusAppendIdentity(probe, l2, sizeof probe, sampleId());
    TEST_ASSERT_TRUE(full > l2);
    TEST_ASSERT_EQUAL(l2, statusAppendIdentity(big, l2, full - 1, sampleId()));     // one byte short: unchanged
    TEST_ASSERT_EQUAL_STRING("{\"a\":1}", big);
    TEST_ASSERT_EQUAL(full, statusAppendIdentity(big, l2, full, sampleId()));       // exactly the size: fits (no room for a NUL needed)
    TEST_ASSERT_EQUAL_STRING_LEN(probe, big, full);
}
void test_values_are_json_escaped() {
    StatusIdentity id = sampleId();
    id.product = "we\"ird\\name\n";
    char buf[512];
    size_t n = statusAppendIdentity(buf, put(buf, sizeof buf, "{}"), sizeof buf, id);
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, buf, n));
    TEST_ASSERT_EQUAL_STRING("we\"ird\\name\n", d["product"].as<const char*>());
}
static std::string worstCrashSummary() {
    CrashCapture c;
    c.exc = "an exception text that is far too long to be kept whole"; c.pc = 0xFFFFFFFF; c.has_pc = true;
    CrashRecord rtc;
    crashRecordWrite(rtc, c);
    const CrashReport r = crashReportFromBoot(rtc, "interrupt-watchdog-xx");
    char b[CRASH_SUMMARY_MAX_BYTES];
    return std::string(b, crashReportSummaryJson(r, b, sizeof b));
}
void test_last_crash_is_null_without_a_crash_and_the_summary_object_after_one() {
    char buf[768];
    size_t n = statusAppendIdentity(buf, put(buf, sizeof buf, "{\"a\":1}"), sizeof buf, sampleId());
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, buf, n));
    TEST_ASSERT_TRUE_MESSAGE(d["last_crash"].isNull() && d.as<JsonObject>()["last_crash"].is<JsonVariant>(), "present, and null");
    TEST_ASSERT_TRUE(std::string(buf, n).find("\"last_crash\":null") != std::string::npos);
    StatusIdentity id = sampleId();
    id.last_crash = "{\"reason\":\"task-watchdog\",\"exc\":null,\"pc\":null}";
    n = statusAppendIdentity(buf, put(buf, sizeof buf, "{\"a\":1}"), sizeof buf, id);
    JsonDocument e;
    TEST_ASSERT_FALSE(deserializeJson(e, buf, n));
    TEST_ASSERT_EQUAL_STRING("task-watchdog", e["last_crash"]["reason"]);
    TEST_ASSERT_EQUAL_STRING("esp32c3", e["chip"]);
    n = statusAppendIdentity(buf, put(buf, sizeof buf, "{\"last_crash\":\"mine\"}"), sizeof buf, id);   // the product's own key wins
    JsonDocument f;
    TEST_ASSERT_FALSE(deserializeJson(f, buf, n));
    TEST_ASSERT_EQUAL_STRING("mine", f["last_crash"]);
}
void test_the_platform_hands_the_crash_summary_to_the_identity() {
    PlatformInfo p = fakePlatform();
    TEST_ASSERT_EQUAL_STRING("null", p.last_crash.c_str());
    TEST_ASSERT_EQUAL_STRING("null", p.last_crash_summary.c_str());
    p.last_crash_summary = "{\"reason\":\"panic\",\"exc\":null,\"pc\":null}";
    ProductProfile prof;
    prof.slug = "lamp";
    TEST_ASSERT_EQUAL_STRING(p.last_crash_summary.c_str(), statusIdentity(p, prof).last_crash.c_str());
}
void test_the_identity_adds_at_most_the_documented_bound() {
    StatusIdentity id;
    id.last_crash = worstCrashSummary();
    TEST_ASSERT_TRUE(id.last_crash.size() > 60);
    id.device_id = "a0:b1:c2:d3:e4:f5";
    id.device_name = std::string(32, 'n');
    id.product = std::string(32, 'p');
    id.chip = std::string(16, 'c');
    id.board = std::string(48, 'b');
    id.rssi = -2147483647 - 1;
    id.config_hash = std::string(64, 'f');
    char buf[1024];
    const size_t before = put(buf, sizeof buf, "{\"a\":1}");
    const size_t after = statusAppendIdentity(buf, before, sizeof buf, id);
    char msg[96];
    snprintf(msg, sizeof msg, "identity adds %zu B (bound %zu B)", after - before, STATUS_IDENTITY_MAX_BYTES);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE(after > before);
    TEST_ASSERT_TRUE_MESSAGE(after - before <= STATUS_IDENTITY_MAX_BYTES, msg);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_sha256_of_the_standard_vectors);
    RUN_TEST(test_sha256_streamed_in_odd_chunks_equals_one_shot);
    RUN_TEST(test_sha256_boundary_lengths_55_56_63_64);
    RUN_TEST(test_the_mac_is_lowercase_hex_with_colons_octet_zero_first);
    RUN_TEST(test_the_canonical_text_has_the_format_version_sorted_keys_type_tags_and_lengths);
    RUN_TEST(test_no_secret_key_or_value_is_in_the_canonical_text);
    RUN_TEST(test_the_hash_is_the_sha256_of_the_canonical_text_and_is_stable);
    RUN_TEST(test_any_non_secret_change_changes_the_hash);
    RUN_TEST(test_changing_only_secrets_keeps_the_hash);
    RUN_TEST(test_the_hash_does_not_depend_on_the_order_product_settings_were_registered);
    RUN_TEST(test_a_string_value_cannot_imitate_another_setting);
    RUN_TEST(test_the_identity_comes_from_the_platform_and_the_product_profile);
    RUN_TEST(test_the_product_defaults_to_the_slug_the_board_to_empty_and_no_mac_to_empty);
    RUN_TEST(test_identity_keys_are_added_and_every_existing_key_keeps_its_value_and_type);
    RUN_TEST(test_an_empty_board_is_an_empty_string_not_a_missing_key);
    RUN_TEST(test_an_empty_object_gets_the_keys_without_a_leading_comma);
    RUN_TEST(test_a_key_the_product_already_has_is_never_duplicated_or_overwritten);
    RUN_TEST(test_only_top_level_keys_count_as_present);
    RUN_TEST(test_trailing_whitespace_after_the_object_is_fine);
    RUN_TEST(test_not_an_object_is_left_alone);
    RUN_TEST(test_when_the_result_would_not_fit_the_product_payload_goes_out_unchanged);
    RUN_TEST(test_values_are_json_escaped);
    RUN_TEST(test_last_crash_is_null_without_a_crash_and_the_summary_object_after_one);
    RUN_TEST(test_the_platform_hands_the_crash_summary_to_the_identity);
    RUN_TEST(test_the_identity_adds_at_most_the_documented_bound);
    return UNITY_END();
}
