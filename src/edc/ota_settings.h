// OTA settings vocabulary shared by the config (device_config), the console and the service. Header only, no OTA library
// dependency: the device config validates against it without linking the OTA engine. No Arduino headers.
#pragma once
#include <cstdint>
#include <cstring>

constexpr uint32_t OTA_INTERVAL_H_DEFAULT = 24;
constexpr uint32_t OTA_INTERVAL_H_MAX = 8760;   // one year
#define OTA_DEFAULT_CHANNEL "stable"
#define OTA_DEFAULT_AUTO "off"

enum class OtaAutoMode : uint8_t { Off, Check, Install };

inline bool parseOtaAuto(const char* s, OtaAutoMode& out) {
    if (!s) return false;
    if (!strcmp(s, "off")) out = OtaAutoMode::Off;
    else if (!strcmp(s, "check")) out = OtaAutoMode::Check;
    else if (!strcmp(s, "install")) out = OtaAutoMode::Install;
    else return false;
    return true;
}
inline const char* otaAutoName(OtaAutoMode m) {
    switch (m) {
        case OtaAutoMode::Check: return "check";
        case OtaAutoMode::Install: return "install";
        default: return "off";
    }
}
// Channels. `dev` is a known channel (manifest URL, library config) but a device may select it only when its PRODUCT opts in at build
// time (ProductProfile::allow_dev_channel); a production build refuses it everywhere and falls back to stable at boot.
inline bool otaChannelKnown(const char* c) { return c && (!strcmp(c, "stable") || !strcmp(c, "beta") || !strcmp(c, "dev")); }
// May this build select `c`? The one-argument form is the production rule: stable | beta.
inline bool otaChannelValid(const char* c, bool allowDev = false) {
    return c && (!strcmp(c, "stable") || !strcmp(c, "beta") || (allowDev && !strcmp(c, "dev")));
}
// The channel the device really uses: `c` when this build may select it, else stable.
inline const char* otaEffectiveChannel(const char* c, bool allowDev) {
    if (!otaChannelValid(c, allowDev)) return OTA_DEFAULT_CHANNEL;
    return !strcmp(c, "beta") ? "beta" : (!strcmp(c, "dev") ? "dev" : "stable");
}
inline const char* otaChannelChoices(bool allowDev) { return allowDev ? "stable|beta|dev" : "stable|beta"; }
inline bool otaIntervalHoursValid(uint32_t h) { return h >= 1 && h <= OTA_INTERVAL_H_MAX; }
