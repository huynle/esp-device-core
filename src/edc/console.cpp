#include "edc/console.h"
#include <ArduinoJson.h>
#include "edc/device_status.h"
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <memory>

LineBuffer::Result LineBuffer::feed(char c) {
    if (done_) { line_.clear(); overflow_ = false; done_ = false; }
    if (c == '\r') return Result::None;
    if (c == '\n') {
        done_ = true;
        return overflow_ ? Result::Overflow : Result::Line;
    }
    if (c == '\b' || c == 0x7F) {
        if (!overflow_ && !line_.empty()) line_.pop_back();
        return Result::None;
    }
    const bool prov = line_.compare(0, 9, "provision") == 0;
    if (line_.size() >= (prov ? CONSOLE_MAX_PROVISION_LINE : CONSOLE_MAX_LINE)) { overflow_ = true; return Result::None; }
    line_.push_back(c);
    return Result::None;
}

namespace {

bool isSecretKey(const std::string& k) { return deviceRegistry().isSecret(k); }
std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

// Whitespace separated; "double quotes" group (with \" and \\ escapes). false = unterminated quote.
bool tokenize(const std::string& line, std::vector<std::string>& out) {
    out.clear();
    size_t i = 0, n = line.size();
    while (i < n) {
        while (i < n && isspace((unsigned char)line[i])) i++;
        if (i >= n) break;
        std::string tok;
        if (line[i] == '"') {
            i++;
            bool closed = false;
            while (i < n) {
                char c = line[i++];
                if (c == '\\' && i < n && (line[i] == '"' || line[i] == '\\')) { tok.push_back(line[i++]); continue; }
                if (c == '"') { closed = true; break; }
                tok.push_back(c);
            }
            if (!closed) return false;
        } else {
            while (i < n && !isspace((unsigned char)line[i])) tok.push_back(line[i++]);
        }
        out.push_back(tok);
    }
    return true;
}

bool parseU32(const std::string& s, uint32_t maxV, uint32_t& out) {
    if (s.empty() || s.size() > 10) return false;
    uint64_t v = 0;
    for (char c : s) { if (c < '0' || c > '9') return false; v = v * 10 + (uint64_t)(c - '0'); }
    if (v > maxV) return false;
    out = (uint32_t)v;
    return true;
}
bool parseBool(const std::string& s, bool& out) {
    std::string l = lower(s);
    if (l == "on" || l == "yes" || l == "true" || l == "1") { out = true; return true; }
    if (l == "off" || l == "no" || l == "false" || l == "0") { out = false; return true; }
    return false;
}
std::string quoteIfNeeded(const std::string& t) {
    bool need = t.empty();
    for (char c : t) if (isspace((unsigned char)c) || c == '"') need = true;
    if (!need) return t;
    std::string o = "\"";
    for (char c : t) { if (c == '"' || c == '\\') o.push_back('\\'); o.push_back(c); }
    return o + "\"";
}

std::string helpText() {
    const ConfigRegistry& reg = deviceRegistry();
    std::string h =
        "commands:\n"
        "  help                              this text\n"
        "  status                            runtime status\n"
        "  show                              configuration (secrets masked)\n"
        "  set <key> <value>                 change one field (keys: see below)\n"
        "  save                              validate and store the configuration\n"
        "  wifi <ssid> [pass]                WiFi network (quote names with spaces)\n"
        "  gateway <host> [port]             mcp-gateway host (default port 443)\n"
        "  token <mgt_...>                   tunnel bearer token\n"
        "  mqtt <host> [port] [user] [pass]  enable MQTT telemetry\n"
        "  mqtt off                          disable MQTT\n"
        "  name <device_name>                a-z 0-9 '-', 1..32\n"
        "  provision {json}                  one-shot setup from a flash page: every field at once, saved all or nothing; JSON reply\n";
    for (const ConsoleCommandDef& c : reg.profile().commands) h += c.help;
    h +=
        "  ota status                        signed OTA state (version, slot, last result, available update)\n"
        "  ota check [force]                 fetch + verify the release manifest (installs nothing); force also names a version that failed here before\n"
        "  ota update <version> [force]      install exactly the version 'ota check' found (" + reg.profile().ota_update_note + ");\n"
        "                                    force retries a version that previously failed its self-test or rolled back on this device\n"
        "  identify [seconds]                blink the LED to find this board (1..60 s, default 10)\n"
        "  pin                               print the setup PIN (console only)\n"
        "  portal                            open the setup WiFi AP for 600 s\n"
        "  reboot                            restart (unsaved changes are lost)\n"
        "  factory-reset                     erase everything; needs: factory-reset CONFIRM <device_name>\n"
        "keys for 'set': device_name wifi_ssid wifi_pass gateway_host gateway_port gateway_auth tunnel_token\n"
        "  mqtt_enabled mqtt_host mqtt_port mqtt_tls mqtt_user mqtt_pass mqtt_prefix ota_password\n"
        "  (mqtt_tls on|off: TLS with certificate + host name check; the default port 8883 means on. mqtt_prefix: topic prefix, empty = " + reg.profile().slug + "/<device_name>)\n";
    std::string prod = "  ";
    for (const SettingDef& d : reg.all()) if (!d.core) prod += std::string(d.key) + " ";
    if (prod.size() > 2) h += prod + "ota_auto ota_interval_h ota_channel\n";
    else h += "  ota_auto ota_interval_h ota_channel\n";
    h +=
        "  (ota_auto off|check|install: automatic update checks, OFF by default; check only records that an update exists. ota_interval_h 1..8760. ota_channel " + std::string(otaChannelChoices(reg.profile().allow_dev_channel)) + ")\n"
        "Changes are kept in RAM until 'save'; 'reboot' applies them.";
    return h;
}

// `set <key> <value>` and `provision`: the mutation for one setting, parsed like the console always did. "" = ok (m set), else the
// "error: ..." text (it never contains the value).
std::string makeSetter(const SettingDef& def, const std::string& key, const std::string& v, std::function<void(CoreConfig&)>& m) {
    uint32_t n = 0;
    bool b = false;
    if (key == "device_name") m = [=](CoreConfig& c) { c.device_name = v; };
    else if (key == "wifi_ssid") m = [=](CoreConfig& c) { c.wifi_ssid = v; };
    else if (key == "wifi_pass") m = [=](CoreConfig& c) { c.wifi_pass = v; };
    else if (key == "gateway_host") m = [=](CoreConfig& c) { c.gateway_host = v; };
    else if (key == "gateway_port") {
        if (!parseU32(v, 65535, n)) return "error: gateway_port must be a number 1..65535";
        m = [=](CoreConfig& c) { c.gateway_port = (uint16_t)n; };
    } else if (key == "gateway_auth") {
        if (lower(v) != "token") return "error: gateway_auth: only 'token' is supported (enroll-code is not implemented yet)";
        m = [](CoreConfig& c) { c.gateway_auth = GatewayAuth::TunnelToken; };
    } else if (key == "tunnel_token") m = [=](CoreConfig& c) { c.tunnel_token = v; };
    else if (key == "mqtt_enabled") {
        if (!parseBool(v, b)) return "error: mqtt_enabled must be on/off";
        m = [=](CoreConfig& c) { c.mqtt_enabled = b; };
    } else if (key == "mqtt_host") m = [=](CoreConfig& c) { c.mqtt_host = v; };
    else if (key == "mqtt_port") {
        if (!parseU32(v, 65535, n)) return "error: mqtt_port must be a number 1..65535";
        m = [=](CoreConfig& c) { c.mqtt_port = (uint16_t)n; };
    } else if (key == "mqtt_tls") {
        if (!parseBool(v, b)) return "error: mqtt_tls must be on/off";
        m = [=](CoreConfig& c) { c.mqtt_tls = b; };
    } else if (key == "mqtt_user") m = [=](CoreConfig& c) { c.mqtt_user = v; };
    else if (key == "mqtt_pass") m = [=](CoreConfig& c) { c.mqtt_pass = v; };
    else if (key == "mqtt_prefix") m = [=](CoreConfig& c) { c.mqtt_prefix = v; };
    else if (key == "ota_password") m = [=](CoreConfig& c) { c.ota_password = v; };
    else if (key == "ota_auto") {
        OtaAutoMode am;
        if (!parseOtaAuto(lower(v).c_str(), am)) return "error: ota_auto must be off|check|install";
        const std::string w = otaAutoName(am);
        m = [=](CoreConfig& c) { c.ota_auto = w; };
    } else if (key == "ota_interval_h") {
        if (!parseU32(v, OTA_INTERVAL_H_MAX, n) || !otaIntervalHoursValid(n)) return "error: ota_interval_h must be a whole number of hours, 1.." + std::to_string(OTA_INTERVAL_H_MAX);
        m = [=](CoreConfig& c) { c.ota_interval_h = n; };
    } else if (key == "ota_channel") {
        const std::string w = lower(v);
        const bool allowDev = deviceRegistry().profile().allow_dev_channel;
        if (w == "dev" && !allowDev) return "error: ota_channel dev is not available in this build (production firmware); use stable|beta";
        if (!otaChannelValid(w.c_str(), allowDev)) return std::string("error: ota_channel must be ") + otaChannelChoices(allowDev);
        m = [=](CoreConfig& c) { c.ota_channel = w; };
    } else {   // a product setting, parsed by its declared type and range
        std::string canon;
        if (!deviceRegistry().parse(def, v, canon)) return "error: " + key + " must be " + (*def.hint ? def.hint : "a valid value");
        const SettingDef* dp = &def;
        m = [=](CoreConfig& c) { dp->set(c, canon); };
    }
    return "";
}

} // namespace

