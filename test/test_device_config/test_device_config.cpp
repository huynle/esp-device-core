#include <unity.h>
#include <ArduinoJson.h>
#include <string>
#include "edc/config_registry.h"

using MemConfigStore = MemConfigStoreT<CoreConfig>;

void setUp() { deviceRegistry().resetProduct(); deviceRegistry().profile().slug = "dev"; }
void tearDown() {}

// A complete, valid config with DISTINCTIVE secrets (so leaks are easy to grep for).
static const char* SECRET_WIFI = "wifiSECRET-xyz123";
static const char* SECRET_TOKEN = "mgt_TOKENSECRET_abcdef";
static const char* SECRET_MQTT = "mqttSECRET-pw";
static const char* SECRET_OTA = "otaSECRET-pw";
static const char* SECRET_PIN = "73190284";

static CoreConfig mk(const char* pin) { CoreConfig c; initCoreDefaults(c, "1a2b", pin); return c; }
static CoreConfig good() {
    CoreConfig c = mk(SECRET_PIN);
    c.wifi_ssid = "HomeNet";
    c.wifi_pass = SECRET_WIFI;
    c.gateway_host = "gateway.example.org";
    c.tunnel_token = SECRET_TOKEN;
    c.mqtt_enabled = true;
    c.mqtt_host = "192.168.1.10";
    c.mqtt_user = "mqttuser";
    c.mqtt_pass = SECRET_MQTT;
    c.ota_password = SECRET_OTA;
    return c;
}
static bool errFor(const std::vector<std::string>& e, const char* field) {
    std::string p = std::string(field) + ":";
    for (auto& s : e) if (s.compare(0, p.size(), p) == 0) return true;
    return false;
}
static std::vector<std::string> errs(CoreConfig c) { return validate(c); }
static bool leaks(const std::string& text) {
    for (const char* s : {SECRET_WIFI, SECRET_TOKEN, SECRET_MQTT, SECRET_OTA, SECRET_PIN})
        if (text.find(s) != std::string::npos) return true;
    return false;
}

void test_prefix_override_and_follows_name() {
    CoreConfig c = good();
    c.device_name = "bench-2";
    TEST_ASSERT_EQUAL_STRING("dev/bench-2", effectiveMqttPrefix(c).c_str());
    c.mqtt_prefix = "lab/a";
    TEST_ASSERT_EQUAL_STRING("lab/a", effectiveMqttPrefix(c).c_str());
}
void test_setup_pin_from_random_is_8_digits_zero_padded() {
    TEST_ASSERT_EQUAL_STRING("00000000", setupPinFromRandom(0).c_str());
    TEST_ASSERT_EQUAL_STRING("00000042", setupPinFromRandom(42).c_str());
    TEST_ASSERT_EQUAL_STRING("00000007", setupPinFromRandom(100000007u).c_str());   // modulo 1e8
    for (uint32_t r : {1u, 99999999u, 0xFFFFFFFFu, 123456789u}) {
        std::string p = setupPinFromRandom(r);
        TEST_ASSERT_EQUAL(8, p.size());
        for (char ch : p) TEST_ASSERT_TRUE(ch >= '0' && ch <= '9');
    }
}

