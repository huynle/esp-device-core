#include "edc/device_config.h"
#include <ArduinoJson.h>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include "edc/config_registry.h"

bool CoreConfig::coreEquals(const CoreConfig& o) const {
    return device_name == o.device_name && wifi_ssid == o.wifi_ssid && wifi_pass == o.wifi_pass &&
           gateway_host == o.gateway_host && gateway_port == o.gateway_port && gateway_auth == o.gateway_auth &&
           tunnel_token == o.tunnel_token && mqtt_enabled == o.mqtt_enabled && mqtt_host == o.mqtt_host &&
           mqtt_port == o.mqtt_port && mqtt_tls == o.mqtt_tls && mqtt_user == o.mqtt_user && mqtt_pass == o.mqtt_pass &&
           mqtt_prefix == o.mqtt_prefix && ota_password == o.ota_password &&
           ota_auto == o.ota_auto && ota_interval_h == o.ota_interval_h && ota_channel == o.ota_channel && setup_pin == o.setup_pin;
}

bool mqttDefaultTls(uint16_t port) { return port == MQTT_TLS_PORT; }

bool mqttTlsFromStored(bool hasKey, bool stored, uint16_t port) { return hasKey ? stored : mqttDefaultTls(port); }

std::string setupPinFromRandom(uint32_t r) {
    char buf[16];
    snprintf(buf, sizeof buf, "%08u", (unsigned)(r % 100000000u));
    return buf;
}

void initCoreDefaults(CoreConfig& c, const std::string& mac4, const std::string& setupPin) {
    c.device_name = deviceRegistry().profile().slug + "-" + mac4;
    c.setup_pin = setupPin;
}

std::string effectiveMqttPrefix(const CoreConfig& c) {
    return c.mqtt_prefix.empty() ? deviceRegistry().profile().slug + "/" + c.device_name : c.mqtt_prefix;
}

namespace {

std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}
std::string lower(std::string s) {
    for (auto& ch : s) ch = (char)tolower((unsigned char)ch);
    return s;
}
bool printable(const std::string& s, bool allowSpace) {
    for (unsigned char ch : s)
        if (ch < (allowSpace ? 0x20 : 0x21) || ch > 0x7E) return false;
    return true;
}
bool allHex(const std::string& s) {
    for (unsigned char ch : s) if (!isxdigit(ch)) return false;
    return true;
}
bool isIpv4(const std::string& h) {
    int parts = 0;
    size_t i = 0;
    while (i <= h.size()) {
        size_t j = h.find('.', i);
        if (j == std::string::npos) j = h.size();
        std::string p = h.substr(i, j - i);
        if (p.empty() || p.size() > 3) return false;
        int v = 0;
        for (char ch : p) { if (ch < '0' || ch > '9') return false; v = v * 10 + (ch - '0'); }
        if (v > 255) return false;
        parts++;
        i = j + 1;
        if (j == h.size()) break;
    }
    return parts == 4;
}
void add(std::vector<std::string>& e, const char* field, const std::string& msg) {
    e.push_back(std::string(field) + ": " + msg);       // never includes the offending value
}
std::string num(unsigned v) { return std::to_string(v); }

} // namespace

bool parseHundredths(const std::string& s, uint32_t& out) {
    if (s.empty() || s.size() > 12) return false;
    int dots = 0;
    for (char c : s) { if (c == '.') dots++; else if (c < '0' || c > '9') return false; }
    if (dots > 1 || s == ".") return false;
    double v = atof(s.c_str());
    if (v > 1000000) return false;
    out = (uint32_t)llround(v * 100.0);
    return true;
}

bool isValidDeviceName(const std::string& n) {
    if (n.empty() || n.size() > 32) return false;
    for (unsigned char ch : n)
        if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-')) return false;
    return true;
}

