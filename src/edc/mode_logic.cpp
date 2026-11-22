#include "edc/mode_logic.h"

ModeDecision decideMode(const CoreConfig& cfg, uint64_t nowMs, WifiState wifi, ModeState& st,
                        const ModeFlags& flags) {
    ModeDecision d;
    if (wifi == WifiState::Connected) st.everConnected = true;

    if (!isComplete(cfg)) {
        // Nothing to run yet: setup AP stays open until a config is saved. No tunnel, no MQTT.
        d.mode = Mode::Provisioning;
        st.apOpen = true;
        st.apWindowMs = 0;
        d.apOpen = true;
        return d;
    }

    d.mode = Mode::Normal;
    d.connectSta = true;
    d.services = true;

    auto openWindow = [&]() {
        st.apOpen = true;
        st.apOpenedMs = nowMs;
        st.apWindowMs = AP_WINDOW_MS;
    };
    if (flags.portalRequest) openWindow();
    if (!st.everConnected && !st.fallbackUsed && nowMs >= STA_FALLBACK_MS) {
        st.fallbackUsed = true;       // one automatic window per boot
        openWindow();
    }
    if (flags.portalClose) st.apOpen = false;
    if (st.apOpen && st.apWindowMs != 0 && nowMs - st.apOpenedMs >= st.apWindowMs) st.apOpen = false;

    d.apOpen = st.apOpen;
    if (st.apOpen && st.apWindowMs != 0) {
        uint64_t left = st.apWindowMs - (nowMs - st.apOpenedMs);
        d.apRemainingS = (uint32_t)((left + 999) / 1000);
    }
    return d;
}

ButtonEvent ButtonMonitor::update(bool pressed, uint64_t nowMs) {
    if (pressed != raw_) {
        raw_ = pressed;
        rawSince_ = nowMs;
    }
    if (raw_ != stable_ && nowMs - rawSince_ >= debounceMs_) {
        stable_ = raw_;
        if (stable_) {
            pressStart_ = rawSince_;
            portalFired_ = resetFired_ = false;
        }
    }
    if (!stable_) return ButtonEvent::None;
    uint64_t held = nowMs - pressStart_;
    // at most one event per call; portal first so a sampling gap can never jump straight to a reset
    if (!portalFired_ && held >= portalMs_) { portalFired_ = true; return ButtonEvent::PortalRequest; }
    if (!resetFired_ && held >= resetMs_) { resetFired_ = true; return ButtonEvent::FactoryReset; }
    return ButtonEvent::None;
}

namespace {
// alternating on/off segment durations, starting with "on"
struct Pattern { const uint16_t* seg; uint8_t n; };
const uint16_t UNCONF[] = {200, 200};
const uint16_t CONNECTING[] = {1000, 1000};
const uint16_t TUNNEL[] = {1900, 100};
const uint16_t FAULT[] = {60, 60};
const uint16_t PORTAL[] = {100, 100, 100, 700};

Pattern patternFor(LedState s) {
    switch (s) {
        case LedState::Unconfigured: return {UNCONF, 2};
        case LedState::WifiConnecting: return {CONNECTING, 2};
        case LedState::TunnelConnected: return {TUNNEL, 2};
        case LedState::Fault: return {FAULT, 2};
        case LedState::PortalOpen: return {PORTAL, 4};
    }
    return {FAULT, 2};
}
} // namespace

LedState chooseLedState(bool fault, bool portalOpen, bool configured, bool tunnelUp) {
    if (fault) return LedState::Fault;
    if (!configured) return LedState::Unconfigured;
    if (portalOpen) return LedState::PortalOpen;
    return tunnelUp ? LedState::TunnelConnected : LedState::WifiConnecting;
}

uint32_t ledPeriodMs(LedState s) {
    Pattern p = patternFor(s);
    uint32_t sum = 0;
    for (uint8_t i = 0; i < p.n; i++) sum += p.seg[i];
    return sum;
}

bool ledLevel(LedState s, uint64_t nowMs) {
    Pattern p = patternFor(s);
    uint32_t pos = (uint32_t)(nowMs % ledPeriodMs(s));
    for (uint8_t i = 0; i < p.n; i++) {
        if (pos < p.seg[i]) return i % 2 == 0;
        pos -= p.seg[i];
    }
    return false;
}