void test_good_config_is_valid_and_complete() {
    CoreConfig c = good();
    TEST_ASSERT_EQUAL(0, validate(c).size());
    TEST_ASSERT_TRUE(isComplete(c));
    TEST_ASSERT_EQUAL(0, missingRequired(c).size());
}
void test_device_name() {
    const std::string n32(32, 'a');
    for (const char* ok : {"a", "dev-1a2b", "bench-02", "0", n32.c_str()}) {
        CoreConfig c = good(); c.device_name = ok;
        TEST_ASSERT_FALSE_MESSAGE(errFor(errs(c), "device_name"), ok);
    }
    for (const char* bad : {"", "Has Space", "under_score", "dot.name", "ünï", "a/b"}) {
        CoreConfig c = good(); c.device_name = bad;
        TEST_ASSERT_TRUE_MESSAGE(errFor(errs(c), "device_name"), bad);
    }
    CoreConfig c = good(); c.device_name = std::string(33, 'a');
    TEST_ASSERT_TRUE(errFor(errs(c), "device_name"));
    TEST_ASSERT_TRUE(isValidDeviceName("x-y"));
    TEST_ASSERT_FALSE(isValidDeviceName("X"));
}
void test_device_name_is_normalised_trimmed_lowercased() {
    CoreConfig c = good(); c.device_name = "  Bench-1 ";
    TEST_ASSERT_EQUAL(0, validate(c).size());
    TEST_ASSERT_EQUAL_STRING("bench-1", c.device_name.c_str());
}
void test_wifi_ssid() {
    CoreConfig c = good(); c.wifi_ssid = std::string(32, 'x');
    TEST_ASSERT_FALSE(errFor(errs(c), "wifi_ssid"));
    c.wifi_ssid = std::string(33, 'x');
    TEST_ASSERT_TRUE(errFor(errs(c), "wifi_ssid"));
    c.wifi_ssid = "bad\nssid";
    TEST_ASSERT_TRUE(errFor(errs(c), "wifi_ssid"));
    c.wifi_ssid = "My Home WiFi";                      // spaces are legal in SSIDs
    TEST_ASSERT_FALSE(errFor(errs(c), "wifi_ssid"));
}
void test_wifi_pass() {
    CoreConfig c = good();
    for (const char* ok : {"", "12345678", "a long passphrase with spaces!"}) { c.wifi_pass = ok; TEST_ASSERT_FALSE_MESSAGE(errFor(errs(c), "wifi_pass"), ok); }
    c.wifi_pass = std::string(63, 'p'); TEST_ASSERT_FALSE(errFor(errs(c), "wifi_pass"));
    c.wifi_pass = std::string(64, 'a'); TEST_ASSERT_FALSE(errFor(errs(c), "wifi_pass"));   // 64 hex chars = raw PSK
    c.wifi_pass = std::string(64, 'g'); TEST_ASSERT_TRUE(errFor(errs(c), "wifi_pass"));
    c.wifi_pass = "short"; TEST_ASSERT_TRUE(errFor(errs(c), "wifi_pass"));
    c.wifi_pass = std::string(65, 'p'); TEST_ASSERT_TRUE(errFor(errs(c), "wifi_pass"));
    c.wifi_pass = "tab\tinside"; TEST_ASSERT_TRUE(errFor(errs(c), "wifi_pass"));
}
void test_gateway_host_syntax() {
    for (const char* ok : {"gateway.example.com", "a", "my-host", "10.0.0.5", "192.168.1.200", "sub.domain.example.org", "xn--bcher-kva.example"}) {
        CoreConfig c = good(); c.gateway_host = ok;
        TEST_ASSERT_FALSE_MESSAGE(errFor(errs(c), "gateway_host"), ok);
    }
    for (const char* bad : {"-bad.example", "bad-.example", "bad..example", ".lead", "trail.", "has space.com", "under_score.com",
                            "999.1.1.1", "1.2.3", "1.2.3.4.5", "http://x.com", "x.com/path", "x.com:443", "[::1]", "a$b"}) {
        CoreConfig c = good(); c.gateway_host = bad;
        TEST_ASSERT_TRUE_MESSAGE(errFor(errs(c), "gateway_host"), bad);
    }
    CoreConfig c = good(); c.gateway_host = std::string(64, 'a') + ".com";     // label > 63
    TEST_ASSERT_TRUE(errFor(errs(c), "gateway_host"));
    c.gateway_host = std::string(254, 'a');
    TEST_ASSERT_TRUE(errFor(errs(c), "gateway_host"));
    c = good(); c.gateway_host = "  GATEWAY.Example.ORG ";
    TEST_ASSERT_EQUAL(0, validate(c).size());
    TEST_ASSERT_EQUAL_STRING("gateway.example.org", c.gateway_host.c_str());
    TEST_ASSERT_TRUE(isValidHost("10.1.2.3"));
    TEST_ASSERT_FALSE(isValidHost("10.1.2.256"));
}
void test_ports() {
    CoreConfig c = good();
    c.gateway_port = 0; TEST_ASSERT_TRUE(errFor(errs(c), "gateway_port"));
    c.gateway_port = 1; TEST_ASSERT_FALSE(errFor(errs(c), "gateway_port"));
    c.gateway_port = 65535; TEST_ASSERT_FALSE(errFor(errs(c), "gateway_port"));
    c.mqtt_port = 0; TEST_ASSERT_TRUE(errFor(errs(c), "mqtt_port"));
    c.mqtt_port = 8883; TEST_ASSERT_FALSE(errFor(errs(c), "mqtt_port"));
}
void test_gateway_auth_enroll_code_is_reserved() {
    CoreConfig c = good(); c.gateway_auth = GatewayAuth::EnrollCode;
    auto e = errs(c);
    TEST_ASSERT_TRUE(errFor(e, "gateway_auth"));
}
void test_tunnel_token_shape() {
    CoreConfig c = good();
    for (const char* ok : {"mgt_abcd", "mgt_Zk3-_x.Y~9"}) { c.tunnel_token = ok; TEST_ASSERT_FALSE_MESSAGE(errFor(errs(c), "tunnel_token"), ok); }
    c.tunnel_token = "mgt_" + std::string(124, 'a'); TEST_ASSERT_FALSE(errFor(errs(c), "tunnel_token"));   // 128 total
    c.tunnel_token = "mgt_" + std::string(125, 'a'); TEST_ASSERT_TRUE(errFor(errs(c), "tunnel_token"));
    for (const char* bad : {"mgt_abc", "abcd_efghij", "MGT_abcdefgh", "mgt_ab cd", "mgt_ab\ncd", "mgt_\xC3\xA9tokenxx"}) {
        c.tunnel_token = bad; TEST_ASSERT_TRUE_MESSAGE(errFor(errs(c), "tunnel_token"), bad);
    }
}
void test_validation_messages_never_contain_secret_values() {
    CoreConfig c = good();
    c.tunnel_token = "mgt_x";                  // invalid, distinctive prefix irrelevant: use secrets in bad fields
    c.wifi_pass = std::string("short") ;
    c.mqtt_pass = std::string(80, 'Q');
    c.ota_password = "tiny";
    std::string all;
    for (auto& e : validate(c)) all += e + "\n";
    TEST_ASSERT_TRUE(all.find("mgt_x") == std::string::npos);
    TEST_ASSERT_TRUE(all.find("short") == std::string::npos);
    TEST_ASSERT_TRUE(all.find("tiny") == std::string::npos);
    TEST_ASSERT_TRUE(all.find(std::string(80, 'Q')) == std::string::npos);
}
void test_mqtt_block() {
    CoreConfig c = good();
    c.mqtt_host = "bad host"; TEST_ASSERT_TRUE(errFor(errs(c), "mqtt_host"));
    c.mqtt_enabled = false; c.mqtt_host = "bad host";            // disabled + garbage host still flagged if non-empty
    TEST_ASSERT_TRUE(errFor(errs(c), "mqtt_host"));
    c = good(); c.mqtt_host = "";                                // enabled without host
    TEST_ASSERT_TRUE(errFor(errs(c), "mqtt_host"));
    c = good(); c.mqtt_enabled = false; c.mqtt_host = "";
    TEST_ASSERT_EQUAL(0, errs(c).size());
    c = good(); c.mqtt_user = std::string(65, 'u'); TEST_ASSERT_TRUE(errFor(errs(c), "mqtt_user"));
    c = good(); c.mqtt_pass = std::string(65, 'p'); TEST_ASSERT_TRUE(errFor(errs(c), "mqtt_pass"));
    const std::string p65(65, 'a');
    for (const char* bad : {"/lead", "trail/", "a//b", "wild#card", "plus+sign", "has space", p65.c_str()}) {
        c = good(); c.mqtt_prefix = bad; TEST_ASSERT_TRUE_MESSAGE(errFor(errs(c), "mqtt_prefix"), bad);
    }
    for (const char* ok : {"dev/zk", "lab_a/lamp-1", "x"}) {
        c = good(); c.mqtt_prefix = ok; TEST_ASSERT_FALSE_MESSAGE(errFor(errs(c), "mqtt_prefix"), ok);
    }
}
void test_mqtt_tls_is_part_of_config_equality_and_survives_a_store_roundtrip() {
    CoreConfig a = good(), b = good();
    TEST_ASSERT_TRUE(a == b);
    b.mqtt_tls = !a.mqtt_tls;
    TEST_ASSERT_TRUE(a != b);
    MemConfigStore store;
    TEST_ASSERT_TRUE(store.save(b));
    CoreConfig loaded;
    TEST_ASSERT_TRUE(store.load(loaded));
    TEST_ASSERT_EQUAL(b.mqtt_tls, loaded.mqtt_tls);
}
void test_mqtt_prefix_rules_for_topics() {
    CoreConfig c = good();
    for (const char* bad : {"a+b", "a/#", "#", "+", "/lead", "trail/", "a//b", "has space", "ünï"}) {
        c = good(); c.mqtt_prefix = bad; TEST_ASSERT_TRUE_MESSAGE(errFor(errs(c), "mqtt_prefix"), bad);
    }
    c = good(); c.mqtt_prefix = std::string(64, 'a'); TEST_ASSERT_FALSE(errFor(errs(c), "mqtt_prefix"));
    c = good(); c.mqtt_prefix = std::string(65, 'a'); TEST_ASSERT_TRUE(errFor(errs(c), "mqtt_prefix"));
    c = good(); c.mqtt_prefix = "dev/lab-lamp"; TEST_ASSERT_FALSE(errFor(errs(c), "mqtt_prefix"));
    c = good(); c.mqtt_prefix = ""; TEST_ASSERT_FALSE(errFor(errs(c), "mqtt_prefix"));                 // empty = default
    c.device_name = "dev-1a2b";
    TEST_ASSERT_EQUAL_STRING("dev/dev-1a2b", effectiveMqttPrefix(c).c_str());
}
void test_ota_password() {
    CoreConfig c = good();
    c.ota_password = ""; TEST_ASSERT_FALSE(errFor(errs(c), "ota_password"));      // empty = OTA off
    c.ota_password = "1234567"; TEST_ASSERT_TRUE(errFor(errs(c), "ota_password"));
    c.ota_password = "12345678"; TEST_ASSERT_FALSE(errFor(errs(c), "ota_password"));
    c.ota_password = std::string(65, 'o'); TEST_ASSERT_TRUE(errFor(errs(c), "ota_password"));
}
void test_setup_pin() {
    CoreConfig c = good();
    for (const char* bad : {"", "1234567", "123456789", "abcdefgh", "1234 678"}) { c.setup_pin = bad; TEST_ASSERT_TRUE_MESSAGE(errFor(errs(c), "setup_pin"), bad); }
    c.setup_pin = "00000000"; TEST_ASSERT_FALSE(errFor(errs(c), "setup_pin"));
}
void test_missing_required_lists_each_field() {
    CoreConfig c = good();
    c.wifi_ssid = ""; c.gateway_host = ""; c.tunnel_token = "";
    auto m = missingRequired(c);
    TEST_ASSERT_EQUAL(3, m.size());
    c = good(); c.tunnel_token = "";
    m = missingRequired(c);
    TEST_ASSERT_EQUAL(1, m.size());
    TEST_ASSERT_TRUE(m[0].find("tunnel_token") != std::string::npos);
    TEST_ASSERT_FALSE(isComplete(c));
}
void test_is_complete_false_when_any_field_invalid() {
    CoreConfig c = good(); c.gateway_port = 0;
    TEST_ASSERT_FALSE(isComplete(c));
}

