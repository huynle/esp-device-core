// RegistryConfigStore against a fake key/value backend: key names and storage types are what devices already have in flash.
#include <unity.h>
#include <map>
#include <string>
#include <vector>
#include "edc/config_store.h"

// ---------------------------------------------------------------- fake backend that remembers the TYPE each key was written with
struct FakeKv : IKvStore {
    struct Val { char type; std::string s; };   // 'S' string, 'B' bool, 'C' u8, 'H' u16, 'I' u32
    std::map<std::string, Val> m;
    bool canOpen = true, failPuts = false, open = false, readOnly = false;
    std::vector<std::string> writeOrder;
    bool begin(bool ro) override { open = canOpen; readOnly = ro; return canOpen; }
    void end() override { open = false; }
    bool isKey(const char* k) override { return m.count(k) > 0; }
    std::string getString(const char* k, const std::string& d) override { auto i = m.find(k); return i != m.end() && i->second.type == 'S' ? i->second.s : d; }
    bool getBool(const char* k, bool d) override { auto i = m.find(k); return i != m.end() && i->second.type == 'B' ? i->second.s == "1" : d; }
    uint8_t getU8(const char* k, uint8_t d) override { auto i = m.find(k); return i != m.end() && i->second.type == 'C' ? (uint8_t)std::stoul(i->second.s) : d; }
    uint16_t getU16(const char* k, uint16_t d) override { auto i = m.find(k); return i != m.end() && i->second.type == 'H' ? (uint16_t)std::stoul(i->second.s) : d; }
    uint32_t getU32(const char* k, uint32_t d) override { auto i = m.find(k); return i != m.end() && i->second.type == 'I' ? (uint32_t)std::stoul(i->second.s) : d; }
    size_t put(const char* k, char t, const std::string& s) { if (failPuts || readOnly) return 0; m[k] = {t, s}; writeOrder.push_back(k); return 1 + s.size(); }
    size_t putString(const char* k, const std::string& v) override { return put(k, 'S', v) ? 1 + v.size() : (v.empty() && !failPuts && !readOnly); }
    size_t putBool(const char* k, bool v) override { return put(k, 'B', v ? "1" : "0") ? 1 : 0; }
    size_t putU8(const char* k, uint8_t v) override { return put(k, 'C', std::to_string(v)) ? 1 : 0; }
    size_t putU16(const char* k, uint16_t v) override { return put(k, 'H', std::to_string(v)) ? 2 : 0; }
    size_t putU32(const char* k, uint32_t v) override { return put(k, 'I', std::to_string(v)) ? 4 : 0; }
    void remove(const char* k) override { m.erase(k); }
    void clear() override { m.clear(); }
    std::string at(const char* k) { return m.count(k) ? std::string(1, m[k].type) + ":" + m[k].s : "<absent>"; }
};

struct LampConfig : CoreConfig {
    uint16_t brightness = 50;
    uint32_t max_watts = 10;
    std::unique_ptr<CoreConfig> clone() const override { return std::unique_ptr<CoreConfig>(new LampConfig(*this)); }
    void assignFrom(const CoreConfig& o) override { *this = static_cast<const LampConfig&>(o); }
    bool equals(const CoreConfig& o) const override {
        const LampConfig& l = static_cast<const LampConfig&>(o);
        return coreEquals(o) && brightness == l.brightness && max_watts == l.max_watts;
    }
};
static LampConfig& L(CoreConfig& c) { return static_cast<LampConfig&>(c); }
static const LampConfig& L(const CoreConfig& c) { return static_cast<const LampConfig&>(c); }

void setUp() {
    deviceRegistry().resetProduct();
    SettingDef b;
    b.key = "brightness"; b.nvs_key = "bri"; b.type = SettingType::U16; b.def = "50"; b.min = 1; b.max = 100;
    b.get = [](const CoreConfig& c) { return std::to_string(L(c).brightness); };
    b.set = [](CoreConfig& c, const std::string& v) { L(c).brightness = (uint16_t)std::stoul(v); return true; };
    SettingDef w;
    w.key = "max_watts"; w.nvs_key = "mw"; w.type = SettingType::U32; w.def = "10"; w.min = 1; w.max = 60; w.safety = true;
    w.get = [](const CoreConfig& c) { return std::to_string(L(c).max_watts); };
    w.set = [](CoreConfig& c, const std::string& v) { L(c).max_watts = (uint32_t)std::stoul(v); return true; };
    deviceRegistry().add(b); deviceRegistry().add(w);
}
void tearDown() { deviceRegistry().resetProduct(); }

