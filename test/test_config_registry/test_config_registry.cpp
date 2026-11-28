// The config registry with a FAKE product ("lamp"): declaration rules, the remote_settable safety rule, defaults, ordering.
#include <unity.h>
#include <cstring>
#include <string>
#include <vector>
#include "edc/config_registry.h"

void setUp() { deviceRegistry().resetProduct(); }
void tearDown() { deviceRegistry().resetProduct(); }

struct LampConfig : CoreConfig {
    uint16_t brightness = 50;
    uint32_t max_watts = 10;
    std::string api_key;
    std::unique_ptr<CoreConfig> clone() const override { return std::unique_ptr<CoreConfig>(new LampConfig(*this)); }
    void assignFrom(const CoreConfig& o) override { *this = static_cast<const LampConfig&>(o); }
    bool equals(const CoreConfig& o) const override {
        const LampConfig& l = static_cast<const LampConfig&>(o);
        return coreEquals(o) && brightness == l.brightness && max_watts == l.max_watts && api_key == l.api_key;
    }
};
static LampConfig& L(CoreConfig& c) { return static_cast<LampConfig&>(c); }
static const LampConfig& L(const CoreConfig& c) { return static_cast<const LampConfig&>(c); }

static SettingDef brightness() {
    SettingDef d;
    d.key = "brightness"; d.nvs_key = "bri"; d.type = SettingType::U16; d.def = "50"; d.max = 100; d.min = 1; d.hint = "a whole number 1..100";
    d.requires_reboot = false; d.remote_settable = true;
    d.get = [](const CoreConfig& c) { return std::to_string(L(c).brightness); };
    d.set = [](CoreConfig& c, const std::string& v) { L(c).brightness = (uint16_t)std::stoul(v); return true; };
    return d;
}
static SettingDef maxWatts() {
    SettingDef d;
    d.key = "max_watts"; d.nvs_key = "mw"; d.type = SettingType::U32; d.def = "10"; d.max = 60; d.min = 1; d.hint = "watts 1..60"; d.safety = true;
    d.get = [](const CoreConfig& c) { return std::to_string(L(c).max_watts); };
    d.set = [](CoreConfig& c, const std::string& v) { L(c).max_watts = (uint32_t)std::stoul(v); return true; };
    d.validate = [](const CoreConfig& c, std::vector<std::string>& e) { if (L(c).max_watts == 13) e.push_back("max_watts: unlucky"); };
    return d;
}
static SettingDef apiKey() {
    SettingDef d;
    d.key = "api_key"; d.nvs_key = "ak"; d.type = SettingType::Str; d.def = ""; d.secret = true;
    d.get = [](const CoreConfig& c) { return L(c).api_key; };
    d.set = [](CoreConfig& c, const std::string& v) { L(c).api_key = v; return true; };
    return d;
}
static std::vector<std::string> keys() {
    std::vector<std::string> k;
    for (const SettingDef& d : deviceRegistry().all()) k.push_back(d.key);
    return k;
}

