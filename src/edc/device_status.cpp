#include "edc/device_status.h"
#include <cstdio>
#include <cstring>
#include "edc/sha256.h"

std::string formatMac(const uint8_t mac[6]) {
    char b[18];
    snprintf(b, sizeof b, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return b;
}

// ---------------------------------------------------------------- configuration hash
namespace {

const char* typeTag(SettingType t) {
    switch (t) {
        case SettingType::Str: return "s";
        case SettingType::Bool: return "b";
        case SettingType::U8: return "u8";
        case SettingType::U16: return "u16";
        case SettingType::U32: return "u32";
    }
    return "?";
}

// Feeds the canonical text to `out(ptr, len)` piece by piece: non-secret settings in byte order of their keys (selection by "smallest key
// greater than the previous one": no sorted copy, keys are unique in a registry).
template <class Out>
void canonical(const CoreConfig& c, const ConfigRegistry& r, Out&& out) {
    out(CONFIG_HASH_FORMAT, strlen(CONFIG_HASH_FORMAT));
    out("\n", 1);
    const char* prev = nullptr;
    for (;;) {
        const SettingDef* next = nullptr;
        for (const SettingDef& d : r.all()) {
            if (d.secret || !d.get) continue;
            if (prev && strcmp(d.key, prev) <= 0) continue;
            if (!next || strcmp(d.key, next->key) < 0) next = &d;
        }
        if (!next) return;
        const std::string v = next->get(c);
        char len[16];
        const int ln = snprintf(len, sizeof len, ":%u:", (unsigned)v.size());
        out(next->key, strlen(next->key));
        out(":", 1);
        out(typeTag(next->type), strlen(typeTag(next->type)));
        out(len, (size_t)ln);
        out(v.data(), v.size());
        out("\n", 1);
        prev = next->key;
    }
}

} // namespace

std::string configCanonical(const CoreConfig& c, const ConfigRegistry& r) {
    std::string t;
    canonical(c, r, [&t](const char* p, size_t n) { t.append(p, n); });
    return t;
}

std::string configHash(const CoreConfig& c, const ConfigRegistry& r) {
    Sha256 h;
    canonical(c, r, [&h](const char* p, size_t n) { h.update(p, n); });
    char hex[65];
    h.finishHex(hex);
    return hex;
}

std::string configHash(const CoreConfig& c) { return configHash(c, deviceRegistry()); }

// ---------------------------------------------------------------- identity
StatusIdentity statusIdentity(const PlatformInfo& p, const ProductProfile& profile) {
    StatusIdentity id;
    id.device_id = p.wifi_mac_valid ? formatMac(p.wifi_mac) : std::string();
    id.device_name = p.device_name;
    id.product = profile.product.empty() ? profile.slug : profile.product;
    id.chip = p.chip;
    id.board = profile.board;
    id.rssi = p.wifi_rssi;
    id.config_hash = p.config_hash;
    id.last_crash = p.last_crash_summary;
    return id;
}

namespace {

enum Key { kDeviceId, kDeviceName, kProduct, kChip, kBoard, kRssi, kConfigHash, kLastCrash, kKeys };
const char* const kNames[kKeys] = {"device_id", "device_name", "product", "chip", "board", "rssi", "config_hash", "last_crash"};

bool ws(char ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; }

// Checks that buf[open..close] is one JSON object (braces/brackets balanced outside strings, `close` is its end) and marks which of the
// identity keys are present at its top level. Not a full validator: the product's serializer produced it.
bool scanObject(const char* buf, size_t open, size_t close, bool present[kKeys], bool& empty) {
    int depth = 0;
    bool inStr = false;
    size_t strStart = 0;
    empty = true;
    for (size_t i = open; i <= close; i++) {
        const char ch = buf[i];
        if (inStr) {
            if (ch == '\\') { i++; continue; }
            if (ch != '"') continue;
            inStr = false;
            if (depth != 1) continue;
            size_t j = i + 1;
            while (j < close && ws(buf[j])) j++;
            if (buf[j] != ':') continue;                                  // a string value, not a key
            const size_t n = i - strStart;
            for (int k = 0; k < kKeys; k++)
                if (strlen(kNames[k]) == n && !memcmp(buf + strStart, kNames[k], n)) present[k] = true;
            continue;
        }
        if (depth == 1 && i != close && !ws(ch)) empty = false;
        if (ch == '"') { inStr = true; strStart = i + 1; }
        else if (ch == '{' || ch == '[') depth++;
        else if (ch == '}' || ch == ']') {
            depth--;
            if (depth == 0) return i == close && !inStr;
            if (depth < 0) return false;
        }
    }
    return false;
}

// Writes into out[0..cap) if out is set, always counts.
struct Emit {
    char* out;
    size_t cap, n = 0;
    void raw(const char* s, size_t len) {
        if (out) for (size_t i = 0; i < len && n + i < cap; i++) out[n + i] = s[i];
        n += len;
    }
    void raw(const char* s) { raw(s, strlen(s)); }
    void str(const std::string& v) {
        raw("\"", 1);
        for (unsigned char ch : v) {
            if (ch == '"' || ch == '\\') { const char e[2] = {'\\', (char)ch}; raw(e, 2); }
            else if (ch < 0x20) { char e[8]; snprintf(e, sizeof e, "\\u%04x", ch); raw(e, 6); }
            else { const char c1 = (char)ch; raw(&c1, 1); }
        }
        raw("\"", 1);
    }
};

void emitIdentity(Emit& e, const StatusIdentity& id, const bool present[kKeys], bool empty) {
    bool first = empty;
    for (int k = 0; k < kKeys; k++) {
        if (present[k]) continue;
        if (!first) e.raw(",", 1);
        first = false;
        e.raw("\"");
        e.raw(kNames[k]);
        e.raw("\":");
        switch (k) {
            case kDeviceId: e.str(id.device_id); break;
            case kDeviceName: e.str(id.device_name); break;
            case kProduct: e.str(id.product); break;
            case kChip: e.str(id.chip); break;
            case kBoard: e.str(id.board); break;
            case kRssi: { char b[16]; snprintf(b, sizeof b, "%d", id.rssi); e.raw(b); break; }
            case kConfigHash: e.str(id.config_hash); break;
            case kLastCrash: e.raw(id.last_crash.empty() ? "null" : id.last_crash.c_str()); break;   // a JSON value (crashReportSummaryJson)
        }
    }
}

} // namespace

size_t statusAppendIdentity(char* buf, size_t len, size_t cap, const StatusIdentity& id) {
    if (!buf || len == 0 || len > cap) return len;
    size_t open = 0, close = len;
    while (open < len && ws(buf[open])) open++;
    while (close > open && ws(buf[close - 1])) close--;
    if (open >= close || buf[open] != '{' || buf[close - 1] != '}') return len;
    close--;                                                            // index of the closing brace
    bool present[kKeys] = {};
    bool empty = true;
    if (!scanObject(buf, open, close, present, empty)) return len;
    Emit count{nullptr, 0};
    emitIdentity(count, id, present, empty);
    if (count.n == 0) return len;                                       // every key is the product's own
    const size_t total = close + count.n + 1;
    if (total > cap) return len;                                        // would not fit: the product's payload, unchanged
    Emit w{buf + close, cap - close};
    emitIdentity(w, id, present, empty);
    buf[close + count.n] = '}';
    if (total < cap) buf[total] = 0;
    return total;
}
