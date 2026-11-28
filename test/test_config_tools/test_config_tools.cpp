// config_get / config_set (D25) with a FAKE product ("lamp"): a remote setting applied live (brightness), a remote setting that needs a reboot
// (color), a safety setting (max_watts) and a secret (api_key). Every refusal saves nothing and changes nothing; no reply ever carries a secret.
#include <unity.h>
#include <ArduinoJson.h>
#include <cstring>
#include <string>
#include <vector>
#include "edc/config_tools.h"
#include "edc/device_status.h"

struct LampConfig : CoreConfig {
    uint16_t brightness = 50;
    uint32_t max_watts = 10;
    std::string color = "warm";
    std::string api_key;
    std::unique_ptr<CoreConfig> clone() const override { return std::unique_ptr<CoreConfig>(new LampConfig(*this)); }
    void assignFrom(const CoreConfig& o) override { *this = static_cast<const LampConfig&>(o); }
    bool equals(const CoreConfig& o) const override {
        const LampConfig& l = static_cast<const LampConfig&>(o);
        return coreEquals(o) && brightness == l.brightness && max_watts == l.max_watts && color == l.color && api_key == l.api_key;
    }
};
static LampConfig& L(CoreConfig& c) { return static_cast<LampConfig&>(c); }
static const LampConfig& L(const CoreConfig& c) { return static_cast<const LampConfig&>(c); }

static void registerLamp() {
    SettingDef d;
    d.key = "brightness"; d.nvs_key = "bri"; d.type = SettingType::U16; d.def = "50"; d.max = 100; d.min = 1; d.hint = "a whole number 1..100";
    d.requires_reboot = false; d.remote_settable = true;
    d.get = [](const CoreConfig& c) { return std::to_string(L(c).brightness); };
    d.set = [](CoreConfig& c, const std::string& v) { L(c).brightness = (uint16_t)std::stoul(v); return true; };
    d.validate = [](const CoreConfig& c, std::vector<std::string>& e) { if (L(c).brightness == 13) e.push_back("brightness: unlucky"); };
    TEST_ASSERT_TRUE(deviceRegistry().add(d));
    d = SettingDef();
    d.key = "color"; d.nvs_key = "col"; d.type = SettingType::Str; d.def = "warm"; d.remote_settable = true;
    d.get = [](const CoreConfig& c) { return L(c).color; };
    d.set = [](CoreConfig& c, const std::string& v) { L(c).color = v; return true; };
    TEST_ASSERT_TRUE(deviceRegistry().add(d));
    d = SettingDef();
    d.key = "max_watts"; d.nvs_key = "mw"; d.type = SettingType::U32; d.def = "10"; d.max = 60; d.min = 1; d.hint = "watts 1..60"; d.safety = true;
    d.get = [](const CoreConfig& c) { return std::to_string(L(c).max_watts); };
    d.set = [](CoreConfig& c, const std::string& v) { L(c).max_watts = (uint32_t)std::stoul(v); return true; };
    TEST_ASSERT_TRUE(deviceRegistry().add(d));
    d = SettingDef();
    d.key = "api_key"; d.nvs_key = "ak"; d.type = SettingType::Str; d.def = ""; d.secret = true;
    d.get = [](const CoreConfig& c) { return L(c).api_key; };
    d.set = [](CoreConfig& c, const std::string& v) { L(c).api_key = v; return true; };
    TEST_ASSERT_TRUE(deviceRegistry().add(d));
}

static const char* const SECRETS[] = {"WIFIPASSWORD99", "mgt_TOKENTOKENTOKEN", "MQTTPASSWORD77", "OTAPASSWORD55", "APIKEYAPIKEY33", "73190284"};
static LampConfig running;
static MemConfigStoreT<LampConfig> store;
static McpServer* S;
static ConfigTools* T;
static const char* busyCode = "";
static std::vector<std::string> liveKeys, savedKeys;
static std::string savedHash;