// What firmware 0.4.1 wrote into the legacy namespace (names and storage types), plus a product's two keys.
static void writeLegacyFlash(FakeKv& kv) {
    kv.m["ver"] = {'C', "1"};
    kv.m["dn"] = {'S', "bench-1"}; kv.m["ssid"] = {'S', "Net"}; kv.m["wpass"] = {'S', "wifipass1"}; kv.m["gh"] = {'S', "gw.example.com"};
    kv.m["gp"] = {'H', "8443"}; kv.m["ga"] = {'C', "0"}; kv.m["tok"] = {'S', "mgt_abcdefgh"}; kv.m["me"] = {'B', "1"}; kv.m["mh"] = {'S', "mq.example.com"};
    kv.m["mp"] = {'H', "8883"}; kv.m["mtls"] = {'B', "1"}; kv.m["mu"] = {'S', "u"}; kv.m["mpass"] = {'S', "mqttpass1"}; kv.m["mpre"] = {'S', "lab/x"};
    kv.m["ota"] = {'S', "otapass12"}; kv.m["oauto"] = {'S', "check"}; kv.m["oint"] = {'I', "6"}; kv.m["ochan"] = {'S', "beta"}; kv.m["pin"] = {'S', "12345678"};
    kv.m["bri"] = {'H', "70"}; kv.m["mw"] = {'I', "30"};
}