Console::Console(CoreConfig& w, IConfigStore& s, IConsoleHost& h) : working_(w), saved_(w.clone()), store_(s), host_(h) {}

bool Console::dirty() const { return working_ != *saved_; }

void Console::adoptSaved(const CoreConfig& saved, const std::vector<const SettingDef*>& changed) {
    for (const SettingDef* d : changed) {
        if (!d) continue;
        const std::string v = d->get(saved);
        d->set(working_, v);
        d->set(*saved_, v);
    }
}

std::string Console::redactForLog(const std::string& line) {
    size_t p = line.find_first_not_of(" \t");
    if (p != std::string::npos && lower(line.substr(p, 9)) == "provision" && (line.size() == p + 9 || isspace((unsigned char)line[p + 9])))
        return line.size() == p + 9 ? "provision" : "provision ***";   // the whole payload: it carries the secrets
    std::vector<std::string> t;
    if (!tokenize(line, t)) return "<unparseable>";
    if (t.empty()) return "";
    std::string cmd = lower(t[0]);
    size_t secretAt = (size_t)-1;
    if (cmd == "wifi") secretAt = 2;
    else if (cmd == "token") secretAt = 1;
    else if (cmd == "mqtt") secretAt = 4;
    else if (cmd == "set" && t.size() >= 3 && isSecretKey(lower(t[1]))) secretAt = 2;
    std::string out;
    for (size_t i = 0; i < t.size(); i++) {
        if (i) out += ' ';
        out += (i == secretAt) ? std::string("***") : quoteIfNeeded(t[i]);
    }
    return out;
}

