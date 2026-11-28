#include "edc/config_registry.h"
#include <cctype>
#include <cstdlib>
#include <cstring>

namespace {

std::string lowerStr(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
std::string u(unsigned long v) { return std::to_string(v); }
bool toU32(const std::string& t, uint32_t& out) {
    if (t.empty() || t.size() > 10) return false;
    uint64_t v = 0;
    for (char c : t) { if (c < '0' || c > '9') return false; v = v * 10 + (uint64_t)(c - '0'); }
    if (v > 0xFFFFFFFFull) return false;
    out = (uint32_t)v;
    return true;
}

// ---- core field access, canonical text ----
// statements: they assign BOTH accessors of the local `d`
#define STR_FIELD(F) d.get = [](const CoreConfig& c) { return c.F; }; d.set = [](CoreConfig& c, const std::string& v) { c.F = v; return true; }; \
    d.ref = [](const CoreConfig& c) { return &c.F; }
#define BOOL_FIELD(F) d.get = [](const CoreConfig& c) { return std::string(c.F ? "1" : "0"); }; d.set = [](CoreConfig& c, const std::string& v) { c.F = v == "1"; return true; }
#define NUM_FIELD(F, T) d.get = [](const CoreConfig& c) { return u(c.F); }; d.set = [](CoreConfig& c, const std::string& v) { c.F = (T)strtoul(v.c_str(), nullptr, 10); return true; }

SettingDef core(const char* key, const char* nvs, SettingType t, const char* def) {
    SettingDef d;
    d.key = key; d.nvs_key = nvs; d.type = t; d.def = def; d.core = true;
    return d;
}

std::vector<SettingDef> coreDefs() {
    std::vector<SettingDef> v;
    SettingDef d;
    d = core("device_name", "dn", SettingType::Str, ""); STR_FIELD(device_name); v.push_back(d);
    d = core("wifi_ssid", "ssid", SettingType::Str, ""); STR_FIELD(wifi_ssid); v.push_back(d);
    d = core("wifi_pass", "wpass", SettingType::Str, ""); d.secret = true; STR_FIELD(wifi_pass); v.push_back(d);
    d = core("gateway_host", "gh", SettingType::Str, ""); STR_FIELD(gateway_host); v.push_back(d);
    d = core("gateway_port", "gp", SettingType::U16, "443"); d.min = 1; d.max = 65535; d.hint = "a number 1..65535"; NUM_FIELD(gateway_port, uint16_t); v.push_back(d);
    d = core("gateway_auth", "ga", SettingType::U8, "0"); d.max = 1; d.show = [](const CoreConfig& c) { return std::string(c.gateway_auth == GatewayAuth::TunnelToken ? "token" : "enroll-code (not implemented)"); };
    d.json = [](const CoreConfig& c, JsonObject o) { o["gateway_auth"] = c.gateway_auth == GatewayAuth::TunnelToken ? "token" : "enroll-code"; };
    d.get = [](const CoreConfig& c) { return u((unsigned)c.gateway_auth); };
    d.set = [](CoreConfig& c, const std::string& s) { c.gateway_auth = s == "1" ? GatewayAuth::EnrollCode : GatewayAuth::TunnelToken; return true; };
    v.push_back(d);
    d = core("tunnel_token", "tok", SettingType::Str, ""); d.secret = true; STR_FIELD(tunnel_token); v.push_back(d);
    // D25: remote_settable only for what the owner approved: MQTT on/off, broker and port (never TLS, user, password, prefix) and the OTA schedule
    d = core("mqtt_enabled", "me", SettingType::Bool, "0"); d.hint = "on/off"; d.remote_settable = true; BOOL_FIELD(mqtt_enabled); v.push_back(d);
    d = core("mqtt_host", "mh", SettingType::Str, ""); d.hint = "a host name or dotted IPv4 address"; d.remote_settable = true; STR_FIELD(mqtt_host); v.push_back(d);
    d = core("mqtt_port", "mp", SettingType::U16, "8883"); d.min = 1; d.max = 65535; d.hint = "a number 1..65535"; d.remote_settable = true;
    NUM_FIELD(mqtt_port, uint16_t); v.push_back(d);
    d = core("mqtt_tls", "mtls", SettingType::Bool, "1"); d.hint = "on/off";
    d.show = [](const CoreConfig& c) { return std::string(c.mqtt_tls ? "yes (TLS, server certificate and host name verified)"
                                                                   : "NO - PLAIN TCP, unencrypted: credentials and data travel in clear text"); };
    BOOL_FIELD(mqtt_tls); v.push_back(d);
    d = core("mqtt_user", "mu", SettingType::Str, ""); STR_FIELD(mqtt_user); v.push_back(d);
    d = core("mqtt_pass", "mpass", SettingType::Str, ""); d.secret = true; STR_FIELD(mqtt_pass); v.push_back(d);
    d = core("mqtt_prefix", "mpre", SettingType::Str, "");
    d.show = [](const CoreConfig& c) { return cleanText(effectiveMqttPrefix(c)) + (c.mqtt_prefix.empty() ? " (default)" : ""); };
    d.json = [](const CoreConfig& c, JsonObject o) { o["mqtt_prefix"] = cleanText(effectiveMqttPrefix(c)); };
    STR_FIELD(mqtt_prefix); v.push_back(d);
    d = core("ota_password", "ota", SettingType::Str, ""); d.secret = true; STR_FIELD(ota_password); v.push_back(d);
    d = core("ota_auto", "oauto", SettingType::Str, OTA_DEFAULT_AUTO); d.tail = true; d.hint = "off, check or install";
    d.remote_settable = true; d.remote_choices = "off|check|install"; d.requires_reboot = false;   // applied at once (OtaService::setAuto)
    d.show = [](const CoreConfig& c) { return cleanText(c.ota_auto) + (c.ota_auto == "off" ? " (no automatic update checks)" : ""); };
    STR_FIELD(ota_auto); v.push_back(d);
    d = core("ota_interval_h", "oint", SettingType::U32, "24"); d.tail = true; d.min = 1; d.max = OTA_INTERVAL_H_MAX; d.hint = "hours 1..8760";
    d.remote_settable = true; d.requires_reboot = false; NUM_FIELD(ota_interval_h, uint32_t); v.push_back(d);
    // remotely never `dev`, whatever the build allows on its console (D17, D25)
    d = core("ota_channel", "ochan", SettingType::Str, OTA_DEFAULT_CHANNEL); d.tail = true; d.hint = "stable or beta";
    d.remote_settable = true; d.remote_choices = "stable|beta"; STR_FIELD(ota_channel); v.push_back(d);
    d = core("setup_pin", "pin", SettingType::Str, ""); d.tail = true; d.secret = true; d.console_settable = false; STR_FIELD(setup_pin); v.push_back(d);
    return v;
}

bool choiceListHas(const char* list, const std::string& v) {     // "a|b|c" contains v exactly
    const char* p = list;
    while (*p) {
        const char* e = strchr(p, '|');
        const size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == v.size() && !strncmp(p, v.data(), n)) return true;
        if (!e) break;
        p = e + 1;
    }
    return false;
}

bool validKey(const char* k) {
    if (!k || !*k) return false;
    for (const char* p = k; *p; p++) if (!((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '_')) return false;
    return true;
}

} // namespace

ConfigRegistry::ConfigRegistry() { defs_ = coreDefs(); }

void ConfigRegistry::rebuildOrder() {
    std::vector<SettingDef> head, prod, tail;
    for (SettingDef& d : defs_) (d.core ? (d.tail ? tail : head) : prod).push_back(d);
    defs_.clear();
    defs_.insert(defs_.end(), head.begin(), head.end());
    defs_.insert(defs_.end(), prod.begin(), prod.end());
    defs_.insert(defs_.end(), tail.begin(), tail.end());
}

void ConfigRegistry::resetProduct() {
    std::vector<SettingDef> keep;
    for (const SettingDef& d : defs_) if (d.core) keep.push_back(d);
    defs_ = keep;
    profile_ = ProductProfile();
}

const SettingDef* ConfigRegistry::find(const std::string& key) const {
    for (const SettingDef& d : defs_) if (key == d.key) return &d;
    return nullptr;
}
bool ConfigRegistry::isSecret(const std::string& key) const { const SettingDef* d = find(key); return d && d->secret; }
bool ConfigRegistry::isRemoteSettable(const std::string& key) const { const SettingDef* d = find(key); return d && remoteAllowed(*d); }

bool ConfigRegistry::parse(const SettingDef& d, const std::string& text, std::string& canonical) const {
    switch (d.type) {
        case SettingType::Str: canonical = text; return true;
        case SettingType::Bool: {
            const std::string l = lowerStr(text);
            if (l == "on" || l == "yes" || l == "true" || l == "1") { canonical = "1"; return true; }
            if (l == "off" || l == "no" || l == "false" || l == "0") { canonical = "0"; return true; }
            return false;
        }
        default: {
            uint32_t n = 0;
            const uint32_t cap = d.type == SettingType::U8 ? 255u : d.type == SettingType::U16 ? 65535u : 0xFFFFFFFFu;
            if (!toU32(text, n) || n > cap || n > d.max || n < d.min) return false;
            canonical = std::to_string(n);
            return true;
        }
    }
}

bool ConfigRegistry::add(const SettingDef& d, std::string* why) {
    auto no = [&](const std::string& m) { if (why) *why = m; return false; };
    if (!validKey(d.key)) return no("key must be 1+ chars of a-z, 0-9, '_'");
    if (find(d.key)) return no(std::string("key '") + d.key + "' is already registered");
    if (!d.nvs_key || !*d.nvs_key || strlen(d.nvs_key) > 15) return no("nvs_key must be 1..15 characters");
    if (!strcmp(d.nvs_key, "ver")) return no("nvs_key 'ver' is reserved for the schema marker");
    for (const SettingDef& e : defs_) if (!strcmp(e.nvs_key, d.nvs_key)) return no(std::string("nvs_key '") + d.nvs_key + "' is already used by '" + e.key + "'");
    if (!d.get || !d.set) return no("get and set are required");
    if (d.remote_settable && d.secret) return no("a secret setting can never be remote_settable");
    if (d.remote_settable && d.safety) return no("a safety-relevant setting can never be remote_settable");
    if (d.type != SettingType::Str && d.type != SettingType::Bool && d.max < d.min) return no("max is below min");
    std::string canon;
    if (!parse(d, d.def, canon)) return no("the default does not parse for the type / range");
    defs_.push_back(d);
    defs_.back().core = false;
    defs_.back().tail = false;
    rebuildOrder();
    return true;
}

bool ConfigRegistry::applyRemote(CoreConfig& c, const std::string& key, const std::string& value, std::string& err) const {
    const SettingDef* d = find(key);
    if (!d) { err = "unknown setting"; return false; }
    if (!remoteAllowed(*d)) { err = "this setting is not remotely changeable"; return false; }
    std::string canon;
    if (!parse(*d, value, canon)) { err = std::string(d->key) + " must be " + (*d->hint ? d->hint : "a valid value"); return false; }
    if (d->remote_choices && *d->remote_choices && !choiceListHas(d->remote_choices, canon)) {
        err = std::string(d->key) + " must be one of " + d->remote_choices + " (remotely)";
        return false;
    }
    std::unique_ptr<CoreConfig> copy = c.clone();
    if (!d->set(*copy, canon)) { err = std::string(d->key) + " was rejected"; return false; }
    std::vector<std::string> errs = validate(*copy);
    const std::string prefix = std::string(d->key) + ":";
    for (const std::string& e : errs)
        if (e.compare(0, prefix.size(), prefix) == 0) { err = e; return false; }
    c.assignFrom(*copy);
    err.clear();
    return true;
}

ConfigRegistry& deviceRegistry() {
    static ConfigRegistry r;
    return r;
}
