#include "edc/config_tools.h"
#include <cstdio>
#include <cstring>
#include "edc/device_config.h"
#include "edc/device_status.h"

namespace {

const char* const kGetDesc =
    "Read every setting of this device: key, type, current value, hint, min/max, choices and whether a remote caller may change it "
    "(remote_settable), whether it is safety-relevant or secret, and whether a change needs a restart. Values are those of the RUNNING "
    "configuration; config_hash is its hash (the same as the retained MQTT status's config_hash). saved_config_hash is the configuration the "
    "next boot uses; restart_pending says it differs, and `pending` on a setting shows its saved value. A secret is only ever shown as set or "
    "unset. Pass saved_config_hash as expect_config_hash to config_set. Read-only.";
const char* const kSetDesc =
    "Change remote_settable settings, all or nothing. `changes` maps keys to values (a string, a whole number or true/false); "
    "`expect_config_hash` must be the saved_config_hash from config_get (equal to config_hash unless a change waits for a restart): when the "
    "saved configuration changed since, nothing is changed (code config_changed: read it again). Secrets, safety settings, the gateway, "
    "TLS, the device name, the MQTT prefix and the setup PIN are never remotely changeable; ota_channel takes only stable or beta. The whole "
    "configuration is validated and saved in one write. Settings that need no restart apply at once (`applied`); the others take effect "
    "after the next restart (`restart_required`); the device does not restart by itself. Refused while a firmware update runs (code busy). "
    "Codes: saved, unchanged, invalid (see errors{key: reason}), config_changed, busy, bad_request, store_failed. Values are never echoed.";

const char* typeName(SettingType t) {
    switch (t) {
        case SettingType::Bool: return "bool";
        case SettingType::U8: return "u8";
        case SettingType::U16: return "u16";
        case SettingType::U32: return "u32";
        default: return "string";
    }
}
uint32_t typeCap(SettingType t) { return t == SettingType::U8 ? 255u : t == SettingType::U16 ? 65535u : 0xFFFFFFFFu; }

void num(ByteOut& o, uint32_t v) {
    char b[12];
    snprintf(b, sizeof b, "%u", (unsigned)v);
    o.raw(b);
}
// A JSON string of the first `n` bytes of `s`: quote, backslash and control characters escaped, everything else passed through.
void jstr(ByteOut& o, const char* s, size_t n) {
    o.write((uint8_t)'"');
    for (size_t i = 0; i < n; i++) {
        const uint8_t c = (uint8_t)s[i];
        if (c == '"' || c == '\\') { o.write((uint8_t)'\\'); o.write(c); }
        else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", (unsigned)c); o.raw(b); }
        else o.write(c);
    }
    o.write((uint8_t)'"');
}
void jstr(ByteOut& o, const char* s) { jstr(o, s, strlen(s)); }

// The canonical value `v` of `d` as JSON. A secret: "set" / "unset" only. Returns true when a string was cut at CONFIG_GET_VALUE_MAX.
bool value(ByteOut& o, const SettingDef& d, const std::string& v) {
    if (d.secret) { jstr(o, maskSecret(v)); return false; }
    if (d.type == SettingType::Bool) { o.raw(v == "1" ? "true" : "false"); return false; }
    if (d.type != SettingType::Str) { o.raw(v); return false; }
    size_t n = v.size();
    const bool cut = n > CONFIG_GET_VALUE_MAX;
    if (cut) {
        n = CONFIG_GET_VALUE_MAX;
        while (n > 0 && ((uint8_t)v[n] & 0xC0) == 0x80) n--;      // never end inside a UTF-8 sequence
    }
    jstr(o, v.data(), n);
    return cut;
}

void choices(ByteOut& o, const char* list) {
    o.raw(",\"choices\":[");
    const char* p = list;
    bool first = true;
    while (*p) {
        const char* e = strchr(p, '|');
        const size_t n = e ? (size_t)(e - p) : strlen(p);
        if (!first) o.raw(",");
        first = false;
        jstr(o, p, n);
        if (!e) break;
        p = e + 1;
    }
    o.raw("]");
}

bool isHex64(const char* h) {
    if (!h || strlen(h) != 64) return false;
    for (const char* p = h; *p; p++) if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) return false;
    return true;
}

