#include "edc/ota_tx_power.h"
#include <cstdio>
#include <utility>

namespace {
// Arduino-ESP32 wifi_power_t, highest first, from 21 dBm down to 2 dBm (the lowest ESP-IDF accepts; -1 dBm is left out).
const int8_t kLevels[] = {84, 82, 80, 78, 76, 74, 68, 60, 52, 44, 34, 28, 20, 8};
} // namespace

int8_t otaTxPowerLevel(uint8_t dbm) {
    if (dbm == 0) return 0;
    const int q = (dbm < 2 ? 2 : dbm > 21 ? 21 : dbm) * 4;
    for (int8_t l : kLevels)
        if (l <= q) return l;
    return 8;
}

const char* otaTxPowerText(int8_t q, char* out, size_t cap) {
    if (!out || !cap) return out;
    const int v = q < 0 ? -q : q;
    static const char* const kFrac[] = {"", ".25", ".5", ".75"};
    snprintf(out, cap, "%s%d%s", q < 0 ? "-" : "", v / 4, kFrac[v % 4]);
    return out;
}

OtaTxPowerGuard::OtaTxPowerGuard(IWifiTxPower& radio, uint8_t dbm, LogFn log)
    : radio_(radio), target_(otaTxPowerLevel(dbm)), log_(std::move(log)) {}

void OtaTxPowerGuard::say(const char* line) {
    if (log_) log_(line);
}

void OtaTxPowerGuard::downloadStarting() {
    if (!target_ || active_) return;   // 0: off
    active_ = true;
    char line[96], was[12], to[12];
    otaTxPowerText(target_, to, sizeof to);
    if (!radio_.read(previous_)) {
        say("[ota] wifi tx power unchanged for the download: could not read it");
        return;
    }
    otaTxPowerText(previous_, was, sizeof was);
    if (previous_ <= target_) {
        snprintf(line, sizeof line, "[ota] wifi tx power stays %s dBm for the download (at or below %s dBm)", was, to);
        say(line);
        return;
    }
    if (!radio_.write(target_)) {
        snprintf(line, sizeof line, "[ota] wifi tx power unchanged for the download: could not set %s dBm", to);
        say(line);
        return;
    }
    lowered_ = true;
    snprintf(line, sizeof line, "[ota] wifi tx power %s dBm for the download (was %s dBm)", to, was);
    say(line);
}

void OtaTxPowerGuard::downloadEnded() {
    if (!active_) return;
    active_ = false;
    if (!lowered_) return;
    lowered_ = false;
    char line[96], was[12];
    otaTxPowerText(previous_, was, sizeof was);
    snprintf(line, sizeof line, radio_.write(previous_) ? "[ota] wifi tx power restored to %s dBm" : "[ota] wifi tx power: could not restore %s dBm", was);
    say(line);
}