void test_mem_store_roundtrip_and_erase() {
    MemConfigStore s;
    CoreConfig out;
    TEST_ASSERT_FALSE(s.load(out));
    CoreConfig c = good();
    TEST_ASSERT_TRUE(s.save(c));
    TEST_ASSERT_TRUE(s.load(out));
    TEST_ASSERT_TRUE(out == c);
    c.device_name = "other";
    TEST_ASSERT_TRUE(out != c);
    s.erase();
    TEST_ASSERT_FALSE(s.load(out));
}

void test_mask_secret() {
    TEST_ASSERT_EQUAL_STRING("set", maskSecret("anything"));
    TEST_ASSERT_EQUAL_STRING("unset", maskSecret(""));
}
void test_ota_settings_are_validated() {
    CoreConfig c = good();
    for (const char* ok : {"off", "check", "install"}) { c.ota_auto = ok; TEST_ASSERT_FALSE_MESSAGE(errFor(errs(c), "ota_auto"), ok); }
    for (const char* bad : {"", "on", "OFF", "Install", "install ", "auto", "yes"}) { c.ota_auto = bad; TEST_ASSERT_TRUE_MESSAGE(errFor(errs(c), "ota_auto"), bad); }
    c.ota_auto = "off";
    for (uint32_t ok : {1u, 24u, 8760u}) { c.ota_interval_h = ok; TEST_ASSERT_FALSE(errFor(errs(c), "ota_interval_h")); }
    for (uint32_t bad : {0u, 8761u, 4000000000u}) { c.ota_interval_h = bad; TEST_ASSERT_TRUE_MESSAGE(errFor(errs(c), "ota_interval_h"), std::to_string(bad).c_str()); }
    c.ota_interval_h = 24;
    for (const char* ok : {"stable", "beta"}) { c.ota_channel = ok; TEST_ASSERT_FALSE_MESSAGE(errFor(errs(c), "ota_channel"), ok); }
    for (const char* bad : {"", "Stable", "nightly", "stable/", "../beta", "beta ", "dev", "Dev", "dev "}) { c.ota_channel = bad; TEST_ASSERT_TRUE_MESSAGE(errFor(errs(c), "ota_channel"), bad); }
}
// A production build (the default) never accepts the dev channel; a product that opts in at build time does.
void test_dev_channel_is_refused_unless_the_product_opts_in() {
    TEST_ASSERT_FALSE(deviceRegistry().profile().allow_dev_channel);           // default: production
    CoreConfig c = good();
    c.ota_channel = "dev";
    std::vector<std::string> e = errs(c);
    TEST_ASSERT_TRUE(errFor(e, "ota_channel"));
    bool said = false;
    for (auto& s : e) if (s == "ota_channel: must be stable or beta") said = true;
    TEST_ASSERT_TRUE_MESSAGE(said, "production lists only stable and beta");
    TEST_ASSERT_FALSE(isComplete(c));

    deviceRegistry().profile().allow_dev_channel = true;                        // a bench build
    for (const char* ok : {"stable", "beta", "dev"}) { c.ota_channel = ok; TEST_ASSERT_FALSE_MESSAGE(errFor(errs(c), "ota_channel"), ok); }
    for (const char* bad : {"", "Dev", "dev ", "dev/", "nightly"}) { c.ota_channel = bad; TEST_ASSERT_TRUE_MESSAGE(errFor(errs(c), "ota_channel"), bad); }
    c.ota_channel = "nightly";
    bool said3 = false;
    for (auto& s : errs(c)) if (s == "ota_channel: must be stable, beta or dev") said3 = true;
    TEST_ASSERT_TRUE(said3);
    c.ota_channel = "dev";
    TEST_ASSERT_TRUE(isComplete(c));
}
void test_channel_vocabulary_known_versus_allowed() {
    for (const char* k : {"stable", "beta", "dev"}) TEST_ASSERT_TRUE_MESSAGE(otaChannelKnown(k), k);
    for (const char* k : {"", "Dev", "nightly", "dev/", "../dev"}) TEST_ASSERT_FALSE_MESSAGE(otaChannelKnown(k), k);
    TEST_ASSERT_FALSE(otaChannelKnown(nullptr));
    TEST_ASSERT_TRUE(otaChannelValid("beta"));
    TEST_ASSERT_FALSE(otaChannelValid("dev"));                                  // the one-argument form is the production rule
    TEST_ASSERT_FALSE(otaChannelValid("dev", false));
    TEST_ASSERT_TRUE(otaChannelValid("dev", true));
    TEST_ASSERT_FALSE(otaChannelValid("nightly", true));
    TEST_ASSERT_EQUAL_STRING("stable", otaEffectiveChannel("dev", false));
    TEST_ASSERT_EQUAL_STRING("dev", otaEffectiveChannel("dev", true));
    TEST_ASSERT_EQUAL_STRING("beta", otaEffectiveChannel("beta", false));
    TEST_ASSERT_EQUAL_STRING("stable", otaEffectiveChannel("nightly", true));
    TEST_ASSERT_EQUAL_STRING("stable", otaEffectiveChannel(nullptr, true));
}
// A stored "dev" read by a production build: the boot falls back to stable with a warning instead of failing (setup mode).
void test_boot_fallback_turns_a_disallowed_channel_into_stable_with_a_warning() {
    CoreConfig c = good();
    c.ota_channel = "dev";
    std::string w = otaChannelBootFallback(c);
    TEST_ASSERT_EQUAL_STRING("stable", c.ota_channel.c_str());
    TEST_ASSERT_TRUE(w.find("dev") != std::string::npos);
    TEST_ASSERT_TRUE(w.find("stable") != std::string::npos);
    TEST_ASSERT_TRUE(isComplete(c));

    c.ota_channel = "beta";                                                     // allowed: untouched, no warning
    TEST_ASSERT_EQUAL_STRING("", otaChannelBootFallback(c).c_str());
    TEST_ASSERT_EQUAL_STRING("beta", c.ota_channel.c_str());

    c.ota_channel = "bad\x01chan";                                             // anything else unusable: stable too, printable warning
    w = otaChannelBootFallback(c);
    TEST_ASSERT_EQUAL_STRING("stable", c.ota_channel.c_str());
    TEST_ASSERT_TRUE(w.find('\x01') == std::string::npos);

    deviceRegistry().profile().allow_dev_channel = true;                        // a bench build keeps its dev channel
    c.ota_channel = "dev";
    TEST_ASSERT_EQUAL_STRING("", otaChannelBootFallback(c).c_str());
    TEST_ASSERT_EQUAL_STRING("dev", c.ota_channel.c_str());
}
void test_ota_settings_take_part_in_equality_and_never_make_a_config_incomplete() {
    CoreConfig a = good(), b = good();
    TEST_ASSERT_TRUE(a == b);
    b.ota_auto = "check"; TEST_ASSERT_TRUE(a != b); b = a;
    b.ota_interval_h = 6; TEST_ASSERT_TRUE(a != b); b = a;
    b.ota_channel = "beta"; TEST_ASSERT_TRUE(a != b);
    TEST_ASSERT_TRUE(isComplete(a));
    a.ota_auto = "install";
    TEST_ASSERT_TRUE(isComplete(a));
    MemConfigStore s; CoreConfig out;
    TEST_ASSERT_TRUE(s.save(a)); TEST_ASSERT_TRUE(s.load(out));
    TEST_ASSERT_EQUAL_STRING("install", out.ota_auto.c_str());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_prefix_override_and_follows_name);
    RUN_TEST(test_setup_pin_from_random_is_8_digits_zero_padded);
    RUN_TEST(test_good_config_is_valid_and_complete);
    RUN_TEST(test_device_name);
    RUN_TEST(test_device_name_is_normalised_trimmed_lowercased);
    RUN_TEST(test_wifi_ssid);
    RUN_TEST(test_wifi_pass);
    RUN_TEST(test_gateway_host_syntax);
    RUN_TEST(test_ports);
    RUN_TEST(test_gateway_auth_enroll_code_is_reserved);
    RUN_TEST(test_tunnel_token_shape);
    RUN_TEST(test_validation_messages_never_contain_secret_values);
    RUN_TEST(test_mqtt_block);
    RUN_TEST(test_mqtt_tls_is_part_of_config_equality_and_survives_a_store_roundtrip);
    RUN_TEST(test_mqtt_prefix_rules_for_topics);
    RUN_TEST(test_ota_password);
    RUN_TEST(test_setup_pin);
    RUN_TEST(test_missing_required_lists_each_field);
    RUN_TEST(test_is_complete_false_when_any_field_invalid);
    RUN_TEST(test_mem_store_roundtrip_and_erase);
    RUN_TEST(test_mask_secret);
    RUN_TEST(test_ota_settings_are_validated);
    RUN_TEST(test_dev_channel_is_refused_unless_the_product_opts_in);
    RUN_TEST(test_channel_vocabulary_known_versus_allowed);
    RUN_TEST(test_boot_fallback_turns_a_disallowed_channel_into_stable_with_a_warning);
    RUN_TEST(test_ota_settings_take_part_in_equality_and_never_make_a_config_incomplete);
    return UNITY_END();
}