// "<key>: why" / "<key> must be ..." -> the reason without the key (the key is the map's)
std::string reason(const std::string& key, const std::string& err) {
    if (err.compare(0, key.size() + 2, key + ": ") == 0) return err.substr(key.size() + 2);
    if (err.compare(0, key.size() + 1, key + " ") == 0) return err.substr(key.size() + 1);
    return err;
}

} // namespace

bool ConfigTools::registerWith(McpServer& server) {
    bool ok = server.addTool({"config_get", "Read the device settings", kGetDesc, true, false, true, false, nullptr, &ConfigTools::runGet, this});
    ok &= server.addTool({"config_set", "Change device settings", kSetDesc, false, true, false, false, &ConfigTools::setProps, &ConfigTools::runSet, this});
    return ok;
}

std::vector<Prop> ConfigTools::setProps(void*) {
    return {propMap("changes", true, "Settings to change: {\"<key>\": <value>, ...}, at most 16 keys; only keys config_get lists as remote_settable."),
            propStr("expect_config_hash", true, "saved_config_hash from config_get (64 lowercase hex); refused with config_changed when the saved configuration changed since.", 64)};
}

std::unique_ptr<CoreConfig> ConfigTools::loadSaved() {
    std::unique_ptr<CoreConfig> c = running_.clone();          // the product's type; load() writes every registered setting
    if (!store_.load(*c)) return nullptr;
    otaChannelBootFallback(*c);                                // the same rule the boot applied (D17): a stored dev is stable on this build
    return c;
}

void ConfigTools::runGet(void* self, ToolCall& call) {
    ConfigTools& t = *(ConfigTools*)self;
    const std::unique_ptr<CoreConfig> saved = t.loadSaved();
    const std::string runHash = configHash(t.running_);
    const std::string savedHash = saved ? configHash(*saved) : std::string();
    const bool pending = saved && !saved->equals(t.running_);
    const CoreConfig& run = t.running_;
    const CoreConfig* sv = saved.get();
    call.replyStream([&](ByteOut& o) {
        o.raw("{\"device_id\":"); jstr(o, t.deviceId_.c_str());
        o.raw(",\"device_name\":"); jstr(o, cleanText(run.device_name).c_str());
        o.raw(",\"source\":\"running\",\"config_hash\":"); jstr(o, runHash.c_str());
        o.raw(",\"saved_config_hash\":");
        if (sv) jstr(o, savedHash.c_str()); else o.raw("null");
        o.raw(pending ? ",\"restart_pending\":true" : ",\"restart_pending\":false");
        o.raw(",\"settings\":[");
        bool first = true;
        for (const SettingDef& d : deviceRegistry().all()) {          // one setting at a time: no document, no buffer
            if (!first) o.raw(",");
            first = false;
            o.raw("{\"key\":"); jstr(o, d.key);
            o.raw(",\"type\":\""); o.raw(typeName(d.type)); o.raw("\"");
            {                                                        // at most two values alive: the running one and the saved one
                const std::string cur = d.get(run);
                o.raw(",\"value\":");
                if (value(o, d, cur)) o.raw(",\"truncated\":true");
                if (sv) {
                    const std::string next = d.get(*sv);
                    if (next != cur) { o.raw(",\"pending\":"); value(o, d, next); }
                }
            }
            o.raw(ConfigRegistry::remoteAllowed(d) ? ",\"remote_settable\":true" : ",\"remote_settable\":false");
            o.raw(d.secret ? ",\"secret\":true" : ",\"secret\":false");
            o.raw(d.safety ? ",\"safety\":true" : ",\"safety\":false");
            o.raw(d.requires_reboot ? ",\"requires_reboot\":true" : ",\"requires_reboot\":false");
            if (d.hint && *d.hint) { o.raw(",\"hint\":"); jstr(o, d.hint); }
            if (d.type != SettingType::Str && d.type != SettingType::Bool) {
                o.raw(",\"min\":"); num(o, d.min);
                o.raw(",\"max\":"); num(o, d.max < typeCap(d.type) ? d.max : typeCap(d.type));
            }
            if (d.remote_choices && *d.remote_choices) choices(o, d.remote_choices);
            o.raw("}");
        }
        o.raw("]}");
    });
}

