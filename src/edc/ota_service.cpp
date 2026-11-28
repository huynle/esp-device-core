#include "edc/ota_service.h"
#include <cstdio>
#include "fota_semver.h"
#include <cstring>

namespace {

void copyStr(char* dst, size_t cap, const char* src) {
    if (!dst || !cap) return;
    if (!src) src = "";
    strncpy(dst, src, cap - 1);
    dst[cap - 1] = 0;
}

bool busyState(fota::State s) {
    return s == fota::State::downloading || s == fota::State::verifying || s == fota::State::rebooting ||
           s == fota::State::pending_verify;
}
// While these run the MQTT TLS session must stay closed (the download needs its own TLS session next to the tunnel).
bool downloadState(fota::State s) {
    return s == fota::State::downloading || s == fota::State::verifying || s == fota::State::rebooting;
}

// Copies only characters that need no JSON escaping (no quote, backslash or control character), at most cap - 1 of them.
void copyJsonSafe(char* dst, size_t cap, const char* src) {
    size_t n = 0;
    for (; src && *src && n + 1 < cap; src++)
        if ((unsigned char)*src >= 0x20 && *src != '"' && *src != '\\') dst[n++] = *src;
    dst[n] = 0;
}

uint64_t intervalMs(uint32_t hours) { return (uint64_t)hours * 3600000ULL; }

// The version a check refused as `rejected` must be in the rejected list and newer than the running one (the library checked
// "newer" before it looked at the list). True and `out` set when exactly one entry qualifies.
bool newerRejected(const fota::OtaStatus& s, const char* v) {
    int cmp = 0;
    return s.rejected && s.rejected->contains(v) && fota::compareVersions(v, s.current_version ? s.current_version : "", cmp) && cmp > 0;
}
bool uniqueRejectedOffer(const fota::OtaStatus& s, char* out, size_t cap) {
    if (!s.rejected) return false;
    int found = -1;
    for (uint8_t i = 0; i < s.rejected->count; i++) {
        if (!newerRejected(s, s.rejected->version[i])) continue;
        if (found >= 0) return false;
        found = i;
    }
    if (found < 0) return false;
    copyStr(out, cap, s.rejected->version[found]);
    return true;
}

} // namespace

// ================================================================ identity / config
std::string otaManifestUrl(const OtaProduct& p, const char* chip, const char* channel) {
    if (!chip || !*chip || !otaChannelKnown(channel)) return "";   // which channel a build may select is decided before this
    return std::string("https://") + p.host + "/" + p.product + "/" + chip + "/" + channel + "/manifest.json";
}

fota::OtaConfig otaBuildConfig(const OtaProduct& p, const char* const* hostList, const char* chip, const char* channel, char* urlBuf, size_t urlCap) {
    static const char kEmpty[] = "";
    fota::OtaConfig c;
    std::string url = otaManifestUrl(p, chip, channel);
    if (urlBuf && urlCap && url.size() < urlCap && !url.empty()) {
        memcpy(urlBuf, url.c_str(), url.size() + 1);
        c.manifest_url = urlBuf;
    } else {
        if (urlBuf && urlCap) urlBuf[0] = 0;
        c.manifest_url = urlBuf && urlCap ? urlBuf : kEmpty;   // an empty URL can never be fetched: never another channel
    }
    c.channel = otaEffectiveChannel(channel, true);   // a known name (static storage); unknown -> stable, with the empty URL above
    c.allowed_hosts = hostList;
    c.allowed_host_count = 1;
    c.keys = p.keys;
    c.key_count = p.key_count;
    c.self_test_deadline_ms = p.self_test_deadline_ms;
    c.auto_check.enabled = false;   // OtaService does auto-check / auto-install
    return c;
}

// ================================================================ engine adapter
FleetOtaEngine::FleetOtaEngine(fota::FleetOta& ota) : ota_(ota) {
    // The library's own auto-check also INSTALLS and cannot close MQTT first: always off, OtaService schedules instead.
    ota_.setAutoCheck(false, fota::kMinAutoCheckIntervalMs);
}