std::string Console::handle(const std::string& line) {
    {
        const size_t p = line.find_first_not_of(" \t");
        if (p != std::string::npos && lower(line.substr(p, 9)) == "provision" && (line.size() == p + 9 || isspace((unsigned char)line[p + 9]))) {
            if (line.size() > CONSOLE_MAX_PROVISION_LINE) return "error: line too long (max 1024 characters for provision); ignored";
            return provision(line.size() > p + 9 ? line.substr(p + 10) : std::string());
        }
    }
    if (line.size() > CONSOLE_MAX_LINE) return "error: line too long (max 256 characters); ignored";
    std::vector<std::string> t;
    if (!tokenize(line, t)) return "error: unterminated quote";
    if (t.empty()) return "";
    const std::string cmd = lower(t[0]);
    const size_t argc = t.size() - 1;

    // Applies a mutation to a copy, validates, and rejects (leaving working_ untouched) if any touched field is bad.
    auto change = [&](const std::function<void(CoreConfig&)>& mutate, std::initializer_list<const char*> touched,
                      const std::string& okMsg) -> std::string {
        std::unique_ptr<CoreConfig> norm = working_.clone();
        mutate(*norm);
        std::vector<std::string> errs = validate(*norm);
        std::string bad;
        for (auto& e : errs)
            for (const char* k : touched)
                if (e.compare(0, std::string(k).size() + 1, std::string(k) + ":") == 0) bad += "\n  - " + e;
        if (!bad.empty()) return "error: rejected, nothing changed:" + bad;
        working_.assignFrom(*norm);
        return okMsg;
    };
    auto usage = [](const char* u) { return std::string("error: usage: ") + u; };

    if (cmd == "help" || cmd == "?") return helpText();
    if (cmd == "status") return host_.statusText();
    if (cmd == "show") {
        std::string s = renderShow(working_);
        if (dirty()) s += "(unsaved changes - run 'save')\n";
        while (!s.empty() && s.back() == '\n') s.pop_back();
        return s;
    }
    if (cmd == "ota") {
        const char* const kUsage = "ota status|check [force]|update <version> [force]   (update needs the exact version from 'ota check')";
        if (argc < 1) return usage(kUsage);
        const std::string sc = lower(t[1]);
        const bool force = argc >= 2 && lower(t.back()) == "force";
        if (sc == "status" && argc == 1) return host_.otaCommand(sc, "", false);
        if (sc == "check" && (argc == 1 || (argc == 2 && force))) return host_.otaCommand(sc, "", force);
        if (sc == "update" && (argc == 2 || (argc == 3 && force)) && !t[2].empty() && lower(t[2]) != "force") return host_.otaCommand(sc, t[2], force);
        return usage(kUsage);
    }
    if (cmd == "identify") {   // the range (1..60) is the identify service's: one rule for the console and the MCP tool
        uint32_t n = 0;
        if (argc == 0) return host_.identifyCommand(false, 0);
        if (argc == 1 && parseU32(t[1], 0xFFFFFFFFu, n)) return host_.identifyCommand(true, (int64_t)n);
        return usage("identify [seconds]   (1..60, default 10)");
    }
    if (cmd == "pin") return "setup pin: " + working_.setup_pin;   // console only: no network path reaches this
    if (cmd == "portal") { host_.requestPortal(); return "ok: setup WiFi AP requested (open for 600 s)"; }
    if (cmd == "reboot") {
        std::string pre = dirty() ? "warning: unsaved changes will be lost.\n" : "";
        host_.requestReboot();
        return pre + "rebooting...";
    }
    if (cmd == "factory-reset") {
        std::string want = "factory-reset CONFIRM " + saved_->device_name;
        if (argc == 2 && t[1] == "CONFIRM" && t[2] == saved_->device_name) {
            host_.requestFactoryReset();
            return "factory reset: output OFF, erasing configuration, rebooting...";
        }
        return "error: this erases ALL settings including the setup PIN. To confirm type exactly: " + want;
    }
    if (cmd == "save") {
        std::unique_ptr<CoreConfig> norm = working_.clone();
        std::vector<std::string> errs = validate(*norm);
        if (!errs.empty()) {
            std::string o = "error: not saved:";
            for (auto& e : errs) o += "\n  - " + e;
            return o;
        }
        working_.assignFrom(*norm);
        if (!store_.save(working_)) return "error: could not write to flash; nothing saved";
        saved_ = working_.clone();
        std::vector<std::string> miss = missingRequired(working_);
        if (!miss.empty()) {
            std::string o = "saved. NOTE: setup is incomplete (missing:";
            for (auto& m : miss) o += " " + m;
            return o + "); the unit stays in setup mode until these are set.";
        }
        return "saved. Run 'reboot' to apply.";
    }
    if (cmd == "set") {
        if (argc != 2) return usage("set <key> <value>   (keys: 'help')");
        const std::string key = lower(t[1]);
        const std::string& v = t[2];
        if (key == "setup_pin") return "error: setup_pin cannot be changed (a factory reset generates a new one)";
        const SettingDef* def = deviceRegistry().find(key);
        if (!def || !def->console_settable) {
            std::string o = "error: unknown key; valid keys:";
            for (const SettingDef& d : deviceRegistry().all()) if (d.console_settable) o += std::string(" ") + d.key;
            return o;
        }
        std::function<void(CoreConfig&)> m;
        const std::string e = makeSetter(*def, key, v, m);
        if (!e.empty()) return e;
        std::string okMsg = isSecretKey(key) ? "ok: " + key + " updated (value not shown)" : "ok: " + key + " updated";
        std::string r = change(m, {key.c_str()}, okMsg);
        if (r.compare(0, 3, "ok:") == 0 && !isSecretKey(key)) r += "; unsaved - run 'save'";
        else if (r.compare(0, 3, "ok:") == 0) r += "; unsaved - run 'save'";
        return r;
    }
    if (cmd == "wifi") {
        if (argc < 1 || argc > 2 || t[1].empty()) return usage("wifi <ssid> [password]   (quote names with spaces)");
        std::string ssid = t[1], pass = argc == 2 ? t[2] : "";
        std::string r = change([&](CoreConfig& c) { c.wifi_ssid = ssid; c.wifi_pass = pass; }, {"wifi_ssid", "wifi_pass"},
                               argc == 2 ? "ok: wifi network and password updated (password not shown); unsaved - run 'save'"
                                         : "ok: wifi network updated (open network, no password); unsaved - run 'save'");
        return r;
    }
    if (cmd == "gateway") {
        if (argc < 1 || argc > 2) return usage("gateway <host> [port]");
        uint32_t port = 443;
        if (argc == 2 && !parseU32(t[2], 65535, port)) return "error: port must be a number 1..65535";
        std::string host = t[1];
        return change([&](CoreConfig& c) { c.gateway_host = host; c.gateway_port = (uint16_t)port; }, {"gateway_host", "gateway_port"},
                      "ok: gateway updated; unsaved - run 'save'");
    }
    if (cmd == "token") {
        if (argc != 1) return usage("token <mgt_...>");
        std::string tok = t[1];
        return change([&](CoreConfig& c) { c.tunnel_token = tok; c.gateway_auth = GatewayAuth::TunnelToken; }, {"tunnel_token"},
                      "ok: tunnel token updated (value not shown); unsaved - run 'save'");
    }
    if (cmd == "mqtt") {
        if (argc == 1 && lower(t[1]) == "off")
            return change([](CoreConfig& c) { c.mqtt_enabled = false; }, {"mqtt_enabled"}, "ok: mqtt disabled; unsaved - run 'save'");
        if (argc < 1 || argc > 4) return usage("mqtt <host> [port] [user] [pass]   |   mqtt off");
        uint32_t port = MQTT_TLS_PORT;
        if (argc >= 2 && !parseU32(t[2], 65535, port)) return "error: port must be a number 1..65535";
        std::string host = t[1], user = argc >= 3 ? t[3] : "", pass = argc >= 4 ? t[4] : "";
        return change([&](CoreConfig& c) {
                          c.mqtt_enabled = true; c.mqtt_host = host; c.mqtt_port = (uint16_t)port;
                          c.mqtt_tls = mqttDefaultTls((uint16_t)port);
                          if (argc >= 3) c.mqtt_user = user;
                          if (argc >= 4) c.mqtt_pass = pass;
                      },
                      {"mqtt_enabled", "mqtt_host", "mqtt_port", "mqtt_user", "mqtt_pass"},
                      mqttDefaultTls((uint16_t)port)
                          ? "ok: mqtt enabled via TLS (server certificate and host name verified; password not shown); unsaved - run 'save'"
                          : "ok: mqtt enabled via PLAIN TCP - unencrypted, credentials and data travel in clear text (use port 8883 / 'set mqtt_tls on' for TLS); password not shown; unsaved - run 'save'");
    }
    if (cmd == "name") {
        if (argc != 1) return usage("name <device_name>");
        std::string n = t[1];
        return change([&](CoreConfig& c) { c.device_name = n; }, {"device_name"}, "ok: name updated; unsaved - run 'save'");
    }
    for (const ConsoleCommandDef& pc : deviceRegistry().profile().commands) {
        if (cmd != pc.name) continue;
        std::vector<std::string> words = t;
        words[0] = cmd;
        ConsoleCommandCtx ctx{words, nullptr, nullptr};
        ctx.change = [&](const std::function<void(CoreConfig&)>& mutate, const std::vector<const char*>& touched, const std::string& okMsg) {
            std::unique_ptr<CoreConfig> norm = working_.clone();
            mutate(*norm);
            std::vector<std::string> errs = validate(*norm);
            std::string bad;
            for (auto& e : errs)
                for (const char* k : touched)
                    if (e.compare(0, std::string(k).size() + 1, std::string(k) + ":") == 0) bad += "\n  - " + e;
            if (!bad.empty()) return "error: rejected, nothing changed:" + bad;
            working_.assignFrom(*norm);
            return okMsg;
        };
        ctx.usage = [&](const char* u) { return std::string("error: usage: ") + u; };
        return pc.run(ctx);
    }
    return "error: unknown command. Type 'help'.";
}

