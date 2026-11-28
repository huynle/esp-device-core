// `provision {json}`: the one-shot, all-or-nothing setup line a flash page sends over USB right after flashing (docs/integration.md,
// "Provisioning over USB"). Secrets travel browser -> chip only and never come back in the reply.
#include <unity.h>
#include <ArduinoJson.h>
#include <string>
#include <vector>
#include "edc/console.h"
#include "edc/device_status.h"

struct Host : IConsoleHost {
    int reboots = 0;
    std::string refusal;   // non-empty: the product refuses provisioning now (e.g. "output_on")
    std::string statusText() override { return "mode=setup"; }
    void requestReboot() override { reboots++; }
    void requestPortal() override {}
    void requestFactoryReset() override {}
    std::string deviceId() override { return "e8:3d:c1:8d:99:6c"; }
    std::string provisionRefusal() override { return refusal; }
};

using MemConfigStore = MemConfigStoreT<CoreConfig>;
static CoreConfig cfg;
static MemConfigStore store;
static Host host;
static Console* con;

static const char* kWifiPass = "Sup3r-Secret-WiFi";
static const char* kToken = "mgt_0123456789abcdefghijklmnopqrstuvwxyzABCDEF";
static const char* kMqttPass = "mqtt-Pa55-word-xyz";

void setUp() {
    deviceRegistry().resetProduct();
    deviceRegistry().profile().slug = "dev";
    deviceRegistry().profile().allow_dev_channel = false;
    cfg = CoreConfig();
    initCoreDefaults(cfg, "1a2b", "73190284");
    store = MemConfigStore();
    host = Host();
    delete con;
    con = new Console(cfg, store, host);
}
void tearDown() {}

static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

static std::string fullJson(const std::string& extra = "") {
    return std::string("{\"provision_v\":1,\"wifi_ssid\":\"Home Net\",\"wifi_pass\":\"") + kWifiPass +
           "\",\"gateway_host\":\"gateway.example.com\",\"gateway_port\":443,\"tunnel_token\":\"" + kToken +
           "\",\"mqtt_enabled\":true,\"mqtt_host\":\"mqtt.example.com\",\"mqtt_port\":8883,\"mqtt_user\":\"bench-psu\",\"mqtt_pass\":\"" +
           kMqttPass + "\",\"device_name\":\"bench-psu\",\"ota_channel\":\"stable\"" + extra + "}";
}

static JsonDocument reply(const std::string& line) {
    const std::string out = con->handle(line);
    for (const char* s : {kWifiPass, kToken, kMqttPass}) TEST_ASSERT_FALSE_MESSAGE(has(out, s), "a secret came back in the reply");
    TEST_ASSERT_TRUE_MESSAGE(out.find('\n') == std::string::npos, "the reply is ONE line");
    JsonDocument d;
    TEST_ASSERT_TRUE_MESSAGE(deserializeJson(d, out) == DeserializationError::Ok, out.c_str());
    TEST_ASSERT_EQUAL_INT(1, d["provision_v"].as<int>());
    return d;
}

static void assertNothingSaved() {
    TEST_ASSERT_EQUAL_INT(0, store.saves);
    TEST_ASSERT_TRUE(cfg.wifi_ssid.empty());
    TEST_ASSERT_TRUE(cfg.tunnel_token.empty());
    TEST_ASSERT_FALSE(con->dirty());
}

