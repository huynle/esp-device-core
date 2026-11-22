// Boot mode decision, setup-AP window, button hold state machine, LED patterns.
// Pure logic. No Arduino headers.
#pragma once
#include <cstdint>
#include "edc/device_config.h"
#include "edc/edc_config.h"

enum class Mode : uint8_t { Provisioning, Normal };
enum class WifiState : uint8_t { Disconnected, Connecting, Connected };

struct ModeState {                 // persists across calls; reset by reboot
    bool apOpen = false;
    uint64_t apOpenedMs = 0;
    uint32_t apWindowMs = 0;       // 0 = open until config is saved (provisioning mode)
    bool everConnected = false;
    bool fallbackUsed = false;
};

struct ModeFlags {
    bool portalRequest = false;    // edge: button hold >= 5 s, or console `portal`
    bool portalClose = false;      // edge: config saved from the portal
};

struct ModeDecision {
    Mode mode = Mode::Provisioning;
    bool apOpen = false;           // SoftAP + captive portal
    bool connectSta = false;       // join the configured WiFi
    bool services = false;         // tunnel + MQTT + OTA allowed (they still need WiFi)
    uint32_t apRemainingS = 0;     // 0 when closed or open-ended
};

constexpr uint32_t AP_WINDOW_MS = EDC_AP_WINDOW_S * 1000u;
constexpr uint32_t STA_FALLBACK_MS = EDC_STA_FALLBACK_S * 1000u;

// `cfg` is the config the unit booted with. `nowMs` is time since boot.
ModeDecision decideMode(const CoreConfig& cfg, uint64_t nowMs, WifiState wifi, ModeState& st,
                        const ModeFlags& flags);

enum class ButtonEvent : uint8_t { None, PortalRequest, FactoryReset };

class ButtonMonitor {
public:
    ButtonMonitor(uint32_t portalMs = EDC_BUTTON_PORTAL_MS, uint32_t resetMs = EDC_BUTTON_RESET_MS,
                  uint32_t debounceMs = 30)
        : portalMs_(portalMs), resetMs_(resetMs), debounceMs_(debounceMs) {}
    // Feed the raw (active) level. Returns at most one event per call; each fires once per press.
    ButtonEvent update(bool pressed, uint64_t nowMs);
    bool held() const { return stable_; }
    uint32_t heldMs(uint64_t nowMs) const { return stable_ ? (uint32_t)(nowMs - pressStart_) : 0; }
private:
    uint32_t portalMs_, resetMs_, debounceMs_;
    bool raw_ = false, stable_ = false;
    uint64_t rawSince_ = 0, pressStart_ = 0;
    bool portalFired_ = false, resetFired_ = false;
};

enum class LedState : uint8_t { Unconfigured, WifiConnecting, TunnelConnected, Fault, PortalOpen };
LedState chooseLedState(bool fault, bool portalOpen, bool configured, bool tunnelUp);
bool ledLevel(LedState s, uint64_t nowMs);          // true = LED on
uint32_t ledPeriodMs(LedState s);
