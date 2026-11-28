// The generic half of the signed pull OTA (esp-fleet-ota): the scheduler/queue around the library's state machine, status and console
// formatting, and the manifest URL / config builder. What a product decides (when an update may start, what runs before it, what its
// self-test checks) comes in through IOtaPolicy / IOtaHost and its own fota::IDeviceHooks. Pure logic, no Arduino headers.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include "fleet_ota.h"
#include "fota_io.h"
#include "fota_result.h"
#include "fota_signature.h"
#include "edc/ota_api.h"
#include "edc/ota_settings.h"
#include "edc/ota_tx_power.h"

// ---- identity -----------------------------------------------------------------------------------------------------------
struct OtaProduct {
    const char* product = "";                      // manifest path segment: https://<host>/<product>/<chip>/<channel>/manifest.json
    const char* host = "";                         // the ONE host manifests and images may come from
    const fota::TrustedKey* keys = nullptr;        // trusted public keys (key_id + vault version)
    size_t key_count = 0;
    uint32_t self_test_deadline_ms = 180000;       // after an update reboot: confirm within this or roll back
};
std::string otaManifestUrl(const OtaProduct& p, const char* chip, const char* channel);   // "" for an unknown channel
// Library config for this device. `urlBuf` holds the manifest URL (must outlive the result). Auto-check stays OFF: OtaService runs the
// scheduler so MQTT can be closed first. An unknown channel or a too small buffer gives a config that can never fetch (empty URL).
fota::OtaConfig otaBuildConfig(const OtaProduct& p, const char* const* hostList, const char* chip, const char* channel, char* urlBuf, size_t urlCap);

// ---- what the service needs from the device ---------------------------------------------------------------------------
class IOtaHost {
public:
    virtual ~IOtaHost() = default;
    virtual void mqttHold(bool hold) = 0;     // true: close MQTT and keep it closed; false: allow it again
    virtual bool wifiUp() = 0;
};
// The product's say: may an update start now (a reason code if not), and what does the unconfirmed image still wait for.
class IOtaPolicy {
public:
    virtual ~IOtaPolicy() = default;
    virtual bool canUpdateNow(char* why, size_t cap) = 0;
    virtual const char* selfTestWaitingFor() const = 0;   // "" when nothing; e.g. "wifi", "tunnel", "supply_link", "forced_fail"
};

// ---- engine ------------------------------------------------------------------------------------------------------------
class IOtaEngine {
public:
    virtual ~IOtaEngine() = default;
    virtual void begin() = 0;
    virtual void loop() = 0;
    virtual fota::Reason check() = 0;
    virtual fota::Reason update(const char* version, bool force) = 0;   // force: FleetOta::update(version, true)
    virtual fota::OtaStatus status() const = 0;
    virtual fota::State currentState() const = 0;
};

class FleetOtaEngine : public IOtaEngine {
public:
    explicit FleetOtaEngine(fota::FleetOta& ota);
    void begin() override { ota_.begin(); }
    void loop() override { ota_.loop(); }
    fota::Reason check() override { return ota_.check(); }
    fota::Reason update(const char* v, bool force) override { return ota_.update(v, force); }
    fota::OtaStatus status() const override { return ota_.status(); }
    fota::State currentState() const override { return ota_.state(); }
private:
    fota::FleetOta& ota_;
};

// ---- service -----------------------------------------------------------------------------------------------------------
class OtaService : public IOtaApi {
public:
    OtaService(IOtaEngine& eng, IOtaHost& host, IOtaPolicy& policy, const char* channel);
    void begin(uint64_t nowMs);
    void tick(uint64_t nowMs);                 // from the main loop, often
    OtaCallResult check(bool force = false) override;
    OtaCallResult update(const char* version, bool force = false) override;   // queues; the download starts in tick()
    void setAuto(OtaAutoMode m, uint32_t intervalHours);
    // An update is queued, its download / verify / reboot runs, or the new image still waits for its self-test (config_set refuses then).
    bool busy() const;
    OtaAutoMode autoMode() const { return mode_; }
    uint32_t autoIntervalHours() const { return hours_; }
    // Who answers ota_status: the station WiFi MAC (formatMac, the retained status's device_id; "" when unknown) and the device name.
    // Reported first in statusJson so a fleet tool can check it talks to the device it means before it installs anything. Copied,
    // bounded (17 / 32 chars); characters that would need JSON escaping are dropped.
    void setIdentity(const char* deviceId, const char* deviceName);
    size_t statusJson(char* out, size_t cap) const override;
    OtaOverview overview() const override;
    const char* lastUpdateReason() const { return lastReason_; }
    // Told when the download window opens (before the engine's update() call) and closes without a reboot (failure, timeout, refusal).
    // Optional; e.g. OtaTxPowerGuard.
    void setDownloadWatcher(IOtaDownloadWatcher* w) { watcher_ = w; }
private:
    void startUpdate(const char* version, bool force);
    void autoStep();
    void endHold();
    IOtaEngine& eng_;
    IOtaHost& host_;
    IOtaPolicy& policy_;
    char channel_[8] = {0};
    char deviceId_[18] = {0};
    char deviceName_[33] = {0};
    OtaAutoMode mode_ = OtaAutoMode::Off;
    uint32_t hours_ = OTA_INTERVAL_H_DEFAULT;
    uint64_t nextAuto_ = 0, now_ = 0;
    bool queued_ = false, held_ = false, queuedForce_ = false;
    char queuedVersion_[34] = {0};
    const char* lastReason_ = "none";
    IOtaDownloadWatcher* watcher_ = nullptr;
};

// `ota status|check [force]|update <version> [force]` as one JSON line.
size_t otaConsoleCommand(OtaService* svc, const char* sub, const char* arg, char* out, size_t cap, bool force = false);
size_t otaStatusSuffix(const fota::OtaStatus& s, char* out, size_t cap);