// ================================================================ the happy path
void test_a_full_provision_saves_every_field_at_once_and_answers_without_secrets() {
    JsonDocument d = reply("provision " + fullJson());
    TEST_ASSERT_TRUE(d["ok"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("saved", d["code"].as<const char*>());
    TEST_ASSERT_TRUE(d["saved"].as<bool>());
    TEST_ASSERT_EQUAL_INT(0, d["missing"].as<JsonArrayConst>().size());
    TEST_ASSERT_EQUAL_INT(0, d["errors"].as<JsonObjectConst>().size());
    TEST_ASSERT_EQUAL_INT(1, store.saves);
    TEST_ASSERT_EQUAL_STRING("Home Net", store.data.wifi_ssid.c_str());
    TEST_ASSERT_EQUAL_STRING(kWifiPass, store.data.wifi_pass.c_str());
    TEST_ASSERT_EQUAL_STRING(kToken, store.data.tunnel_token.c_str());
    TEST_ASSERT_TRUE(store.data.mqtt_enabled);
    TEST_ASSERT_EQUAL_UINT16(8883, store.data.mqtt_port);
    TEST_ASSERT_EQUAL_STRING(kMqttPass, store.data.mqtt_pass.c_str());
    TEST_ASSERT_EQUAL_STRING("bench-psu", store.data.device_name.c_str());
    TEST_ASSERT_EQUAL_STRING(configHash(store.data).c_str(), d["config_hash"].as<const char*>());   // what it runs after the reboot
    TEST_ASSERT_EQUAL_STRING("e8:3d:c1:8d:99:6c", d["device_id"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("bench-psu", d["device_name"].as<const char*>());
    TEST_ASSERT_FALSE(d["rebooting"].as<bool>());
    TEST_ASSERT_EQUAL_INT(0, host.reboots);
    TEST_ASSERT_FALSE(con->dirty());   // the working copy is the saved one
}

void test_reboot_true_reboots_only_after_a_successful_save() {
    JsonDocument d = reply("provision " + fullJson(",\"reboot\":true"));
    TEST_ASSERT_TRUE(d["ok"].as<bool>());
    TEST_ASSERT_TRUE(d["rebooting"].as<bool>());
    TEST_ASSERT_EQUAL_INT(1, host.reboots);
    setUp();
    d = reply("provision " + fullJson(",\"gateway_port\":70000,\"reboot\":true"));
    TEST_ASSERT_FALSE(d["ok"].as<bool>());
    TEST_ASSERT_EQUAL_INT(0, host.reboots);
}

void test_a_partial_provision_saves_and_names_what_setup_still_needs() {
    JsonDocument d = reply("provision {\"provision_v\":1,\"gateway_host\":\"gw.example.com\"}");
    TEST_ASSERT_TRUE(d["ok"].as<bool>());
    TEST_ASSERT_TRUE(d["saved"].as<bool>());
    JsonArrayConst m = d["missing"].as<JsonArrayConst>();
    std::vector<std::string> miss;
    for (JsonVariantConst v : m) miss.push_back(v.as<std::string>());
    TEST_ASSERT_EQUAL_INT(2, (int)miss.size());
    TEST_ASSERT_EQUAL_STRING("wifi_ssid", miss[0].c_str());
    TEST_ASSERT_EQUAL_STRING("tunnel_token", miss[1].c_str());
}

void test_numbers_and_booleans_may_be_json_or_text() {
    JsonDocument d = reply("provision {\"provision_v\":1,\"mqtt_enabled\":\"on\",\"mqtt_host\":\"m.example.com\",\"mqtt_port\":\"1883\",\"mqtt_tls\":false}");
    TEST_ASSERT_TRUE(d["ok"].as<bool>());
    TEST_ASSERT_TRUE(store.data.mqtt_enabled);
    TEST_ASSERT_EQUAL_UINT16(1883, store.data.mqtt_port);
    TEST_ASSERT_FALSE(store.data.mqtt_tls);
}

void test_it_starts_from_the_saved_configuration_and_says_when_unsaved_edits_were_dropped() {
    TEST_ASSERT_TRUE(has(con->handle("set mqtt_prefix lab/x"), "ok:"));
    TEST_ASSERT_TRUE(con->dirty());
    JsonDocument d = reply("provision {\"provision_v\":1,\"gateway_host\":\"gw.example.com\"}");
    TEST_ASSERT_TRUE(d["ok"].as<bool>());
    TEST_ASSERT_TRUE(d["discarded_unsaved"].as<bool>());
    TEST_ASSERT_TRUE(store.data.mqtt_prefix.empty());
}

// ================================================================ all or nothing
void test_one_invalid_field_saves_nothing_and_names_the_field() {
    JsonDocument d = reply("provision " + fullJson(",\"gateway_port\":70000"));
    TEST_ASSERT_FALSE(d["ok"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("invalid", d["code"].as<const char*>());
    TEST_ASSERT_FALSE(d["saved"].as<bool>());
    TEST_ASSERT_TRUE(d["errors"]["gateway_port"].is<const char*>());
    TEST_ASSERT_FALSE(d["config_hash"].is<const char*>());
    assertNothingSaved();
}

void test_a_rejected_secret_is_named_but_its_value_never_echoed() {
    std::string longPass(70, 'Q');   // WPA2 allows at most 63
    JsonDocument d = reply("provision {\"provision_v\":1,\"wifi_ssid\":\"n\",\"wifi_pass\":\"" + longPass + "\"}");
    TEST_ASSERT_FALSE(d["ok"].as<bool>());
    TEST_ASSERT_TRUE(d["errors"]["wifi_pass"].is<const char*>());
    std::string all;
    serializeJson(d, all);
    TEST_ASSERT_FALSE(has(all, "QQQQQQQQ"));
    assertNothingSaved();
}

void test_unknown_keys_setup_pin_and_wrong_types_are_refused() {
    JsonDocument d = reply("provision " + fullJson(",\"wifi_power\":5"));
    TEST_ASSERT_FALSE(d["ok"].as<bool>());
    TEST_ASSERT_TRUE(d["errors"]["wifi_power"].is<const char*>());
    assertNothingSaved();
    d = reply("provision {\"provision_v\":1,\"setup_pin\":\"11112222\"}");
    TEST_ASSERT_TRUE(d["errors"]["setup_pin"].is<const char*>());
    assertNothingSaved();
    d = reply("provision {\"provision_v\":1,\"wifi_ssid\":[\"a\"],\"gateway_host\":null}");
    TEST_ASSERT_TRUE(d["errors"]["wifi_ssid"].is<const char*>());
    TEST_ASSERT_TRUE(d["errors"]["gateway_host"].is<const char*>());
    assertNothingSaved();
}

void test_the_dev_channel_follows_the_build() {
    JsonDocument d = reply("provision {\"provision_v\":1,\"ota_channel\":\"dev\"}");
    TEST_ASSERT_FALSE(d["ok"].as<bool>());
    TEST_ASSERT_TRUE(d["errors"]["ota_channel"].is<const char*>());
    assertNothingSaved();
    setUp();
    deviceRegistry().profile().allow_dev_channel = true;   // a bench build
    d = reply("provision {\"provision_v\":1,\"ota_channel\":\"dev\"}");
    TEST_ASSERT_TRUE(d["ok"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("dev", store.data.ota_channel.c_str());
}

void test_bad_requests_save_nothing() {
    const char* bad[] = {"provision", "provision {", "provision [1,2]", "provision {\"wifi_ssid\":\"x\"}", "provision {\"provision_v\":2,\"wifi_ssid\":\"x\"}"};
    for (const char* b : bad) {
        JsonDocument d = reply(b);
        TEST_ASSERT_FALSE_MESSAGE(d["ok"].as<bool>(), b);
        TEST_ASSERT_EQUAL_STRING_MESSAGE("bad_request", d["code"].as<const char*>(), b);
        TEST_ASSERT_TRUE(d["detail"].is<const char*>());
        assertNothingSaved();
    }
}

void test_the_product_can_refuse_provisioning_now() {
    host.refusal = "output_on";
    JsonDocument d = reply("provision " + fullJson());
    TEST_ASSERT_FALSE(d["ok"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("device_refused", d["code"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("output_on", d["detail"].as<const char*>());
    assertNothingSaved();
}

void test_a_flash_write_failure_saves_nothing_and_says_so() {
    store.failSave = true;
    JsonDocument d = reply("provision " + fullJson());
    TEST_ASSERT_FALSE(d["ok"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("store_failed", d["code"].as<const char*>());
    TEST_ASSERT_TRUE(cfg.wifi_ssid.empty());
    TEST_ASSERT_FALSE(con->dirty());
}

// ================================================================ the line
void test_a_provision_line_may_be_up_to_1024_characters_other_lines_stay_at_256() {
    std::string line = "provision " + fullJson();
    while (line.size() < 1000) line.insert(line.size() - 1, " ");   // JSON whitespace: still valid
    TEST_ASSERT_TRUE(line.size() > CONSOLE_MAX_LINE && line.size() <= CONSOLE_MAX_PROVISION_LINE);
    LineBuffer b;
    for (char c : line) TEST_ASSERT_TRUE(b.feed(c) == LineBuffer::Result::None);
    TEST_ASSERT_TRUE(b.feed('\n') == LineBuffer::Result::Line);
    TEST_ASSERT_TRUE(reply(b.line())["ok"].as<bool>());

    std::string other = "set mqtt_prefix " + std::string(300, 'a');
    TEST_ASSERT_TRUE(has(con->handle(other), "line too long"));

    LineBuffer c;
    std::string huge = "provision {" + std::string(CONSOLE_MAX_PROVISION_LINE, ' ') + "}";
    for (char ch : huge) c.feed(ch);
    TEST_ASSERT_TRUE(c.feed('\n') == LineBuffer::Result::Overflow);
}

void test_the_log_form_of_a_provision_line_hides_the_whole_payload() {
    TEST_ASSERT_EQUAL_STRING("provision ***", Console::redactForLog("provision " + fullJson()).c_str());
}

void test_help_lists_provision() {
    TEST_ASSERT_TRUE(has(con->handle("help"), "provision {json}"));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_a_full_provision_saves_every_field_at_once_and_answers_without_secrets);
    RUN_TEST(test_reboot_true_reboots_only_after_a_successful_save);
    RUN_TEST(test_a_partial_provision_saves_and_names_what_setup_still_needs);
    RUN_TEST(test_numbers_and_booleans_may_be_json_or_text);
    RUN_TEST(test_it_starts_from_the_saved_configuration_and_says_when_unsaved_edits_were_dropped);
    RUN_TEST(test_one_invalid_field_saves_nothing_and_names_the_field);
    RUN_TEST(test_a_rejected_secret_is_named_but_its_value_never_echoed);
    RUN_TEST(test_unknown_keys_setup_pin_and_wrong_types_are_refused);
    RUN_TEST(test_the_dev_channel_follows_the_build);
    RUN_TEST(test_bad_requests_save_nothing);
    RUN_TEST(test_the_product_can_refuse_provisioning_now);
    RUN_TEST(test_a_flash_write_failure_saves_nothing_and_says_so);
    RUN_TEST(test_a_provision_line_may_be_up_to_1024_characters_other_lines_stay_at_256);
    RUN_TEST(test_the_log_form_of_a_provision_line_hides_the_whole_payload);
    RUN_TEST(test_help_lists_provision);
    return UNITY_END();
}