void ConfigTools::runSet(void* self, ToolCall& call) {
    ConfigTools& t = *(ConfigTools*)self;
    JsonDocument& out = call.doc();
    out["ok"] = false;
    out["code"] = "invalid";
    JsonObject errors = out["errors"].to<JsonObject>();
    JsonArray restart = out["restart_required"].to<JsonArray>();
    JsonArray applied = out["applied"].to<JsonArray>();
    out["rebooting"] = false;
    out["device_id"] = t.deviceId_;
    out["device_name"] = cleanText(t.running_.device_name);
    auto refuse = [&](const char* code, const char* detail) {
        out["code"] = code;
        if (detail && *detail) out["detail"] = detail;
        call.reply(true);
    };

    JsonObjectConst changes = call.args["changes"].as<JsonObjectConst>();
    const char* expect = call.args["expect_config_hash"] | "";
    if (!isHex64(expect)) return refuse("bad_request", "expect_config_hash must be 64 lowercase hex digits (saved_config_hash from config_get)");
    if (changes.size() == 0) return refuse("bad_request", "changes is empty");
    if (changes.size() > CONFIG_SET_MAX_CHANGES) return refuse("bad_request", "too many changes (at most 16 keys)");
    for (JsonPairConst kv : changes)
        if (strlen(kv.key().c_str()) > CONFIG_KEY_MAX) return refuse("bad_request", "a key is longer than 32 characters");
    const char* busy = t.hooks_.busy ? t.hooks_.busy() : nullptr;
    if (busy && *busy) return refuse("busy", busy);

    std::unique_ptr<CoreConfig> base = t.loadSaved();
    if (!base) return refuse("store_failed", "the saved configuration could not be read; nothing was changed");
    const std::string baseHash = configHash(*base);
    if (baseHash != expect) {
        out["config_hash"] = baseHash;
        return refuse("config_changed", "the saved configuration changed since it was read; read it again with config_get");
    }

    // every key through applyRemote, in request order; all of them are checked so the caller sees every problem at once
    std::unique_ptr<CoreConfig> work = base->clone();
    for (JsonPairConst kv : changes) {
        const std::string key = kv.key().c_str();
        const SettingDef* d = deviceRegistry().find(key);
        if (!d) { errors[key] = "unknown setting"; continue; }
        JsonVariantConst v = kv.value();
        std::string text;
        if (v.is<const char*>()) text = v.as<const char*>();
        else if (v.is<bool>()) {
            if (d->type != SettingType::Bool) { errors[key] = std::string("must be a ") + typeName(d->type) + ", not true/false"; continue; }
            text = v.as<bool>() ? "1" : "0";
        } else if (v.is<int64_t>()) text = std::to_string(v.as<int64_t>());
        else { errors[key] = "must be a string, a whole number or true/false"; continue; }
        std::string err;
        if (!deviceRegistry().applyRemote(*work, key, text, err)) errors[key] = reason(key, err);
    }
    if (errors.size() == 0) {
        for (const std::string& e : validate(*work)) {             // the whole configuration, as a boot would see it
            const size_t c = e.find(':');
            if (c == std::string::npos) { errors["config"] = e; continue; }
            errors[e.substr(0, c)] = reason(e.substr(0, c), e);
        }
    }
    if (errors.size() != 0) return refuse("invalid", "nothing was changed");

    std::vector<const SettingDef*> changed;
    for (const SettingDef& d : deviceRegistry().all())
        if (d.get(*base) != d.get(*work)) changed.push_back(&d);
    if (changed.empty()) {
        out["ok"] = true;
        out["code"] = "unchanged";
        out["config_hash"] = baseHash;
        out["running_config_hash"] = configHash(t.running_);
        return call.reply(false);
    }
    if (!t.store_.save(*work)) return refuse("store_failed", "could not write to flash; nothing was changed");

    std::vector<const SettingDef*> live;
    for (const SettingDef* d : changed) {
        if (d->requires_reboot) { restart.add(d->key); continue; }
        d->set(t.running_, d->get(*work));                          // the setting declares that it needs no restart
        live.push_back(d);
        applied.add(d->key);
    }
    if (!live.empty() && t.hooks_.appliedLive) t.hooks_.appliedLive(live);
    if (t.hooks_.saved) t.hooks_.saved(*work, changed);
    out["ok"] = true;
    out["code"] = "saved";
    out["config_hash"] = configHash(*work);
    out["running_config_hash"] = configHash(t.running_);
    call.reply(false);
}