static void seed(LampConfig& c) {
    c = LampConfig();
    initCoreDefaults(c, "e4f5", SECRETS[5]);
    c.wifi_ssid = "Home"; c.wifi_pass = SECRETS[0];
    c.gateway_host = "gw.example.com"; c.tunnel_token = SECRETS[1];
    c.mqtt_user = "lamp"; c.mqtt_pass = SECRETS[2]; c.ota_password = SECRETS[3]; c.api_key = SECRETS[4];
}

void setUp() {
    deviceRegistry().resetProduct();
    deviceRegistry().profile().slug = "lamp";
    registerLamp();
    seed(running);
    store = MemConfigStoreT<LampConfig>();
    store.data = running;
    store.present = true;
    busyCode = "";
    liveKeys.clear(); savedKeys.clear(); savedHash.clear();
    delete S; delete T;
    S = new McpServer();
    T = new ConfigTools(store, running);
    T->setDeviceId("a0:b1:c2:d3:e4:f5");
    ConfigToolsHooks h;
    h.busy = []() { return busyCode; };
    h.appliedLive = [](const std::vector<const SettingDef*>& k) { for (auto* d : k) liveKeys.push_back(d->key); };
    h.saved = [](const CoreConfig& saved, const std::vector<const SettingDef*>& k) {
        for (auto* d : k) savedKeys.push_back(d->key);
        savedHash = configHash(saved);
    };
    T->setHooks(h);
    TEST_ASSERT_TRUE(T->registerWith(*S));
}
void tearDown() { deviceRegistry().resetProduct(); }