// ================================================================ service
OtaService::OtaService(IOtaEngine& eng, IOtaHost& host, IOtaPolicy& policy, const char* channel)
    : eng_(eng), host_(host), policy_(policy) {
    copyStr(channel_, sizeof channel_, otaEffectiveChannel(channel, true));
}

void OtaService::setIdentity(const char* deviceId, const char* deviceName) {
    copyJsonSafe(deviceId_, sizeof deviceId_, deviceId);
    copyJsonSafe(deviceName_, sizeof deviceName_, deviceName);
}

void OtaService::begin(uint64_t nowMs) {
    now_ = nowMs;
    nextAuto_ = nowMs + intervalMs(hours_);
    eng_.begin();
}

bool OtaService::busy() const { return queued_ || held_ || busyState(eng_.currentState()); }

void OtaService::setAuto(OtaAutoMode m, uint32_t h) {
    mode_ = m;
    hours_ = h < 1 ? 1 : (h > OTA_INTERVAL_H_MAX ? OTA_INTERVAL_H_MAX : h);
    nextAuto_ = now_ + intervalMs(hours_);
}

OtaCallResult OtaService::check(bool force) {
    OtaCallResult c;
    if (queued_ || held_ || busyState(eng_.currentState())) { c.code = "busy"; return c; }
    host_.mqttHold(true);   // the manifest fetch opens a TLS session; there is no heap for a third one next to MQTT
    fota::Reason r = eng_.check();
    host_.mqttHold(false);
    c.ok = r == fota::Reason::none;
    c.code = fota::reasonName(r);
    c.update_available = c.ok;   // a rejected version is never "available": auto-install and a plain update cannot take it
    if (c.ok) copyStr(c.available, sizeof c.available, eng_.status().available_version);
    if (r == fota::Reason::rejected) {
        copyStr(c.detail, sizeof c.detail, "failed here before; retry only with force");
        if (force) uniqueRejectedOffer(eng_.status(), c.rejected_offer, sizeof c.rejected_offer);
    }
    return c;
}

OtaCallResult OtaService::update(const char* version, bool force) {
    OtaCallResult u;
    if (!version || !*version) { u.code = "version_required"; copyStr(u.detail, sizeof u.detail, "exact version required"); return u; }
    if (queued_ || held_ || busyState(eng_.currentState())) { u.code = "busy"; return u; }
    if (force) {
        // The rule "only what the last check offered" still holds: the forced path runs that check now. A normal offer must match
        // exactly; a `rejected` offer must be a remembered version newer than the running one, and the library's own forced
        // re-check then refuses anything but the exact manifest version (version_mismatch).
        OtaCallResult c = check(true);
        if (c.ok) {
            copyStr(u.available, sizeof u.available, c.available);
            if (strcmp(version, c.available) != 0) { u.code = "version_mismatch"; return u; }
        } else if (!strcmp(c.code, "rejected")) {
            copyStr(u.available, sizeof u.available, c.rejected_offer);
            if (!newerRejected(eng_.status(), version) || (c.rejected_offer[0] && strcmp(version, c.rejected_offer) != 0)) {
                u.code = "version_mismatch";
                return u;
            }
        } else {
            u.code = c.code;
            copyStr(u.detail, sizeof u.detail, c.detail);
            return u;
        }
    } else {
        const fota::OtaStatus s = eng_.status();
        const char* avail = s.available_version;
        if (!avail || !*avail) {
            if (s.last_check == fota::Reason::rejected) {
                u.code = "rejected";
                copyStr(u.detail, sizeof u.detail, "failed here before; retry with force");
            } else {
                u.code = "no_update_available";
            }
            return u;
        }
        copyStr(u.available, sizeof u.available, avail);
        if (strcmp(version, avail) != 0) { u.code = "version_mismatch"; return u; }
    }
    char why[48];
    if (!policy_.canUpdateNow(why, sizeof why)) { u.code = "device_refused"; copyStr(u.detail, sizeof u.detail, why); return u; }
    copyStr(queuedVersion_, sizeof queuedVersion_, version);
    queuedForce_ = force;
    queued_ = true;   // the download starts from tick(): the MCP reply goes out first, the re-check blocks
    u.ok = true;
    u.forced = force;
    u.code = "started";
    return u;
}

