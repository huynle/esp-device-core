// Signed pull OTA on the device: builds the esp-fleet-ota stack (NVS store, partition writer, mbedTLS verifier, TLS download client) in
// static storage and puts the generic OtaService on top. The product supplies its identity, its device hooks (when an update may start,
// what runs before it, what the self-test checks) and the host view (MQTT hold, WiFi). Also the LAN push OTA (ArduinoOTA) with its password.
// ESP targets only.
#pragma once
#if defined(ARDUINO)
#include <functional>
#include "edc/esp/esp_glue.h"
#include "edc/ota_service.h"
#include "esp_fleet_ota.h"

struct OtaRuntimeInit {
    const OtaProduct* product = nullptr;           // identity: product name, host, trusted keys, self-test deadline
    const char* const* hostList = nullptr;         // {product->host}: must outlive the runtime
    const char* chip = nullptr;                    // FOTA_CHIP
    const char* board = nullptr;                   // FOTA_BOARD (the PlatformIO board id)
    const char* version = nullptr;                 // the running firmware version: valid semver, equal to the manifest version
    const CoreConfig* cfg = nullptr;               // ota_channel / ota_auto / ota_interval_h
    fota::IDeviceHooks* hooks = nullptr;           // the product's canUpdateNow / onBeforeUpdate / selfTest
    IOtaHost* host = nullptr;
    IOtaPolicy* policy = nullptr;
};

class OtaRuntime {
public:
    // Builds everything; call once, after the product's hardware is initialised (begin() enters pending_verify after an update reboot).
    // Static storage on purpose: the stack is ~1 KB plus the download's TLS client and must not fragment the heap.
    void begin(const OtaRuntimeInit& init, uint64_t nowMs);
    OtaService* service() { return service_; }
    const fota::OtaStatus status() const { return fleet_->ota().status(); }
    void tick(uint64_t nowMs) { if (service_) service_->tick(nowMs); }
private:
    alignas(fota::EspFleetOta) uint8_t fleetMem_[sizeof(fota::EspFleetOta)];
    alignas(FleetOtaEngine) uint8_t engineMem_[sizeof(FleetOtaEngine)];
    alignas(OtaService) uint8_t serviceMem_[sizeof(OtaService)];
    // the radio's TX power, lowered during the download (ProductProfile::ota_tx_power_dbm)
    class EspTxPower : public IWifiTxPower {
    public:
        bool read(int8_t& q) override;
        bool write(int8_t q) override;
    };
    EspTxPower radio_;
    alignas(OtaTxPowerGuard) uint8_t guardMem_[sizeof(OtaTxPowerGuard)];
    char manifestUrl_[128];                        // the library keeps a pointer to it
    fota::DeviceIdentity identity_{};
    fota::EspFleetOta* fleet_ = nullptr;
    OtaService* service_ = nullptr;
};

// LAN push OTA (ArduinoOTA), only when an ota_password is configured. Call every loop pass with `online`.
class LanOta {
public:
    void service(const CoreConfig& cfg, bool online, const std::function<void()>& onStart);
private:
    bool started_ = false;
};
#endif