// ---------------------------------------------------------------- the core
void test_core_settings_are_registered_in_the_documented_order() {
    const std::vector<std::string> expect = {"device_name", "wifi_ssid", "wifi_pass", "gateway_host", "gateway_port", "gateway_auth", "tunnel_token",
                                             "mqtt_enabled", "mqtt_host", "mqtt_port", "mqtt_tls", "mqtt_user", "mqtt_pass", "mqtt_prefix", "ota_password",
                                             "ota_auto", "ota_interval_h", "ota_channel", "setup_pin"};
    TEST_ASSERT_TRUE(keys() == expect);
}
void test_core_nvs_keys_are_the_ones_already_stored_on_devices() {
    const char* const want[][2] = {{"device_name", "dn"}, {"wifi_ssid", "ssid"}, {"wifi_pass", "wpass"}, {"gateway_host", "gh"}, {"gateway_port", "gp"},
                                   {"gateway_auth", "ga"}, {"tunnel_token", "tok"}, {"mqtt_enabled", "me"}, {"mqtt_host", "mh"}, {"mqtt_port", "mp"},
                                   {"mqtt_tls", "mtls"}, {"mqtt_user", "mu"}, {"mqtt_pass", "mpass"}, {"mqtt_prefix", "mpre"}, {"ota_password", "ota"},
                                   {"ota_auto", "oauto"}, {"ota_interval_h", "oint"}, {"ota_channel", "ochan"}, {"setup_pin", "pin"}};
    for (auto& w : want) {
        const SettingDef* d = deviceRegistry().find(w[0]);
        TEST_ASSERT_NOT_NULL_MESSAGE(d, w[0]);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(w[1], d->nvs_key, w[0]);
        TEST_ASSERT_TRUE_MESSAGE(d->core, w[0]);
    }
}
void test_core_defaults_equal_a_fresh_config() {
    CoreConfig fresh;
    for (const SettingDef& d : deviceRegistry().all()) TEST_ASSERT_EQUAL_STRING_MESSAGE(d.def, d.get(fresh).c_str(), d.key);
}
void test_every_setting_has_a_getter_and_a_setter_that_round_trip_the_default() {
    for (const SettingDef& d : deviceRegistry().all()) {
        TEST_ASSERT_NOT_NULL_MESSAGE(d.get, d.key);
        TEST_ASSERT_NOT_NULL_MESSAGE(d.set, d.key);
        CoreConfig c;
        TEST_ASSERT_TRUE_MESSAGE(d.set(c, d.def), d.key);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(d.def, d.get(c).c_str(), d.key);
    }
    CoreConfig c;
    const SettingDef* p = deviceRegistry().find("gateway_port");
    p->set(c, "8443");
    TEST_ASSERT_EQUAL(8443, c.gateway_port);
    deviceRegistry().find("mqtt_enabled")->set(c, "1");
    TEST_ASSERT_TRUE(c.mqtt_enabled);
    deviceRegistry().find("gateway_auth")->set(c, "1");
    TEST_ASSERT_TRUE(c.gateway_auth == GatewayAuth::EnrollCode);
    deviceRegistry().find("wifi_ssid")->set(c, "Net");
    TEST_ASSERT_EQUAL_STRING("Net", c.wifi_ssid.c_str());
}
void test_secrets_are_exactly_the_credentials() {
    std::vector<std::string> sec;
    for (const SettingDef& d : deviceRegistry().all()) if (d.secret) sec.push_back(d.key);
    const std::vector<std::string> expect = {"wifi_pass", "tunnel_token", "mqtt_pass", "ota_password", "setup_pin"};
    TEST_ASSERT_TRUE(sec == expect);
}
// D25: the owner approved remote changes of exactly these core settings (non-secret, non-safety, cannot cut the device off its gateway).
static const std::vector<std::string> kCoreRemote = {"mqtt_enabled", "mqtt_host", "mqtt_port", "ota_auto", "ota_interval_h", "ota_channel"};
void test_only_the_approved_core_settings_are_remote_settable() {
    std::vector<std::string> remote;
    for (const SettingDef& d : deviceRegistry().all()) {
        if (d.remote_settable) remote.push_back(d.key);
        TEST_ASSERT_EQUAL_MESSAGE(d.remote_settable, deviceRegistry().isRemoteSettable(d.key), d.key);
    }
    TEST_ASSERT_TRUE(remote == kCoreRemote);
    // never: a secret, the gateway (the remote path itself), the name / prefix (identity and topics), TLS, WiFi, the setup PIN
    for (const char* k : {"device_name", "wifi_ssid", "wifi_pass", "gateway_host", "gateway_port", "gateway_auth", "tunnel_token", "mqtt_tls",
                          "mqtt_user", "mqtt_pass", "mqtt_prefix", "ota_password", "setup_pin"}) {
        TEST_ASSERT_FALSE_MESSAGE(deviceRegistry().isRemoteSettable(k), k);
        CoreConfig c; std::string err;
        initCoreDefaults(c, "ab12", "12345678");
        CoreConfig before = c;
        const SettingDef* d = deviceRegistry().find(k);
        TEST_ASSERT_FALSE_MESSAGE(deviceRegistry().applyRemote(c, k, d->type == SettingType::Str ? "x" : d->def, err), k);
        TEST_ASSERT_TRUE_MESSAGE(before == c, k);
    }
}
void test_remote_ota_channel_is_only_stable_or_beta_even_when_the_build_allows_dev() {
    deviceRegistry().profile().allow_dev_channel = true;           // a bench build: the console may select dev, a remote caller never
    CoreConfig c; std::string err;
    initCoreDefaults(c, "ab12", "12345678");
    TEST_ASSERT_FALSE(deviceRegistry().applyRemote(c, "ota_channel", "dev", err));
    TEST_ASSERT_EQUAL_STRING("stable", c.ota_channel.c_str());
    TEST_ASSERT_TRUE_MESSAGE(err.find("stable|beta") != std::string::npos, err.c_str());
    TEST_ASSERT_TRUE_MESSAGE(deviceRegistry().applyRemote(c, "ota_channel", "beta", err), err.c_str());
    TEST_ASSERT_EQUAL_STRING("beta", c.ota_channel.c_str());
}
void test_remote_ota_auto_takes_its_three_modes_and_interval_its_range() {
    CoreConfig c; std::string err;
    initCoreDefaults(c, "ab12", "12345678");
    TEST_ASSERT_FALSE(deviceRegistry().applyRemote(c, "ota_auto", "sometimes", err));
    TEST_ASSERT_TRUE_MESSAGE(deviceRegistry().applyRemote(c, "ota_auto", "check", err), err.c_str());
    TEST_ASSERT_EQUAL_STRING("check", c.ota_auto.c_str());
    TEST_ASSERT_FALSE(deviceRegistry().applyRemote(c, "ota_interval_h", "0", err));
    TEST_ASSERT_FALSE(deviceRegistry().applyRemote(c, "ota_interval_h", "8761", err));
    TEST_ASSERT_TRUE(deviceRegistry().applyRemote(c, "ota_interval_h", "6", err));
    TEST_ASSERT_EQUAL(6, c.ota_interval_h);
    TEST_ASSERT_EQUAL_STRING("off|check|install", deviceRegistry().find("ota_auto")->remote_choices);
    TEST_ASSERT_EQUAL_STRING("stable|beta", deviceRegistry().find("ota_channel")->remote_choices);
}
void test_the_ota_auto_settings_apply_without_a_reboot_and_the_rest_need_one() {
    for (const SettingDef& d : deviceRegistry().all()) {
        const bool live = !strcmp(d.key, "ota_auto") || !strcmp(d.key, "ota_interval_h");
        TEST_ASSERT_EQUAL_MESSAGE(!live, d.requires_reboot, d.key);
    }
}