struct Resp { int http = 0; std::string raw; JsonDocument doc; };
static std::vector<std::string> allReplies;
static void post(Resp& r, const std::string& body) {
    McpHttpResponse h = S->handlePost(body);
    r.http = h.status; r.raw = h.body;
    allReplies.push_back(h.body);
    if (!h.body.empty()) TEST_ASSERT_FALSE_MESSAGE(deserializeJson(r.doc, h.body), h.body.c_str());
}
static void rpc(Resp& r, const char* method, const std::string& params = "") {
    std::string b = std::string("{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"") + method + "\"";
    if (!params.empty()) b += ",\"params\":" + params;
    post(r, b + "}");
}
static void call(Resp& r, const char* tool, const std::string& args) { rpc(r, "tools/call", std::string("{\"name\":\"") + tool + "\",\"arguments\":" + args + "}"); }
static JsonObject result(Resp& r, bool isError) {
    TEST_ASSERT_EQUAL_MESSAGE(200, r.http, r.raw.c_str());
    TEST_ASSERT_TRUE_MESSAGE(r.doc["result"].is<JsonObject>(), r.raw.c_str());
    TEST_ASSERT_EQUAL_MESSAGE(isError, r.doc["result"]["isError"].as<bool>(), r.raw.c_str());
    // the text content is the same JSON as the structured one
    JsonDocument t;
    TEST_ASSERT_FALSE(deserializeJson(t, r.doc["result"]["content"][0]["text"].as<const char*>()));
    std::string a, b;
    serializeJson(t, a); serializeJson(r.doc["result"]["structuredContent"], b);
    TEST_ASSERT_EQUAL_STRING(b.c_str(), a.c_str());
    return r.doc["result"]["structuredContent"].as<JsonObject>();
}
static std::string hashNow() { return configHash(running); }
static std::string setArgs(const std::string& changes, const std::string& hash) {
    return "{\"changes\":" + changes + ",\"expect_config_hash\":\"" + hash + "\"}";
}
static JsonObject cfgSet(Resp& r, const std::string& changes, bool isError, const std::string& hash = "") {
    call(r, "config_set", setArgs(changes, hash.empty() ? hashNow() : hash));
    return result(r, isError);
}
static JsonObject cfgGet(Resp& r) { call(r, "config_get", "{}"); return result(r, false); }
static JsonObject settingOf(JsonObject g, const char* key) {
    for (JsonObject s : g["settings"].as<JsonArray>()) if (!strcmp(s["key"] | "", key)) return s;
    return JsonObject();
}

// ---------------------------------------------------------------- the tools
void test_both_tools_are_listed_with_their_annotations_and_schema() {
    Resp r; rpc(r, "tools/list");
    JsonArray t = r.doc["result"]["tools"];
    TEST_ASSERT_EQUAL(2, (int)t.size());
    TEST_ASSERT_EQUAL_STRING("config_get", t[0]["name"].as<const char*>());
    TEST_ASSERT_TRUE(t[0]["annotations"]["readOnlyHint"].as<bool>());
    TEST_ASSERT_FALSE(t[0]["annotations"]["openWorldHint"].as<bool>());
    TEST_ASSERT_EQUAL(0, (int)t[0]["inputSchema"]["properties"].size());
    TEST_ASSERT_EQUAL_STRING("config_set", t[1]["name"].as<const char*>());
    JsonObject a = t[1]["annotations"];
    TEST_ASSERT_FALSE(a["readOnlyHint"].as<bool>());
    TEST_ASSERT_TRUE(a["destructiveHint"].as<bool>());
    TEST_ASSERT_FALSE_MESSAGE(a["idempotentHint"].as<bool>(), "a repeated call is refused (config_changed)");
    TEST_ASSERT_FALSE(a["openWorldHint"].as<bool>());
    JsonObject sc = t[1]["inputSchema"];
    TEST_ASSERT_EQUAL_STRING("object", sc["properties"]["changes"]["type"].as<const char*>());
    TEST_ASSERT_FALSE(sc["properties"]["changes"]["additionalProperties"].isNull());
    TEST_ASSERT_EQUAL_STRING("string", sc["properties"]["expect_config_hash"]["type"].as<const char*>());
    TEST_ASSERT_EQUAL(64, sc["properties"]["expect_config_hash"]["maxLength"].as<int>());
    TEST_ASSERT_EQUAL(2, (int)sc["required"].size());
}
void test_registering_twice_fails() { TEST_ASSERT_FALSE(T->registerWith(*S)); }

// ---------------------------------------------------------------- config_get
void test_config_get_lists_every_setting_in_registry_order_with_its_declaration() {
    Resp r;
    JsonObject g = cfgGet(r);
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", g["device_id"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("lamp-e4f5", g["device_name"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("running", g["source"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING_MESSAGE(hashNow().c_str(), g["config_hash"].as<const char*>(), "the hash of the running config: the retained status's config_hash");
    TEST_ASSERT_EQUAL_STRING(hashNow().c_str(), g["saved_config_hash"].as<const char*>());
    TEST_ASSERT_FALSE(g["restart_pending"].as<bool>());
    JsonArray s = g["settings"];
    TEST_ASSERT_EQUAL((int)deviceRegistry().all().size(), (int)s.size());
    size_t i = 0;
    for (const SettingDef& d : deviceRegistry().all()) {
        JsonObject o = s[i++];
        TEST_ASSERT_EQUAL_STRING(d.key, o["key"].as<const char*>());
        TEST_ASSERT_EQUAL_MESSAGE(ConfigRegistry::remoteAllowed(d), o["remote_settable"].as<bool>(), d.key);
        TEST_ASSERT_EQUAL_MESSAGE(d.secret, o["secret"].as<bool>(), d.key);
        TEST_ASSERT_EQUAL_MESSAGE(d.safety, o["safety"].as<bool>(), d.key);
        TEST_ASSERT_EQUAL_MESSAGE(d.requires_reboot, o["requires_reboot"].as<bool>(), d.key);
        TEST_ASSERT_FALSE_MESSAGE(o["pending"].is<JsonVariant>(), d.key);
    }
    JsonObject port = settingOf(g, "mqtt_port");
    TEST_ASSERT_EQUAL_STRING("u16", port["type"].as<const char*>());
    TEST_ASSERT_EQUAL(8883, port["value"].as<int>());
    TEST_ASSERT_EQUAL(1, port["min"].as<int>());
    TEST_ASSERT_EQUAL(65535, port["max"].as<int>());
    TEST_ASSERT_EQUAL_STRING("a number 1..65535", port["hint"].as<const char*>());
    JsonObject en = settingOf(g, "mqtt_enabled");
    TEST_ASSERT_EQUAL_STRING("bool", en["type"].as<const char*>());
    TEST_ASSERT_TRUE(en["value"].is<bool>());
    TEST_ASSERT_FALSE(en["min"].is<JsonVariant>());
    JsonObject ch = settingOf(g, "ota_channel");
    TEST_ASSERT_EQUAL_STRING("string", ch["type"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("stable", ch["value"].as<const char*>());
    TEST_ASSERT_EQUAL(2, (int)ch["choices"].size());
    TEST_ASSERT_EQUAL_STRING("beta", ch["choices"][1].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("lamp", settingOf(g, "mqtt_user")["value"].as<const char*>());
    TEST_ASSERT_EQUAL(50, settingOf(g, "brightness")["value"].as<int>());
    TEST_ASSERT_TRUE(settingOf(g, "max_watts")["safety"].as<bool>());
    TEST_ASSERT_FALSE(settingOf(g, "gateway_host")["remote_settable"].as<bool>());
}
void test_config_get_shows_a_secret_only_as_set_or_unset() {
    running.mqtt_pass = "";
    Resp r;
    JsonObject g = cfgGet(r);
    TEST_ASSERT_EQUAL_STRING("set", settingOf(g, "wifi_pass")["value"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("set", settingOf(g, "api_key")["value"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("unset", settingOf(g, "mqtt_pass")["value"].as<const char*>());
    for (const char* s : SECRETS) TEST_ASSERT_TRUE_MESSAGE(r.raw.find(s) == std::string::npos, s);
}
void test_config_get_reports_a_saved_change_that_waits_for_a_restart() {
    store.data.mqtt_host = "broker.example.com";
    store.data.api_key = "ANOTHERSECRET11";
    Resp r;
    JsonObject g = cfgGet(r);
    TEST_ASSERT_TRUE(g["restart_pending"].as<bool>());
    TEST_ASSERT_EQUAL_STRING(hashNow().c_str(), g["config_hash"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING(configHash(store.data).c_str(), g["saved_config_hash"].as<const char*>());
    JsonObject h = settingOf(g, "mqtt_host");
    TEST_ASSERT_EQUAL_STRING("", h["value"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("broker.example.com", h["pending"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("set", settingOf(g, "api_key")["pending"].as<const char*>(), "a changed secret: masked");
    TEST_ASSERT_TRUE(r.raw.find("ANOTHERSECRET11") == std::string::npos);
}
void test_config_get_without_a_saved_config_says_so() {
    store.present = false;
    Resp r;
    JsonObject g = cfgGet(r);
    TEST_ASSERT_TRUE(g["saved_config_hash"].isNull());
    TEST_ASSERT_FALSE(g["restart_pending"].as<bool>());
}
void test_config_get_escapes_and_bounds_a_string_value() {
    running.color = "say \"hi\" \\ " + std::string(400, 'c');
    Resp r;
    JsonObject g = cfgGet(r);
    JsonObject c = settingOf(g, "color");
    const std::string v = c["value"].as<const char*>();
    TEST_ASSERT_EQUAL(CONFIG_GET_VALUE_MAX, v.size());
    TEST_ASSERT_EQUAL(0, (int)v.find("say \"hi\" \\ c"));
    TEST_ASSERT_TRUE(c["truncated"].as<bool>());
    TEST_ASSERT_FALSE(settingOf(g, "mqtt_user")["truncated"].is<JsonVariant>());
}

// ---------------------------------------------------------------- config_set: refusals save nothing and change nothing
struct Snapshot { LampConfig run, saved; int saves; };
static Snapshot snap() { return {running, store.data, store.saves}; }
static void unchanged(const Snapshot& s, const char* what) {
    TEST_ASSERT_TRUE_MESSAGE(running == s.run, what);
    TEST_ASSERT_TRUE_MESSAGE(store.data == s.saved, what);
    TEST_ASSERT_EQUAL_MESSAGE(s.saves, store.saves, what);
    TEST_ASSERT_TRUE_MESSAGE(liveKeys.empty() && savedKeys.empty(), what);
}
static void refused(const std::string& changes, const char* code, const char* errKey, const std::string& hash = "") {
    const Snapshot s = snap();
    Resp r;
    JsonObject o = cfgSet(r, changes, true, hash);
    TEST_ASSERT_FALSE_MESSAGE(o["ok"].as<bool>(), changes.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE(code, o["code"] | "", r.raw.c_str());
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", o["device_id"].as<const char*>());
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)o["restart_required"].size(), r.raw.c_str());
    if (errKey) TEST_ASSERT_TRUE_MESSAGE(o["errors"][errKey].is<const char*>(), r.raw.c_str());
    unchanged(s, changes.c_str());
}
void test_a_secret_a_safety_an_unknown_or_a_local_only_setting_is_refused() {
    refused("{\"api_key\":\"x\"}", "invalid", "api_key");
    refused("{\"wifi_pass\":\"hunter2hunter2\"}", "invalid", "wifi_pass");
    refused("{\"tunnel_token\":\"mgt_abcdefgh\"}", "invalid", "tunnel_token");
    refused("{\"max_watts\":20}", "invalid", "max_watts");
    refused("{\"nope\":1}", "invalid", "nope");
    for (const char* k : {"gateway_host", "gateway_port", "gateway_auth", "mqtt_tls", "device_name", "mqtt_prefix", "setup_pin", "wifi_ssid",
                          "mqtt_user", "mqtt_pass", "ota_password"}) {
        const std::string ch = std::string("{\"") + k + "\":\"1\"}";
        refused(ch, "invalid", k);
    }
}
void test_ota_channel_dev_is_refused_remotely_even_on_a_bench_build() {
    deviceRegistry().profile().allow_dev_channel = true;
    refused("{\"ota_channel\":\"dev\"}", "invalid", "ota_channel");
}
void test_an_invalid_value_is_refused() {
    refused("{\"mqtt_port\":0}", "invalid", "mqtt_port");
    refused("{\"mqtt_port\":70000}", "invalid", "mqtt_port");
    refused("{\"mqtt_port\":-1}", "invalid", "mqtt_port");
    refused("{\"brightness\":13}", "invalid", "brightness");           // the product's validator
    refused("{\"brightness\":\"bright\"}", "invalid", "brightness");
    refused("{\"ota_auto\":\"sometimes\"}", "invalid", "ota_auto");
    refused("{\"ota_interval_h\":0}", "invalid", "ota_interval_h");
    refused("{\"mqtt_enabled\":\"maybe\"}", "invalid", "mqtt_enabled");
    refused("{\"mqtt_host\":\"bad host!\"}", "invalid", "mqtt_host");
    refused("{\"brightness\":1.5}", "invalid", "brightness");
    refused("{\"brightness\":null}", "invalid", "brightness");
}
void test_the_whole_config_is_validated_before_anything_is_saved() {
    refused("{\"mqtt_enabled\":true}", "invalid", "mqtt_host");         // MQTT on needs a broker
}
void test_one_bad_key_refuses_the_whole_request() {
    refused("{\"brightness\":80,\"mqtt_port\":1883,\"api_key\":\"x\"}", "invalid", "api_key");
}
void test_a_stale_hash_is_refused_as_config_changed() {
    const std::string stale(64, 'a');
    refused("{\"brightness\":80}", "config_changed", nullptr, stale);
    // the saved config moved on (e.g. the console saved): the hash the caller read is stale
    store.data.mqtt_port = 1884;
    refused("{\"brightness\":80}", "config_changed", nullptr, hashNow());
}
void test_a_malformed_request_is_refused_as_bad_request() {
    refused("{\"brightness\":80}", "bad_request", nullptr, std::string(63, 'a'));
    refused("{\"brightness\":80}", "bad_request", nullptr, std::string(64, 'G'));
    refused("{}", "bad_request", nullptr);
    std::string many = "{";
    for (size_t i = 0; i <= CONFIG_SET_MAX_CHANGES; i++) many += (i ? ",\"k" : "\"k") + std::to_string(i) + "\":1";
    refused(many + "}", "bad_request", nullptr);
    refused("{\"" + std::string(CONFIG_KEY_MAX + 1, 'k') + "\":1}", "bad_request", nullptr);
    const Snapshot s = snap();
    Resp r; call(r, "config_set", "{\"changes\":{\"brightness\":80}}");
    TEST_ASSERT_EQUAL_MESSAGE(-32602, r.doc["error"]["code"].as<int>(), "expect_config_hash is required");
    unchanged(s, "missing hash");
}
void test_busy_while_an_ota_update_runs() {
    busyCode = "ota_in_progress";
    refused("{\"brightness\":80}", "busy", nullptr);
    Resp r; call(r, "config_get", "{}");
    result(r, false);                                                     // reading is always fine
}
void test_a_store_that_cannot_be_read_or_written_saves_nothing() {
    store.failSave = true;
    refused("{\"brightness\":80}", "store_failed", nullptr);
    store.failSave = false;
    store.present = false;
    refused("{\"brightness\":80}", "store_failed", nullptr);
}

// ---------------------------------------------------------------- config_set: success
void test_a_change_is_saved_in_one_write_and_returns_the_new_hash() {
    const std::string before = hashNow();
    Resp r;
    JsonObject o = cfgSet(r, "{\"mqtt_host\":\"Broker.Example.com\",\"mqtt_enabled\":true,\"mqtt_port\":1883,\"color\":\"cold\"}", false);
    TEST_ASSERT_TRUE(o["ok"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("saved", o["code"].as<const char*>());
    TEST_ASSERT_EQUAL(0, (int)o["errors"].size());
    TEST_ASSERT_EQUAL(1, store.saves);
    TEST_ASSERT_TRUE(store.data.mqtt_enabled);
    TEST_ASSERT_EQUAL_STRING("broker.example.com", store.data.mqtt_host.c_str());   // normalised like the console does
    TEST_ASSERT_EQUAL(1883, store.data.mqtt_port);
    TEST_ASSERT_EQUAL_STRING("cold", store.data.color.c_str());
    TEST_ASSERT_EQUAL_STRING_MESSAGE(SECRETS[2], store.data.mqtt_pass.c_str(), "secrets kept as they were");
    TEST_ASSERT_EQUAL_STRING(configHash(store.data).c_str(), o["config_hash"].as<const char*>());
    TEST_ASSERT_NOT_EQUAL(0, strcmp(before.c_str(), o["config_hash"].as<const char*>()));
    // nothing here applies live: the running config is unchanged, every key waits for a restart (registry order)
    TEST_ASSERT_EQUAL_STRING(before.c_str(), hashNow().c_str());
    TEST_ASSERT_EQUAL_STRING(before.c_str(), o["running_config_hash"].as<const char*>());
    JsonArray rr = o["restart_required"];
    TEST_ASSERT_EQUAL(4, (int)rr.size());
    TEST_ASSERT_EQUAL_STRING("mqtt_enabled", rr[0].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("mqtt_host", rr[1].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("mqtt_port", rr[2].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("color", rr[3].as<const char*>());
    TEST_ASSERT_EQUAL(0, (int)o["applied"].size());
    TEST_ASSERT_TRUE(o["rebooting"].is<bool>() && !o["rebooting"].as<bool>());
    TEST_ASSERT_EQUAL(4, (int)savedKeys.size());
    TEST_ASSERT_EQUAL_STRING(o["config_hash"].as<const char*>(), savedHash.c_str());
    TEST_ASSERT_TRUE(liveKeys.empty());
    // the next config_get shows the pending change, and the returned hash is the base for the next config_set
    Resp g; JsonObject gg = cfgGet(g);
    TEST_ASSERT_TRUE(gg["restart_pending"].as<bool>());
    TEST_ASSERT_EQUAL_STRING(o["config_hash"].as<const char*>(), gg["saved_config_hash"].as<const char*>());
    Resp again;
    JsonObject a = cfgSet(again, "{\"mqtt_port\":8883}", false, o["config_hash"].as<std::string>());
    TEST_ASSERT_EQUAL_STRING("saved", a["code"].as<const char*>());
    TEST_ASSERT_EQUAL(2, store.saves);
}
void test_settings_that_need_no_reboot_are_applied_to_the_running_config() {
    Resp r;
    JsonObject o = cfgSet(r, "{\"ota_auto\":\"check\",\"ota_interval_h\":6,\"brightness\":80,\"ota_channel\":\"beta\"}", false);
    TEST_ASSERT_EQUAL_STRING("saved", o["code"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("check", running.ota_auto.c_str());
    TEST_ASSERT_EQUAL(6, running.ota_interval_h);
    TEST_ASSERT_EQUAL(80, running.brightness);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("stable", running.ota_channel.c_str(), "the channel needs a restart");
    JsonArray ap = o["applied"];
    TEST_ASSERT_EQUAL(3, (int)ap.size());
    TEST_ASSERT_EQUAL_STRING("brightness", ap[0].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("ota_auto", ap[1].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("ota_interval_h", ap[2].as<const char*>());
    TEST_ASSERT_EQUAL(1, (int)o["restart_required"].size());
    TEST_ASSERT_EQUAL_STRING("ota_channel", o["restart_required"][0].as<const char*>());
    TEST_ASSERT_TRUE((liveKeys == std::vector<std::string>{"brightness", "ota_auto", "ota_interval_h"}));
    TEST_ASSERT_EQUAL_STRING(hashNow().c_str(), o["running_config_hash"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("beta", store.data.ota_channel.c_str());
}
void test_only_live_settings_changed_means_nothing_is_pending() {
    Resp r;
    JsonObject o = cfgSet(r, "{\"ota_auto\":\"install\"}", false);
    TEST_ASSERT_EQUAL(0, (int)o["restart_required"].size());
    TEST_ASSERT_EQUAL_STRING(o["config_hash"].as<const char*>(), o["running_config_hash"].as<const char*>());
    Resp g;
    TEST_ASSERT_FALSE(cfgGet(g)["restart_pending"].as<bool>());
}
void test_values_may_be_strings_whole_numbers_or_booleans() {
    Resp a; cfgSet(a, "{\"mqtt_host\":\"b.example.com\",\"mqtt_enabled\":\"on\",\"mqtt_port\":\"1883\"}", false);
    TEST_ASSERT_TRUE(store.data.mqtt_enabled);
    TEST_ASSERT_EQUAL(1883, store.data.mqtt_port);
    Resp b; cfgSet(b, "{\"mqtt_enabled\":false,\"brightness\":7}", false, configHash(store.data));
    TEST_ASSERT_FALSE(store.data.mqtt_enabled);
    TEST_ASSERT_EQUAL(7, store.data.brightness);
}
void test_setting_the_current_values_saves_nothing() {
    Resp r;
    JsonObject o = cfgSet(r, "{\"brightness\":50,\"ota_channel\":\"stable\"}", false);
    TEST_ASSERT_TRUE(o["ok"].as<bool>());
    TEST_ASSERT_EQUAL_STRING("unchanged", o["code"].as<const char*>());
    TEST_ASSERT_EQUAL(0, store.saves);
    TEST_ASSERT_EQUAL_STRING(hashNow().c_str(), o["config_hash"].as<const char*>());
}
void test_a_stored_dev_channel_on_a_production_build_does_not_block_other_changes() {
    store.data.ota_channel = "dev";                                     // a bench build saved it; this build falls back to stable (D17)
    Resp g; JsonObject gg = cfgGet(g);
    const std::string base = gg["saved_config_hash"].as<std::string>();
    Resp r;
    JsonObject o = cfgSet(r, "{\"brightness\":60}", false, base);
    TEST_ASSERT_EQUAL_STRING_MESSAGE("saved", o["code"].as<const char*>(), r.raw.c_str());
    TEST_ASSERT_EQUAL_STRING("stable", store.data.ota_channel.c_str());
}
void test_no_reply_ever_contains_a_secret() {
    allReplies.clear();
    Resp a; cfgGet(a);
    Resp b; cfgSet(b, "{\"api_key\":\"NEWSECRETVALUE1\"}", true);
    Resp c; cfgSet(c, "{\"wifi_pass\":\"NEWSECRETVALUE2\"}", true);
    Resp d; cfgSet(d, "{\"brightness\":90}", false);
    Resp e; cfgSet(e, "{\"mqtt_pass\":\"NEWSECRETVALUE3\",\"brightness\":91}", true, configHash(store.data));
    Resp f; cfgSet(f, "{\"brightness\":92}", true, std::string(64, 'b'));
    for (const std::string& rep : allReplies) {
        for (const char* s : SECRETS) TEST_ASSERT_TRUE_MESSAGE(rep.find(s) == std::string::npos, s);
        for (const char* s : {"NEWSECRETVALUE1", "NEWSECRETVALUE2", "NEWSECRETVALUE3"}) TEST_ASSERT_TRUE_MESSAGE(rep.find(s) == std::string::npos, s);
    }
}
void test_an_error_never_echoes_the_value() {
    Resp r;
    JsonObject o = cfgSet(r, "{\"mqtt_host\":\"VALUE-THAT-IS-BAD!\"}", true);
    TEST_ASSERT_TRUE(o["errors"]["mqtt_host"].is<const char*>());
    TEST_ASSERT_TRUE(r.raw.find("VALUE-THAT-IS-BAD") == std::string::npos);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_both_tools_are_listed_with_their_annotations_and_schema);
    RUN_TEST(test_registering_twice_fails);
    RUN_TEST(test_config_get_lists_every_setting_in_registry_order_with_its_declaration);
    RUN_TEST(test_config_get_shows_a_secret_only_as_set_or_unset);
    RUN_TEST(test_config_get_reports_a_saved_change_that_waits_for_a_restart);
    RUN_TEST(test_config_get_without_a_saved_config_says_so);
    RUN_TEST(test_config_get_escapes_and_bounds_a_string_value);
    RUN_TEST(test_a_secret_a_safety_an_unknown_or_a_local_only_setting_is_refused);
    RUN_TEST(test_ota_channel_dev_is_refused_remotely_even_on_a_bench_build);
    RUN_TEST(test_an_invalid_value_is_refused);
    RUN_TEST(test_the_whole_config_is_validated_before_anything_is_saved);
    RUN_TEST(test_one_bad_key_refuses_the_whole_request);
    RUN_TEST(test_a_stale_hash_is_refused_as_config_changed);
    RUN_TEST(test_a_malformed_request_is_refused_as_bad_request);
    RUN_TEST(test_busy_while_an_ota_update_runs);
    RUN_TEST(test_a_store_that_cannot_be_read_or_written_saves_nothing);
    RUN_TEST(test_a_change_is_saved_in_one_write_and_returns_the_new_hash);
    RUN_TEST(test_settings_that_need_no_reboot_are_applied_to_the_running_config);
    RUN_TEST(test_only_live_settings_changed_means_nothing_is_pending);
    RUN_TEST(test_values_may_be_strings_whole_numbers_or_booleans);
    RUN_TEST(test_setting_the_current_values_saves_nothing);
    RUN_TEST(test_a_stored_dev_channel_on_a_production_build_does_not_block_other_changes);
    RUN_TEST(test_no_reply_ever_contains_a_secret);
    RUN_TEST(test_an_error_never_echoes_the_value);
    return UNITY_END();
}