void OtaService::tick(uint64_t nowMs) {
    now_ = nowMs;
    if (queued_) {
        queued_ = false;
        startUpdate(queuedVersion_, queuedForce_);
        queuedForce_ = false;
    }
    eng_.loop();
    if (held_ && !downloadState(eng_.currentState())) endHold();   // the download ended without a reboot: give MQTT (and the TX power) back
    autoStep();
}

void OtaService::startUpdate(const char* version, bool force) {
    held_ = true;
    host_.mqttHold(true);
    if (watcher_) watcher_->downloadStarting();   // before the engine connects: the TLS handshake is part of the download
    fota::Reason r = eng_.update(version, force);
    lastReason_ = fota::reasonName(r);
    if (r != fota::Reason::none) endHold();
}

void OtaService::endHold() {
    held_ = false;
    host_.mqttHold(false);
    if (watcher_) watcher_->downloadEnded();
}

void OtaService::autoStep() {
    if (mode_ == OtaAutoMode::Off || now_ < nextAuto_) return;
    if (!host_.wifiUp() || queued_ || held_ || busyState(eng_.currentState())) return;   // not consumed: retried next tick
    nextAuto_ = now_ + intervalMs(hours_);
    OtaCallResult c = check();
    if (mode_ != OtaAutoMode::Install || !c.ok) return;
    char why[48];
    if (policy_.canUpdateNow(why, sizeof why)) startUpdate(c.available, false);   // never forced; else: the next interval tries again
}

OtaOverview OtaService::overview() const {
    fota::OtaStatus s = eng_.status();
    OtaOverview o;
    copyStr(o.version, sizeof o.version, s.current_version);
    copyStr(o.slot, sizeof o.slot, s.running_slot);
    copyStr(o.state, sizeof o.state, fota::stateName(s.state));
    fota::formatLastResult(s.last_result, o.last_result, sizeof o.last_result);
    copyStr(o.available, sizeof o.available, s.available_version);
    return o;
}

size_t OtaService::statusJson(char* out, size_t cap) const {
    if (!out || !cap) return 0;
    fota::OtaStatus s = eng_.status();
    char avail[48];
    if (s.available_version && *s.available_version) snprintf(avail, sizeof avail, "\"%.33s\"", s.available_version);
    else copyStr(avail, sizeof avail, "null");
    char waiting[32];
    const char* w = policy_.selfTestWaitingFor();
    if (s.state == fota::State::pending_verify && w && *w) snprintf(waiting, sizeof waiting, "\"%.20s\"", w);
    else copyStr(waiting, sizeof waiting, "null");
    int n = snprintf(out, cap,
                     "{\"device_id\":\"%s\",\"device_name\":\"%s\",\"current_version\":\"%.32s\",\"running_slot\":\"%.15s\",\"state\":\"%s\","
                     "\"last_result\":{\"kind\":\"%s\",\"reason\":\"%s\",\"version\":\"%.32s\"},"
                     "\"available_version\":%s,\"last_check\":\"%s\",\"progress\":%lu,\"total\":%lu,"
                     "\"channel\":\"%s\",\"auto\":{\"mode\":\"%s\",\"interval_h\":%lu},\"update_queued\":%s,"
                     "\"self_test_waiting\":%s}",
                     deviceId_, deviceName_, s.current_version ? s.current_version : "", s.running_slot ? s.running_slot : "", fota::stateName(s.state),
                     fota::resultKindName(s.last_result.kind), fota::reasonName(s.last_result.reason), s.last_result.version, avail,
                     fota::reasonName(s.last_check), (unsigned long)s.progress_bytes, (unsigned long)s.total_bytes, channel_,
                     otaAutoName(mode_), (unsigned long)hours_, queued_ ? "true" : "false", waiting);
    if (n < 0 || (size_t)n >= cap) { out[0] = 0; return 0; }
    size_t len = (size_t)n;
    if (s.rejected && s.rejected->count) {   // like the library: the key only when the list is not empty, oldest first
        len--;                               // reopen the object
        for (uint8_t i = 0; i < s.rejected->count; i++) {
            n = snprintf(out + len, cap - len, "%s\"%.32s\"", i ? "," : ",\"rejected\":[", s.rejected->version[i]);   // semver: no quoting needed
            if (n < 0 || (size_t)n >= cap - len) { out[0] = 0; return 0; }
            len += (size_t)n;
        }
        n = snprintf(out + len, cap - len, "]}");
        if (n < 0 || (size_t)n >= cap - len) { out[0] = 0; return 0; }
        len += (size_t)n;
    }
    return len;
}