// ---------------------------------------------------------------- declaring product settings
void test_a_product_registers_settings_between_the_core_head_and_tail() {
    std::string why;
    TEST_ASSERT_TRUE(deviceRegistry().add(brightness(), &why));
    TEST_ASSERT_TRUE(deviceRegistry().add(maxWatts(), &why));
    TEST_ASSERT_TRUE(deviceRegistry().add(apiKey(), &why));
    const std::vector<std::string> k = keys();
    TEST_ASSERT_EQUAL(22, (int)k.size());
    TEST_ASSERT_EQUAL_STRING("ota_password", k[14].c_str());
    TEST_ASSERT_EQUAL_STRING("brightness", k[15].c_str());
    TEST_ASSERT_EQUAL_STRING("max_watts", k[16].c_str());
    TEST_ASSERT_EQUAL_STRING("api_key", k[17].c_str());
    TEST_ASSERT_EQUAL_STRING("ota_auto", k[18].c_str());
    TEST_ASSERT_EQUAL_STRING("setup_pin", k[21].c_str());
    TEST_ASSERT_FALSE(deviceRegistry().find("brightness")->core);
}
void test_resetProduct_removes_only_product_settings_and_the_profile() {
    deviceRegistry().add(brightness());
    deviceRegistry().profile().slug = "lamp";
    deviceRegistry().resetProduct();
    TEST_ASSERT_EQUAL(19, (int)deviceRegistry().all().size());
    TEST_ASSERT_NULL(deviceRegistry().find("brightness"));
    TEST_ASSERT_EQUAL_STRING("device", deviceRegistry().profile().slug.c_str());
}
void test_add_refuses_malformed_or_clashing_declarations_and_registers_nothing() {
    struct Case { const char* name; SettingDef d; };
    std::vector<Case> cases;
    auto mut = [&](const char* name, void (*f)(SettingDef&)) { SettingDef d = brightness(); f(d); cases.push_back({name, d}); };
    mut("empty key", [](SettingDef& d) { d.key = ""; });
    mut("null key", [](SettingDef& d) { d.key = nullptr; });
    mut("upper case key", [](SettingDef& d) { d.key = "Brightness"; });
    mut("key with a space", [](SettingDef& d) { d.key = "bright ness"; });
    mut("key with a dash", [](SettingDef& d) { d.key = "bright-ness"; });
    mut("duplicate core key", [](SettingDef& d) { d.key = "wifi_ssid"; });
    mut("empty nvs key", [](SettingDef& d) { d.nvs_key = ""; });
    mut("nvs key too long", [](SettingDef& d) { d.nvs_key = "0123456789abcdef"; });
    mut("nvs key clashes with a core one", [](SettingDef& d) { d.nvs_key = "dn"; });
    mut("nvs key 'ver' is reserved", [](SettingDef& d) { d.nvs_key = "ver"; });
    mut("no getter", [](SettingDef& d) { d.get = nullptr; });
    mut("no setter", [](SettingDef& d) { d.set = nullptr; });
    mut("default does not parse", [](SettingDef& d) { d.def = "lots"; });
    mut("default above max", [](SettingDef& d) { d.def = "101"; });
    mut("default below min", [](SettingDef& d) { d.def = "0"; });
    mut("secret and remote_settable", [](SettingDef& d) { d.secret = true; });
    mut("safety and remote_settable", [](SettingDef& d) { d.safety = true; });
    mut("max below min", [](SettingDef& d) { d.min = 10; d.max = 5; });
    for (const Case& c : cases) {
        std::string why;
        TEST_ASSERT_FALSE_MESSAGE(deviceRegistry().add(c.d, &why), c.name);
        TEST_ASSERT_FALSE_MESSAGE(why.empty(), c.name);
        TEST_ASSERT_EQUAL_MESSAGE(19, (int)deviceRegistry().all().size(), c.name);
    }
    TEST_ASSERT_TRUE(deviceRegistry().add(brightness()));
    std::string why;
    TEST_ASSERT_FALSE_MESSAGE(deviceRegistry().add(brightness(), &why), "the same key twice");
    SettingDef other = maxWatts(); other.nvs_key = "bri";
    TEST_ASSERT_FALSE_MESSAGE(deviceRegistry().add(other, &why), "an nvs key a product setting already uses");
}
void test_a_refusal_names_the_rule_that_was_broken() {
    std::string why;
    SettingDef d = apiKey(); d.remote_settable = true;
    TEST_ASSERT_FALSE(deviceRegistry().add(d, &why));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, why.find("remote_settable"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, why.find("secret"));
    d = maxWatts(); d.remote_settable = true; why.clear();
    TEST_ASSERT_FALSE(deviceRegistry().add(d, &why));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, why.find("safety"));
}

