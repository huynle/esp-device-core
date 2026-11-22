#include "edc/config_store.h"
#include <cstdlib>
#include <cstring>

namespace {

std::string toText(uint32_t v) { return std::to_string(v); }

// Reads one setting out of the backend as canonical text; false when the key is absent (the caller applies the default).
bool readOne(IKvStore& kv, const SettingDef& d, std::string& text) {
    if (!kv.isKey(d.nvs_key)) return false;
    switch (d.type) {
        case SettingType::Str: text = kv.getString(d.nvs_key, d.def); return true;
        case SettingType::Bool: text = kv.getBool(d.nvs_key, d.def[0] == '1') ? "1" : "0"; return true;
        case SettingType::U8: text = toText(kv.getU8(d.nvs_key, 0)); return true;
        case SettingType::U16: text = toText(kv.getU16(d.nvs_key, 0)); return true;
        case SettingType::U32: text = toText(kv.getU32(d.nvs_key, 0)); return true;
    }
    return false;
}

// true when the backend took the value (a zero-length string counts: nothing to write is not a failure)
bool writeOne(IKvStore& kv, const SettingDef& d, const std::string& text) {
    switch (d.type) {
        case SettingType::Str: return kv.putString(d.nvs_key, text) > 0 || text.empty();
        case SettingType::Bool: return kv.putBool(d.nvs_key, text == "1") > 0;
        case SettingType::U8: return kv.putU8(d.nvs_key, (uint8_t)strtoul(text.c_str(), nullptr, 10)) > 0;
        case SettingType::U16: return kv.putU16(d.nvs_key, (uint16_t)strtoul(text.c_str(), nullptr, 10)) > 0;
        case SettingType::U32: return kv.putU32(d.nvs_key, (uint32_t)strtoul(text.c_str(), nullptr, 10)) > 0;
    }
    return false;
}

} // namespace

bool RegistryConfigStore::load(CoreConfig& out) {
    if (!kv_.begin(true)) return false;
    const bool ok = kv_.isKey("ver") && kv_.getU8("ver", 0) == CONFIG_SCHEMA_VERSION;
    if (ok) {
        for (const SettingDef& d : deviceRegistry().all()) {
            std::string text;
            if (!readOne(kv_, d, text)) {
                // Keys older firmware never wrote. A unit flashed before the TLS flag existed used port 1883 by default.
                if (!strcmp(d.key, "mqtt_port")) text = "1883";
                else text = d.def;
            }
            if (!strcmp(d.key, "mqtt_tls")) {
                // pre-0.3.1 flash has no flag: TLS iff the port is 8883; a stored value always wins
                text = mqttTlsFromStored(kv_.isKey(d.nvs_key), text == "1", out.mqtt_port) ? "1" : "0";
            }
            d.set(out, text);
        }
    }
    kv_.end();
    return ok;
}

bool RegistryConfigStore::save(const CoreConfig& cfg) {
    if (!kv_.begin(false)) return false;
    kv_.remove("ver");                                    // a power cut mid-write leaves "no config", not a half config
    bool ok = true;
    for (const SettingDef& d : deviceRegistry().all()) ok &= writeOne(kv_, d, d.get(cfg));
    if (ok) ok = kv_.putU8("ver", CONFIG_SCHEMA_VERSION) == 1;
    if (!ok) kv_.remove("ver");
    kv_.end();
    return ok;
}

void RegistryConfigStore::erase() {
    if (kv_.begin(false)) { kv_.clear(); kv_.end(); }
}
