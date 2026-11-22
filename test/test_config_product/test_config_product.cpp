// A product's settings flowing through validate / show / status JSON / copy / store, with a fake "lamp" product.
#include <unity.h>
#include <ArduinoJson.h>
#include <string>
#include "edc/config_registry.h"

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
static const char* SECRET = "lamp-API-SECRET-77";

void setUp() {
    deviceRegistry().resetProduct();
    deviceRegistry().profile().slug = "lamp";
    SettingDef b;
    b.key = "brightness"; b.nvs_key = "bri"; b.type = SettingType::U16; b.def = "50"; b.min = 1; b.max = 100; b.hint = "1..100";
    b.get = [](const CoreConfig& c) { return std::to_string(L(c).brightness); };
    b.set = [](CoreConfig& c, const std::string& v) { L(c).brightness = (uint16_t)std::stoul(v); return true; };
    b.validate = [](const CoreConfig& c, std::vector<std::string>& e) { if (L(c).brightness < 1 || L(c).brightness > 100) e.push_back("brightness: must be 1..100"); };
    b.show = [](const CoreConfig& c) { return std::to_string(L(c).brightness) + " %"; };
    b.json = [](const CoreConfig& c, JsonObject o) { o["brightness_pct"] = L(c).brightness; };
    SettingDef k;
    k.key = "api_key"; k.nvs_key = "ak"; k.type = SettingType::Str; k.def = ""; k.secret = true;
    k.get = [](const CoreConfig& c) { return L(c).api_key; };
    k.set = [](CoreConfig& c, const std::string& v) { L(c).api_key = v; return true; };
    TEST_ASSERT_TRUE(deviceRegistry().add(b));
    TEST_ASSERT_TRUE(deviceRegistry().add(k));
}
void tearDown() { deviceRegistry().resetProduct(); }

static LampConfig good() {
    LampConfig c;
    initCoreDefaults(c, "ab12", "12345678");
    c.wifi_ssid = "Net"; c.gateway_host = "gw.example.com"; c.tunnel_token = "mgt_abcdefgh";
    c.api_key = SECRET;
    return c;
}

void test_the_slug_names_the_device_and_the_default_mqtt_prefix() {
    LampConfig c; initCoreDefaults(c, "ab12", "12345678");
    TEST_ASSERT_EQUAL_STRING("lamp-ab12", c.device_name.c_str());
    TEST_ASSERT_EQUAL_STRING("lamp/lamp-ab12", effectiveMqttPrefix(c).c_str());
    c.mqtt_prefix = "x/y";
    TEST_ASSERT_EQUAL_STRING("x/y", effectiveMqttPrefix(c).c_str());
}
void test_clone_assign_and_equals_keep_the_product_part() {
    LampConfig a = good();
    a.brightness = 77;
    std::unique_ptr<CoreConfig> b = a.clone();
    TEST_ASSERT_EQUAL(77, L(*b).brightness);
    TEST_ASSERT_TRUE(a == *b);
    L(*b).brightness = 78;
    TEST_ASSERT_TRUE(a != *b);
    TEST_ASSERT_EQUAL_MESSAGE(77, a.brightness, "a clone is independent");
    LampConfig c;
    c.assignFrom(*b);
    TEST_ASSERT_EQUAL(78, c.brightness);
    TEST_ASSERT_EQUAL_STRING(SECRET, c.api_key.c_str());
    TEST_ASSERT_TRUE(c == *b);
    LampConfig d = c; d.api_key = "other";
    TEST_ASSERT_TRUE(d != c);
}
void test_validate_runs_the_product_validators_between_the_core_head_and_tail_checks() {
    LampConfig c = good();
    c.brightness = 0;
    c.ota_channel = "nightly";
    c.mqtt_pass = std::string(80, 'x');
    std::vector<std::string> e = validate(c);
    std::vector<std::string> fields;
    for (auto& s : e) fields.push_back(s.substr(0, s.find(':')));
    const std::vector<std::string> expect = {"mqtt_pass", "brightness", "ota_channel"};
    TEST_ASSERT_TRUE(fields == expect);
    c.brightness = 10; c.ota_channel = "stable"; c.mqtt_pass.clear();
    TEST_ASSERT_TRUE(validate(c).empty());
    TEST_ASSERT_TRUE(isComplete(c));
    c.brightness = 101;
    TEST_ASSERT_FALSE(isComplete(c));
}
void test_show_lists_product_keys_after_the_core_ones_masks_secrets_and_uses_the_product_text() {
    std::string s = renderShow(good());
    TEST_ASSERT_NOT_EQUAL(std::string::npos, s.find("brightness = 50 %\n"));
    TEST_ASSERT_NOT_EQUAL(std::string::npos, s.find("api_key = set\n"));
    TEST_ASSERT_EQUAL_MESSAGE(std::string::npos, s.find(SECRET), "a secret never appears");
    TEST_ASSERT_TRUE(s.find("ota_password") < s.find("brightness"));
    TEST_ASSERT_TRUE(s.find("brightness") < s.find("ota_auto"));
    TEST_ASSERT_TRUE(s.find("ota_channel") < s.find("setup_pin"));
    size_t lines = 0; for (char ch : s) lines += ch == '\n';
    TEST_ASSERT_EQUAL((int)deviceRegistry().all().size(), (int)lines);
}
void test_status_json_has_the_product_fields_and_never_a_secret() {
    std::string j = configStatusJson(good(), "1.0.0");
    TEST_ASSERT_EQUAL_MESSAGE(std::string::npos, j.find(SECRET), j.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(std::string::npos, j.find("mgt_abcdefgh"), "the tunnel token is masked");
    JsonDocument d; TEST_ASSERT_FALSE(deserializeJson(d, j));
    TEST_ASSERT_EQUAL(50, d["brightness_pct"].as<int>());
    TEST_ASSERT_EQUAL_STRING("set", d["api_key"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("1.0.0", d["fw_version"].as<const char*>());
    TEST_ASSERT_TRUE(d["configured"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("lamp/lamp-ab12", d["mqtt_prefix"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("token", d["gateway_auth"].as<const char*>());
}
void test_mem_store_keeps_the_product_part() {
    MemConfigStoreT<LampConfig> s;
    LampConfig c = good(); c.brightness = 33;
    TEST_ASSERT_TRUE(s.save(c));
    LampConfig out;
    TEST_ASSERT_TRUE(s.load(out));
    TEST_ASSERT_EQUAL(33, out.brightness);
    TEST_ASSERT_TRUE(out == c);
    s.erase();
    TEST_ASSERT_FALSE(s.load(out));
    s.failSave = true;
    TEST_ASSERT_FALSE(s.save(c));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_the_slug_names_the_device_and_the_default_mqtt_prefix);
    RUN_TEST(test_clone_assign_and_equals_keep_the_product_part);
    RUN_TEST(test_validate_runs_the_product_validators_between_the_core_head_and_tail_checks);
    RUN_TEST(test_show_lists_product_keys_after_the_core_ones_masks_secrets_and_uses_the_product_text);
    RUN_TEST(test_status_json_has_the_product_fields_and_never_a_secret);
    RUN_TEST(test_mem_store_keeps_the_product_part);
    return UNITY_END();
}