// ---------------------------------------------------------------- the remote_settable safety rule
void test_remote_settable_defaults_to_false() {
    SettingDef d;
    TEST_ASSERT_FALSE(d.remote_settable);
    TEST_ASSERT_FALSE(d.secret);
    TEST_ASSERT_FALSE(d.safety);
}
void test_remoteAllowed_is_false_for_secret_or_safety_whatever_the_flag_says() {
    SettingDef d = brightness();
    TEST_ASSERT_TRUE(ConfigRegistry::remoteAllowed(d));
    d.remote_settable = false;
    TEST_ASSERT_FALSE(ConfigRegistry::remoteAllowed(d));
    d = brightness(); d.secret = true;
    TEST_ASSERT_FALSE(ConfigRegistry::remoteAllowed(d));
    d = brightness(); d.safety = true;
    TEST_ASSERT_FALSE(ConfigRegistry::remoteAllowed(d));
    d = brightness(); d.secret = true; d.safety = true;
    TEST_ASSERT_FALSE(ConfigRegistry::remoteAllowed(d));
}
void test_applyRemote_changes_only_a_remote_settable_setting_and_validates_first() {
    deviceRegistry().add(brightness());
    deviceRegistry().add(maxWatts());
    deviceRegistry().add(apiKey());
    LampConfig c; std::string err;
    TEST_ASSERT_TRUE(deviceRegistry().isRemoteSettable("brightness"));
    TEST_ASSERT_FALSE(deviceRegistry().isRemoteSettable("max_watts"));
    TEST_ASSERT_FALSE(deviceRegistry().isRemoteSettable("api_key"));
    TEST_ASSERT_FALSE(deviceRegistry().isRemoteSettable("no_such_key"));
    TEST_ASSERT_TRUE_MESSAGE(deviceRegistry().applyRemote(c, "brightness", "80", err), err.c_str());
    TEST_ASSERT_EQUAL(80, c.brightness);
    LampConfig before = c;
    for (const char* bad : {"0", "101", "-1", "", "abc", "8.5", "80 ", " 80", "+5", "99999999999"}) {
        TEST_ASSERT_FALSE_MESSAGE(deviceRegistry().applyRemote(c, "brightness", bad, err), bad);
        TEST_ASSERT_FALSE(err.empty());
        TEST_ASSERT_TRUE_MESSAGE(before == c, bad);
    }
    TEST_ASSERT_FALSE(deviceRegistry().applyRemote(c, "max_watts", "5", err));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, err.find("not remotely"));
    TEST_ASSERT_FALSE(deviceRegistry().applyRemote(c, "api_key", "x", err));
    TEST_ASSERT_FALSE(deviceRegistry().applyRemote(c, "nope", "x", err));
    TEST_ASSERT_FALSE(deviceRegistry().applyRemote(c, "wifi_pass", "hunter22", err));
    TEST_ASSERT_TRUE(before == c);
}
void test_applyRemote_runs_the_product_validator_and_rolls_back() {
    SettingDef d = brightness();
    d.validate = [](const CoreConfig& c, std::vector<std::string>& e) { if (L(c).brightness == 13) e.push_back("brightness: unlucky"); };
    deviceRegistry().add(d);
    LampConfig c; std::string err;
    TEST_ASSERT_FALSE(deviceRegistry().applyRemote(c, "brightness", "13", err));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, err.find("unlucky"));
    TEST_ASSERT_EQUAL_MESSAGE(50, c.brightness, "a rejected change leaves the config as it was");
}

