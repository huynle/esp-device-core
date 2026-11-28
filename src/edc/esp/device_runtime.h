// The device runtime: the whole generic part of a firmware's setup() and loop(). It loads the configuration, decides the boot mode (setup AP
// or normal), joins WiFi, serves the setup portal, keeps the gateway tunnel and MQTT up, runs the signed pull OTA and the LAN push OTA, reads the
// USB console and the button, drives the LED and prints the 5 s status line. A product only supplies its pieces (DeviceHooks) and builds its
// own objects in the `build` hook: its MCP server, telemetry source and OTA identity. ESP targets only.
#pragma once
#if defined(ARDUINO)
#include <functional>
#include <memory>
#include <string>
#include "edc/config_tools.h"
#include "edc/console.h"
#include "edc/device_status.h"
#include "edc/esp/esp_glue.h"
#include "edc/esp/mqtt_runtime.h"
#include "edc/esp/ota_runtime.h"
#include "edc/esp/setup_portal.h"
#include "edc/esp/tunnel_client.h"
#include "edc/heap_watch.h"
#include "edc/identify.h"
#include "edc/mcp_server.h"
#include "edc/mode_logic.h"
#include "edc/portal.h"

struct DeviceHooks {
    std::function<void()> boardInit;                         // before the configuration is loaded: UARTs, pins
    std::function<void()> build;                             // after: construct the product (it needs the config) and attach it to the runtime
    std::function<void(uint64_t nowMs)> tick;                // every loop pass, first: the product's own periodic work
    std::function<bool()> faulted;                           // LED: the product is in a fault state
    std::function<void()> beforeFactoryReset;                // e.g. a verified OFF of an output
    std::function<void()> beforeLanOta;                      // never leave an output on across a firmware update
    std::function<std::string()> statusLineMiddle;           // 5 s line, between "tunnel=" and "heap=": " link=1 out=0 ..." (leading space)
    std::function<std::string()> consoleStatusLine;          // `status` line of the product, e.g. "psu: link=ok output=off ..."; heap numbers follow
    std::function<std::string()> provisionRefusal;           // (0.6.0) `provision`: "" = allowed, else a short reason (e.g. "output_on")
};

struct DeviceBoard {
    int buttonPin = -1;                                      // active low; hold 5 s: setup AP, 15 s: factory reset
    int ledPin = -1;                                         // the status / identify LED; -1 = none
    uint32_t watchdogMs = 15000;
    LedKind ledKind = LedKind::ActiveHigh;                   // (since 0.5.0) ActiveHigh | ActiveLow | Ws2812 (RGB, rgbLedWrite)
};

class DeviceRuntime : public IConsoleHost {
public:
    // `boot`: the configuration the unit booted with (drives mode decisions); `work`: the console's editing copy; `portal`: the portal's live
    // copy. All three are default-constructed instances of the product's config type and stay alive for the whole run.
    DeviceRuntime(const char* fwVersion, const DeviceBoard& board, IConfigStore& store, CoreConfig& boot, CoreConfig& work, CoreConfig& portal,
                  const DeviceHooks& hooks);
    // `seedFirstBoot`: development builds fill a first-boot configuration (secrets.h); null in production.
    void setup(const std::function<void(CoreConfig&)>& seedFirstBoot);
    void setup();
    void loop();

    // ---- for the product's build hook ----
    // The product's MCP server: the runtime serves it over the tunnel, sets its instance name, platform values and the low-memory guard.
    void attachMcp(McpServer& mcp, IPlatformInfo* platform, size_t minFreeBlock);
    void beginOta(const OtaRuntimeInit& init);               // `cfg` is filled in with the boot config when null
    TunnelClient& tunnel() { return tunnel_; }
    MqttRuntime& mqtt() { return mqtt_; }
    HeapWatch& heap() { return heap_; }
    OtaRuntime& ota() { return ota_; }
    OtaService* otaService() { return ota_.service(); }
    SerialSink& serial() { return sink_; }
    const CoreConfig& bootConfig() const { return boot_; }
    bool apRunning() const { return portal_ && portal_->running(); }
    const char* modeName() const { return modeName_; }
    bool wifiUp() const { return WiFi.status() == WL_CONNECTED; }
    // fills the generic part of PlatformInfo (heap, WiFi, MAC, chip, tunnel, MQTT, reset reason, config hash) for a device-info tool
    void fillPlatform(PlatformInfo& p);

    // ---- IConsoleHost ----
    std::string statusText() override;
    void requestReboot() override { rebootAtMs_ = nowMs() + 300; }
    void requestPortal() override { portalRequest_ = true; }
    void requestFactoryReset() override { factoryReset_ = true; }
    std::string otaCommand(const std::string& sub, const std::string& arg) override { return otaCommand(sub, arg, false); }
    std::string otaCommand(const std::string& sub, const std::string& arg, bool force) override;
    std::string identifyCommand(bool hasSeconds, int64_t seconds) override { return identifyConsoleCommand(identify_, hasSeconds, seconds); }
    std::string deviceId() override;
    std::string provisionRefusal() override { return hooks_.provisionRefusal ? hooks_.provisionRefusal() : std::string(); }

private:
    uint64_t nowMs() const { return (uint64_t)(esp_timer_get_time() / 1000); }
    void doFactoryReset();
    void attachConfigTools(McpServer& mcp);
    void serviceConsole();
    // the board's LED: digitalWrite for a single-colour LED, rgbLedWrite (RMT) for a WS2812
    class BoardLed : public ILedDriver {
    public:
        BoardLed(int pin, LedKind kind) : pin_(pin), kind_(kind) {}
        void write(LedColor c) override;
    private:
        int pin_;
        LedKind kind_;
    };

    const char* fwVersion_;
    DeviceBoard board_;
    IConfigStore& store_;
    CoreConfig& boot_;
    CoreConfig& work_;
    CoreConfig& portalCfg_;
    DeviceHooks hooks_;
    IdentifyService identify_;                               // the `identify` tool and console command
    BoardLed led_;
    LedWriter ledWriter_;

    SerialSink sink_;
    LineBuffer line_;
    HeapWatch heap_;
    ModeState modeState_;
    ButtonMonitor button_;
    TunnelClient tunnel_;
    MqttRuntime mqtt_;
    OtaRuntime ota_;
    LanOta lanOta_;
    std::unique_ptr<TunnelSession> session_;
    std::unique_ptr<PortalLogic> portalLogic_;
    std::unique_ptr<SetupPortal> portal_;
    std::unique_ptr<Console> console_;
    ConfigTools configTools_;                                // config_get / config_set (D25): store + the boot (running) configuration

    bool portalRequest_ = false, factoryReset_ = false;
    uint64_t rebootAtMs_ = 0, lastStatusMs_ = 0;
    bool staStarted_ = false, timeStarted_ = false, mdnsStarted_ = false;
    const char* modeName_ = "provisioning";
    std::string slug_;
};
#endif
