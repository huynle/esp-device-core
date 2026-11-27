// Lower WiFi TX power while a pull OTA download runs, and put it back afterwards. A mitigation for units on a weak 5 V supply, where the
// radio's current peaks during a long download can pull the rail down far enough to wedge the chip; it is not a substitute for an adequate
// supply. OtaService tells an IOtaDownloadWatcher when its download window opens (before the engine connects) and closes (failure,
// timeout, refusal, any state that is no longer downloading / verifying / rebooting); OtaTxPowerGuard is that watcher. The radio is behind
// IWifiTxPower (the device implements it with esp_wifi_get/set_max_tx_power). Pure logic, no Arduino headers.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>

// The download window of OtaService: starting before the engine's update() call, ended once the download is over without a reboot.
class IOtaDownloadWatcher {
public:
    virtual ~IOtaDownloadWatcher() = default;
    virtual void downloadStarting() = 0;
    virtual void downloadEnded() = 0;
};

// TX power in quarter dBm (ESP-IDF esp_wifi_get/set_max_tx_power units; the values of Arduino's wifi_power_t).
class IWifiTxPower {
public:
    virtual ~IWifiTxPower() = default;
    virtual bool read(int8_t& quarterDbm) = 0;
    virtual bool write(int8_t quarterDbm) = 0;
};

// The Arduino WIFI_POWER_* level (quarter dBm) for `dbm`: the highest level not above it, with dbm clamped to 2..21 (what ESP-IDF
// accepts). 0 for 0 (the feature is off).
int8_t otaTxPowerLevel(uint8_t dbm);
// "19.5", "11", "20.25": quarter dBm as dBm text. Returns `out`.
const char* otaTxPowerText(int8_t quarterDbm, char* out, size_t cap);

class OtaTxPowerGuard : public IOtaDownloadWatcher {
public:
    using LogFn = std::function<void(const char* line)>;
    // `dbm`: ProductProfile::ota_tx_power_dbm (0 = off). `log` gets one console line per change (may be null).
    OtaTxPowerGuard(IWifiTxPower& radio, uint8_t dbm, LogFn log);
    void downloadStarting() override;   // reads the current power, lowers it (never raises it); idempotent
    void downloadEnded() override;      // restores what was read; idempotent
    bool lowered() const { return lowered_; }
private:
    void say(const char* line);
    IWifiTxPower& radio_;
    int8_t target_;                     // quarter dBm; 0 = off
    LogFn log_;
    bool active_ = false, lowered_ = false;
    int8_t previous_ = 0;
};