bool isValidHost(const std::string& h) {
    if (h.empty() || h.size() > 253) return false;
    bool digitsDots = true;
    for (char ch : h) if (!((ch >= '0' && ch <= '9') || ch == '.')) digitsDots = false;
    if (digitsDots) return isIpv4(h);
    size_t i = 0;
    while (i <= h.size()) {
        size_t j = h.find('.', i);
        if (j == std::string::npos) j = h.size();
        std::string label = h.substr(i, j - i);
        if (label.empty() || label.size() > 63 || label.front() == '-' || label.back() == '-') return false;
        for (unsigned char ch : label)
            if (!((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-')) return false;
        i = j + 1;
        if (j == h.size()) break;
    }
    return true;
}

static bool validPrefix(const std::string& p) {
    if (p.empty() || p.size() > 64 || p.front() == '/' || p.back() == '/') return false;
    char prev = 0;
    for (unsigned char ch : p) {
        bool ok = isalnum(ch) || ch == '/' || ch == '_' || ch == '-';
        if (!ok || (ch == '/' && prev == '/')) return false;
        prev = (char)ch;
    }
    return true;
}


std::vector<std::string> validate(CoreConfig& c) {
    c.device_name = lower(trim(c.device_name));
    c.gateway_host = lower(trim(c.gateway_host));
    c.mqtt_host = lower(trim(c.mqtt_host));
    c.tunnel_token = trim(c.tunnel_token);
    c.mqtt_prefix = trim(c.mqtt_prefix);

    std::vector<std::string> e;
    if (!isValidDeviceName(c.device_name)) add(e, "device_name", "must be 1..32 chars of a-z, 0-9, '-'");

    if (!c.wifi_ssid.empty()) {
        if (c.wifi_ssid.size() > 32) add(e, "wifi_ssid", "must be at most 32 bytes");
        for (unsigned char ch : c.wifi_ssid) if (ch < 0x20 || ch == 0x7F) { add(e, "wifi_ssid", "contains control characters"); break; }
    }
    if (!c.wifi_pass.empty()) {
        bool ok = printable(c.wifi_pass, true) && ((c.wifi_pass.size() >= 8 && c.wifi_pass.size() <= 63) ||
                                                   (c.wifi_pass.size() == 64 && allHex(c.wifi_pass)));
        if (!ok) add(e, "wifi_pass", "must be empty (open network), 8..63 printable chars, or 64 hex digits");
    }

    if (!c.gateway_host.empty() && !isValidHost(c.gateway_host)) add(e, "gateway_host", "must be a host name or dotted IPv4 address (no scheme, port or path)");
    if (c.gateway_port == 0) add(e, "gateway_port", "must be 1..65535");
    if (c.gateway_auth != GatewayAuth::TunnelToken) add(e, "gateway_auth", "enroll-code authentication is not implemented yet; use a tunnel token");
    if (!c.tunnel_token.empty()) {
        bool ok = c.tunnel_token.compare(0, 4, "mgt_") == 0 && c.tunnel_token.size() >= 8 && c.tunnel_token.size() <= 128 &&
                  printable(c.tunnel_token, false);
        if (!ok) add(e, "tunnel_token", "must start with 'mgt_' and be 8..128 printable characters without spaces");
    }

    if (c.mqtt_enabled && c.mqtt_host.empty()) add(e, "mqtt_host", "required when MQTT is enabled");
    if (!c.mqtt_host.empty() && !isValidHost(c.mqtt_host)) add(e, "mqtt_host", "must be a host name or dotted IPv4 address");
    if (c.mqtt_port == 0) add(e, "mqtt_port", "must be 1..65535");
    if (c.mqtt_user.size() > 64 || !printable(c.mqtt_user, true)) add(e, "mqtt_user", "must be at most 64 printable characters");
    if (c.mqtt_pass.size() > 64 || !printable(c.mqtt_pass, true)) add(e, "mqtt_pass", "must be at most 64 printable characters");
    if (!c.mqtt_prefix.empty() && !validPrefix(c.mqtt_prefix)) add(e, "mqtt_prefix", "must be 1..64 chars of letters, digits, '_', '-' and single '/' separators (no wildcards)");

    if (!c.ota_password.empty() && (c.ota_password.size() < 8 || c.ota_password.size() > 64 || !printable(c.ota_password, true)))
        add(e, "ota_password", "must be empty (OTA disabled) or 8..64 printable characters");

    // product settings: each registered validator, in registration order
    for (const SettingDef& d : deviceRegistry().all())
        if (!d.core && d.validate) d.validate(c, e);

    OtaAutoMode am;
    if (!parseOtaAuto(c.ota_auto.c_str(), am)) add(e, "ota_auto", "must be off, check or install");
    if (!otaIntervalHoursValid(c.ota_interval_h)) add(e, "ota_interval_h", "must be 1.." + num(OTA_INTERVAL_H_MAX) + " hours");
    const bool allowDev = deviceRegistry().profile().allow_dev_channel;
    if (!otaChannelValid(c.ota_channel.c_str(), allowDev)) add(e, "ota_channel", allowDev ? "must be stable, beta or dev" : "must be stable or beta");

    bool pinOk = c.setup_pin.size() == 8;
    for (unsigned char ch : c.setup_pin) if (ch < '0' || ch > '9') pinOk = false;
    if (!pinOk) add(e, "setup_pin", "must be exactly 8 digits");
    return e;
}

std::string otaChannelBootFallback(CoreConfig& c) {
    if (otaChannelValid(c.ota_channel.c_str(), deviceRegistry().profile().allow_dev_channel)) return "";
    std::string shown = cleanText(c.ota_channel.substr(0, 16));
    c.ota_channel = OTA_DEFAULT_CHANNEL;
    return "warning: stored ota_channel '" + shown + "' is not available in this build; using " OTA_DEFAULT_CHANNEL;
}

std::vector<std::string> missingRequired(const CoreConfig& c) {
    std::vector<std::string> m;
    if (c.wifi_ssid.empty()) m.push_back("wifi_ssid");
    if (c.gateway_host.empty()) m.push_back("gateway_host");
    if (c.tunnel_token.empty()) m.push_back("tunnel_token");
    return m;
}

bool isComplete(const CoreConfig& c) {
    std::unique_ptr<CoreConfig> copy = c.clone();
    return validate(*copy).empty() && missingRequired(*copy).empty();
}

const char* maskSecret(const std::string& s) { return s.empty() ? "unset" : "set"; }

std::string cleanText(const std::string& s) {
    std::string o = s;
    for (auto& ch : o) if ((unsigned char)ch < 0x20 || ch == 0x7F) ch = '?';
    return o;
}

std::string renderShow(const CoreConfig& c) {
    std::string o;
    for (const SettingDef& d : deviceRegistry().all()) {
        std::string v;
        if (d.show) v = d.show(c);
        else if (d.secret) v = maskSecret(d.get(c));
        else if (d.type == SettingType::Bool) v = d.get(c) == "1" ? "yes" : "no";
        else v = cleanText(d.get(c));
        o += std::string(d.key) + " = " + v + "\n";
    }
    return o;
}

std::string configStatusJson(const CoreConfig& c, const char* fwVersion) {
    JsonDocument d;
    JsonObject o = d.to<JsonObject>();
    bool first = true;
    for (const SettingDef& s : deviceRegistry().all()) {
        if (s.json) s.json(c, o);
        else if (s.secret) o[s.key] = maskSecret(s.get(c));
        else if (s.type == SettingType::Str) o[s.key] = cleanText(s.get(c));
        else if (s.type == SettingType::Bool) o[s.key] = s.get(c) == "1";
        else o[s.key] = (uint32_t)strtoul(s.get(c).c_str(), nullptr, 10);
        if (first) {                         // keep the document order: device_name, fw_version, configured, ...
            o["fw_version"] = fwVersion;
            o["configured"] = isComplete(c);
            first = false;
        }
    }
    std::string out;
    serializeJson(d, out);
    return out;
}