// ================================================================ console / status line
size_t otaConsoleCommand(OtaService* svc, const char* sub, const char* arg, char* out, size_t cap, bool force) {
    if (!out || !cap) return 0;
    if (!sub) sub = "";
    if (!arg) arg = "";
    int n;
    if (!svc) {
        n = snprintf(out, cap, "{\"error\":\"ota not available in this build\"}");
    } else if (!strcmp(sub, "status")) {
        size_t len = svc->statusJson(out, cap);
        if (len) return len;
        n = snprintf(out, cap, "{\"error\":\"status does not fit\"}");
    } else if (!strcmp(sub, "check")) {
        OtaCallResult c = svc->check(force);
        char extra[320] = {0};
        const char* hint = otaReasonText(c.code);
        if (c.rejected_offer[0]) snprintf(extra, sizeof extra, ",\"rejected_offer\":\"%.33s\"", c.rejected_offer);
        if (*hint) snprintf(extra + strlen(extra), sizeof extra - strlen(extra), ",\"hint\":\"%s\"", hint);
        n = snprintf(out, cap, "{\"ok\":%s,\"code\":\"%s\",\"update_available\":%s,\"available\":\"%s\"%s}", c.ok ? "true" : "false",
                     c.code, c.update_available ? "true" : "false", c.available, extra);
    } else if (!strcmp(sub, "update")) {
        if (!*arg) {
            n = snprintf(out, cap, "{\"error\":\"exact version required: ota update <version> (see ota check)\"}");
        } else {
            OtaCallResult u = svc->update(arg, force);
            const char* hint = otaReasonText(u.code);
            n = snprintf(out, cap, "{\"ok\":%s,\"code\":\"%s\",\"detail\":\"%s\",\"forced\":%s%s%s%s}", u.ok ? "true" : "false", u.code, u.detail,
                         u.forced ? "true" : "false", *hint ? ",\"hint\":\"" : "", hint, *hint ? "\"" : "");
        }
    } else {
        n = snprintf(out, cap, "{\"error\":\"usage: ota status|check [force]|update <version> [force]\"}");
    }
    if (n < 0) { out[0] = 0; return 0; }
    return (size_t)n >= cap ? cap - 1 : (size_t)n;
}

size_t otaStatusSuffix(const fota::OtaStatus& s, char* out, size_t cap) {
    if (!out || !cap) return 0;
    out[0] = 0;
    int n = 0;
    switch (s.state) {
        case fota::State::idle:
        case fota::State::ok: return 0;
        case fota::State::available: n = snprintf(out, cap, " ota=available %.32s", s.available_version ? s.available_version : ""); break;
        case fota::State::downloading:
            if (s.total_bytes) n = snprintf(out, cap, " ota=downloading %u%%", (unsigned)((uint64_t)s.progress_bytes * 100 / s.total_bytes));
            else n = snprintf(out, cap, " ota=downloading");
            break;
        default: n = snprintf(out, cap, " ota=%s", fota::stateName(s.state)); break;
    }
    if (n < 0) { out[0] = 0; return 0; }
    return (size_t)n >= cap ? cap - 1 : (size_t)n;
}
