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
inline bool otaChannelValid(const char* c) { return c && (!strcmp(c, "stable") || !strcmp(c, "beta")); }
inline bool otaIntervalHoursValid(uint32_t h) { return h >= 1 && h <= OTA_INTERVAL_H_MAX; }