// ---------------------------------------------------------------- provision
// One line in, one JSON line out (docs/integration.md "Provisioning over USB"). All or nothing: every key is parsed like `set`, the
// result is validated as a whole and saved in one write, or nothing changes. It starts from the SAVED configuration (unsaved console
// edits are dropped and reported). The reply never contains a setting's value: only key names, codes, the config hash and the identity.
std::string Console::provision(const std::string& payload) {
    JsonDocument out;
    out["provision_v"] = PROVISION_VERSION;
    out["ok"] = false;
    out["saved"] = false;
    JsonObject errors = out["errors"].to<JsonObject>();
    JsonArray missing = out["missing"].to<JsonArray>();
    out["device_id"] = host_.deviceId();
    out["device_name"] = saved_->device_name;
    auto finish = [&](const char* code, const std::string& detail) {
        out["code"] = code;
        if (!detail.empty()) out["detail"] = detail;
        std::string s;
        serializeJson(out, s);
        return s;
    };

    JsonDocument in;
    if (payload.empty()) return finish("bad_request", "usage: provision {\"provision_v\":1, \"<key>\": <value>, ...}");
    if (deserializeJson(in, payload) != DeserializationError::Ok) return finish("bad_request", "not valid JSON");
    if (!in.is<JsonObjectConst>()) return finish("bad_request", "the payload must be a JSON object");
    JsonObjectConst req = in.as<JsonObjectConst>();
    if (!req["provision_v"].is<int>()) return finish("bad_request", "provision_v missing (this firmware speaks provision_v 1)");
    if (req["provision_v"].as<int>() != PROVISION_VERSION) return finish("bad_request", "unsupported provision_v (this firmware speaks 1)");
    bool reboot = false;
    if (!req["reboot"].isNull()) {
        if (!req["reboot"].is<bool>()) return finish("bad_request", "reboot must be true or false");
        reboot = req["reboot"].as<bool>();
    }
    const std::string refusal = host_.provisionRefusal();
    if (!refusal.empty()) return finish("device_refused", refusal);

    std::unique_ptr<CoreConfig> norm = saved_->clone();
    for (JsonPairConst kv : req) {
        const std::string key = kv.key().c_str();
        if (key == "provision_v" || key == "reboot") continue;
        if (key == "setup_pin") { errors[key] = "cannot be set (a factory reset generates a new one)"; continue; }
        const SettingDef* def = deviceRegistry().find(key);
        if (!def || !def->console_settable) { errors[key] = "unknown key"; continue; }
        JsonVariantConst v = kv.value();
        std::string text;
        if (v.is<const char*>()) text = v.as<const char*>();
        else if (v.is<bool>()) text = v.as<bool>() ? "on" : "off";
        else if (v.is<int64_t>()) text = std::to_string(v.as<int64_t>());
        else { errors[key] = "must be a string, a whole number or true/false"; continue; }
        std::function<void(CoreConfig&)> m;
        std::string e = makeSetter(*def, key, text, m);
        if (!e.empty()) {
            if (e.compare(0, 7, "error: ") == 0) e.erase(0, 7);
            errors[key] = e;
            continue;
        }
        m(*norm);
    }
    if (errors.size() == 0) {
        for (const std::string& e : validate(*norm)) {
            const size_t c = e.find(':');
            if (c == std::string::npos) { errors["config"] = e; continue; }
            std::string msg = e.substr(c + 1);
            while (!msg.empty() && msg[0] == ' ') msg.erase(0, 1);
            errors[e.substr(0, c)] = msg;
        }
    }
    if (errors.size() != 0) return finish("invalid", "nothing was saved");
    if (!store_.save(*norm)) return finish("store_failed", "could not write to flash; nothing was saved");

    const bool discarded = dirty();
    working_.assignFrom(*norm);
    saved_ = working_.clone();
    out["ok"] = true;
    out["saved"] = true;
    out["device_name"] = working_.device_name;
    out["config_hash"] = configHash(working_);
    for (const std::string& k : missingRequired(working_)) missing.add(k);
    out["discarded_unsaved"] = discarded;
    out["rebooting"] = reboot;
    std::string reply = finish("saved", "");
    if (reboot) host_.requestReboot();
    return reply;
}