// ---------------------------------------------------------------- parse
void test_parse_enforces_type_and_range() {
    deviceRegistry().add(brightness());
    const SettingDef* d = deviceRegistry().find("brightness");
    std::string canon;
    TEST_ASSERT_TRUE(deviceRegistry().parse(*d, "100", canon)); TEST_ASSERT_EQUAL_STRING("100", canon.c_str());
    TEST_ASSERT_TRUE(deviceRegistry().parse(*d, "1", canon));
    TEST_ASSERT_FALSE(deviceRegistry().parse(*d, "101", canon));
    TEST_ASSERT_FALSE(deviceRegistry().parse(*d, "0", canon));
    TEST_ASSERT_FALSE(deviceRegistry().parse(*d, "007x", canon));
    const SettingDef* g = deviceRegistry().find("gateway_port");
    TEST_ASSERT_TRUE(deviceRegistry().parse(*g, "65535", canon));
    TEST_ASSERT_FALSE(deviceRegistry().parse(*g, "65536", canon));
    TEST_ASSERT_FALSE(deviceRegistry().parse(*g, "0", canon));
    const SettingDef* b = deviceRegistry().find("mqtt_enabled");
    for (const char* t : {"on", "yes", "true", "1", "ON", "True"}) { TEST_ASSERT_TRUE_MESSAGE(deviceRegistry().parse(*b, t, canon), t); TEST_ASSERT_EQUAL_STRING("1", canon.c_str()); }
    for (const char* t : {"off", "no", "false", "0", "OFF"}) { TEST_ASSERT_TRUE_MESSAGE(deviceRegistry().parse(*b, t, canon), t); TEST_ASSERT_EQUAL_STRING("0", canon.c_str()); }
    TEST_ASSERT_FALSE(deviceRegistry().parse(*b, "maybe", canon));
    const SettingDef* s = deviceRegistry().find("device_name");
    TEST_ASSERT_TRUE(deviceRegistry().parse(*s, "anything goes here", canon));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_core_settings_are_registered_in_the_documented_order);
    RUN_TEST(test_core_nvs_keys_are_the_ones_already_stored_on_devices);
    RUN_TEST(test_core_defaults_equal_a_fresh_config);
    RUN_TEST(test_every_setting_has_a_getter_and_a_setter_that_round_trip_the_default);
    RUN_TEST(test_secrets_are_exactly_the_credentials);
    RUN_TEST(test_only_the_approved_core_settings_are_remote_settable);
    RUN_TEST(test_remote_ota_channel_is_only_stable_or_beta_even_when_the_build_allows_dev);
    RUN_TEST(test_remote_ota_auto_takes_its_three_modes_and_interval_its_range);
    RUN_TEST(test_the_ota_auto_settings_apply_without_a_reboot_and_the_rest_need_one);
    RUN_TEST(test_a_product_registers_settings_between_the_core_head_and_tail);
    RUN_TEST(test_resetProduct_removes_only_product_settings_and_the_profile);
    RUN_TEST(test_add_refuses_malformed_or_clashing_declarations_and_registers_nothing);
    RUN_TEST(test_a_refusal_names_the_rule_that_was_broken);
    RUN_TEST(test_remote_settable_defaults_to_false);
    RUN_TEST(test_remoteAllowed_is_false_for_secret_or_safety_whatever_the_flag_says);
    RUN_TEST(test_applyRemote_changes_only_a_remote_settable_setting_and_validates_first);
    RUN_TEST(test_applyRemote_runs_the_product_validator_and_rolls_back);
    RUN_TEST(test_parse_enforces_type_and_range);
    return UNITY_END();
}