void test_load_reads_a_configuration_written_by_the_shipped_firmware() {
    FakeKv kv; writeLegacyFlash(kv);
    RegistryConfigStore st(kv);
    LampConfig c;
    TEST_ASSERT_TRUE(st.load(c));
    TEST_ASSERT_EQUAL_STRING("bench-1", c.device_name.c_str());
    TEST_ASSERT_EQUAL_STRING("Net", c.wifi_ssid.c_str());
    TEST_ASSERT_EQUAL_STRING("wifipass1", c.wifi_pass.c_str());
    TEST_ASSERT_EQUAL_STRING("gw.example.com", c.gateway_host.c_str());
    TEST_ASSERT_EQUAL(8443, c.gateway_port);
    TEST_ASSERT_TRUE(c.gateway_auth == GatewayAuth::TunnelToken);
    TEST_ASSERT_EQUAL_STRING("mgt_abcdefgh", c.tunnel_token.c_str());
    TEST_ASSERT_TRUE(c.mqtt_enabled);
    TEST_ASSERT_EQUAL_STRING("mq.example.com", c.mqtt_host.c_str());
    TEST_ASSERT_EQUAL(8883, c.mqtt_port);
    TEST_ASSERT_TRUE(c.mqtt_tls);
    TEST_ASSERT_EQUAL_STRING("u", c.mqtt_user.c_str());
    TEST_ASSERT_EQUAL_STRING("mqttpass1", c.mqtt_pass.c_str());
    TEST_ASSERT_EQUAL_STRING("lab/x", c.mqtt_prefix.c_str());
    TEST_ASSERT_EQUAL_STRING("otapass12", c.ota_password.c_str());
    TEST_ASSERT_EQUAL_STRING("check", c.ota_auto.c_str());
    TEST_ASSERT_EQUAL(6, c.ota_interval_h);
    TEST_ASSERT_EQUAL_STRING("beta", c.ota_channel.c_str());
    TEST_ASSERT_EQUAL_STRING("12345678", c.setup_pin.c_str());
    TEST_ASSERT_EQUAL(70, c.brightness);
    TEST_ASSERT_EQUAL(30, c.max_watts);
    TEST_ASSERT_TRUE_MESSAGE(kv.readOnly == false || !kv.open, "load opens read-only and closes the namespace");
    TEST_ASSERT_FALSE(kv.open);
}
void test_save_writes_exactly_the_same_keys_with_the_same_storage_types() {
    FakeKv kv; writeLegacyFlash(kv);
    FakeKv before = kv;
    RegistryConfigStore st(kv);
    LampConfig c;
    TEST_ASSERT_TRUE(st.load(c));
    kv.m.clear();
    TEST_ASSERT_TRUE(st.save(c));
    TEST_ASSERT_EQUAL(before.m.size(), kv.m.size());
    for (auto& e : before.m) {
        TEST_ASSERT_TRUE_MESSAGE(kv.m.count(e.first) == 1, e.first.c_str());
        TEST_ASSERT_EQUAL_MESSAGE(e.second.type, kv.m[e.first].type, e.first.c_str());
        TEST_ASSERT_EQUAL_STRING_MESSAGE(e.second.s.c_str(), kv.m[e.first].s.c_str(), e.first.c_str());
    }
    TEST_ASSERT_FALSE(kv.open);
}
void test_save_removes_the_schema_marker_first_and_writes_it_last() {
    FakeKv kv; writeLegacyFlash(kv);
    RegistryConfigStore st(kv);
    LampConfig c; st.load(c);
    kv.writeOrder.clear();
    st.save(c);
    TEST_ASSERT_EQUAL_STRING("ver", kv.writeOrder.back().c_str());
    for (size_t i = 0; i + 1 < kv.writeOrder.size(); i++) TEST_ASSERT_TRUE(kv.writeOrder[i] != "ver");
}
void test_a_power_cut_between_the_first_and_the_last_write_leaves_no_configuration() {
    FakeKv kv; writeLegacyFlash(kv);
    struct Cut : FakeKv {
        int budget = 5;
        size_t putString(const char* k, const std::string& v) override { if (budget-- <= 0) { m.erase("ver"); return 0; } return FakeKv::putString(k, v); }
    } cut;
    cut.m = kv.m;
    RegistryConfigStore st(cut);
    LampConfig c; TEST_ASSERT_TRUE(st.load(c));
    c.device_name = "changed";
    TEST_ASSERT_FALSE(st.save(c));
    LampConfig after;
    TEST_ASSERT_FALSE_MESSAGE(st.load(after), "'ver' is gone, so the half-written flash is not trusted");
}
void test_a_failed_write_is_reported_and_no_marker_is_left() {
    FakeKv kv; writeLegacyFlash(kv);
    RegistryConfigStore st(kv);
    LampConfig c; st.load(c);
    kv.failPuts = true;
    TEST_ASSERT_FALSE(st.save(c));
    TEST_ASSERT_FALSE(kv.isKey("ver"));
    TEST_ASSERT_FALSE(kv.open);
    kv.failPuts = false; kv.canOpen = false;
    TEST_ASSERT_FALSE(st.save(c));
    LampConfig d;
    TEST_ASSERT_FALSE(st.load(d));
}
void test_load_is_false_without_the_marker_or_with_another_schema_and_leaves_the_config_alone() {
    FakeKv kv; writeLegacyFlash(kv);
    RegistryConfigStore st(kv);
    kv.m.erase("ver");
    LampConfig c; c.device_name = "keep";
    TEST_ASSERT_FALSE(st.load(c));
    TEST_ASSERT_EQUAL_STRING("keep", c.device_name.c_str());
    kv.m["ver"] = {'C', "2"};
    TEST_ASSERT_FALSE(st.load(c));
    kv.m["ver"] = {'H', "1"};
    TEST_ASSERT_FALSE_MESSAGE(st.load(c), "the marker must be a u8");
    FakeKv empty;
    RegistryConfigStore se(empty);
    TEST_ASSERT_FALSE(se.load(c));
}
void test_keys_that_older_firmware_never_wrote_take_their_defaults() {
    FakeKv kv; writeLegacyFlash(kv);
    for (const char* k : {"oauto", "oint", "ochan", "bri", "mw"}) kv.m.erase(k);   // a unit flashed before 0.4.0 / before the product setting existed
    RegistryConfigStore st(kv);
    LampConfig c;
    TEST_ASSERT_TRUE(st.load(c));
    TEST_ASSERT_EQUAL_STRING("off", c.ota_auto.c_str());
    TEST_ASSERT_EQUAL(24, c.ota_interval_h);
    TEST_ASSERT_EQUAL_STRING("stable", c.ota_channel.c_str());
    TEST_ASSERT_EQUAL(50, c.brightness);
    TEST_ASSERT_EQUAL(10, c.max_watts);
}
void test_a_pre_0_3_1_unit_without_the_tls_key_gets_tls_only_on_port_8883() {
    FakeKv kv; writeLegacyFlash(kv);
    kv.m.erase("mtls");
    RegistryConfigStore st(kv);
    LampConfig c;
    kv.m["mp"] = {'H', "1883"};
    TEST_ASSERT_TRUE(st.load(c));
    TEST_ASSERT_FALSE_MESSAGE(c.mqtt_tls, "a plain-port unit stays plain: no silent switch to TLS");
    TEST_ASSERT_EQUAL(1883, c.mqtt_port);
    kv.m["mp"] = {'H', "8883"};
    LampConfig d; TEST_ASSERT_TRUE(st.load(d));
    TEST_ASSERT_TRUE(d.mqtt_tls);
    kv.m.erase("mp");
    LampConfig e; TEST_ASSERT_TRUE(st.load(e));
    TEST_ASSERT_EQUAL_MESSAGE(1883, e.mqtt_port, "the pre-0.3.1 default port when none was stored");
    TEST_ASSERT_FALSE(e.mqtt_tls);
    kv.m["mtls"] = {'B', "0"}; kv.m["mp"] = {'H', "8883"};
    LampConfig f; st.load(f);
    TEST_ASSERT_FALSE_MESSAGE(f.mqtt_tls, "a stored value always wins");
}
void test_the_enroll_code_marker_and_unknown_auth_values_load_like_before() {
    FakeKv kv; writeLegacyFlash(kv);
    RegistryConfigStore st(kv);
    kv.m["ga"] = {'C', "1"};
    LampConfig c; st.load(c);
    TEST_ASSERT_TRUE(c.gateway_auth == GatewayAuth::EnrollCode);
    kv.m["ga"] = {'C', "7"};
    LampConfig d; st.load(d);
    TEST_ASSERT_TRUE(d.gateway_auth == GatewayAuth::TunnelToken);
}
void test_save_then_load_round_trips_every_setting_including_the_product_ones() {
    FakeKv kv;
    RegistryConfigStore st(kv);
    LampConfig c;
    initCoreDefaults(c, "ab12", "12345678");
    c.wifi_ssid = "Net with spaces"; c.mqtt_enabled = true; c.mqtt_tls = false; c.mqtt_port = 1883; c.gateway_port = 8443;
    c.brightness = 99; c.max_watts = 60; c.ota_auto = "install"; c.ota_interval_h = 8760; c.gateway_auth = GatewayAuth::EnrollCode;
    TEST_ASSERT_TRUE(st.save(c));
    LampConfig d;
    TEST_ASSERT_TRUE(st.load(d));
    TEST_ASSERT_TRUE(c == d);
    TEST_ASSERT_EQUAL_STRING("C:1", kv.at("ver").c_str());
    TEST_ASSERT_EQUAL_STRING("H:99", kv.at("bri").c_str());
    TEST_ASSERT_EQUAL_STRING("I:60", kv.at("mw").c_str());
    TEST_ASSERT_EQUAL_STRING("B:0", kv.at("mtls").c_str());
    TEST_ASSERT_EQUAL_STRING("C:1", kv.at("ga").c_str());
}
void test_erase_clears_the_namespace() {
    FakeKv kv; writeLegacyFlash(kv);
    RegistryConfigStore st(kv);
    st.erase();
    TEST_ASSERT_TRUE(kv.m.empty());
    LampConfig c;
    TEST_ASSERT_FALSE(st.load(c));
}
void test_every_registered_setting_is_stored_under_its_declared_key() {
    FakeKv kv;
    RegistryConfigStore st(kv);
    LampConfig c; initCoreDefaults(c, "ab12", "12345678");
    st.save(c);
    for (const SettingDef& d : deviceRegistry().all()) TEST_ASSERT_TRUE_MESSAGE(kv.isKey(d.nvs_key), d.key);
    TEST_ASSERT_EQUAL((int)deviceRegistry().all().size() + 1, (int)kv.m.size());          // + "ver"
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_load_reads_a_configuration_written_by_the_shipped_firmware);
    RUN_TEST(test_save_writes_exactly_the_same_keys_with_the_same_storage_types);
    RUN_TEST(test_save_removes_the_schema_marker_first_and_writes_it_last);
    RUN_TEST(test_a_power_cut_between_the_first_and_the_last_write_leaves_no_configuration);
    RUN_TEST(test_a_failed_write_is_reported_and_no_marker_is_left);
    RUN_TEST(test_load_is_false_without_the_marker_or_with_another_schema_and_leaves_the_config_alone);
    RUN_TEST(test_keys_that_older_firmware_never_wrote_take_their_defaults);
    RUN_TEST(test_a_pre_0_3_1_unit_without_the_tls_key_gets_tls_only_on_port_8883);
    RUN_TEST(test_the_enroll_code_marker_and_unknown_auth_values_load_like_before);
    RUN_TEST(test_save_then_load_round_trips_every_setting_including_the_product_ones);
    RUN_TEST(test_erase_clears_the_namespace);
    RUN_TEST(test_every_registered_setting_is_stored_under_its_declared_key);
    return UNITY_END();
}
