// esp-device-core minimal example: a toy "lamp". It shows what a product writes: its settings, its tools, its telemetry, its OTA policy, and the
// DeviceHooks that plug them into the runtime. WiFi, the setup portal, the gateway tunnel, MQTT, signed OTA, the console and the watchdog are the
// library's, and so are the device_logs tool (the console log ring) and the crash record (last_crash). Provision it over the USB console
// (`wifi`, `gateway`, `token`, `save`, `reboot`) or the setup AP.
#include <Arduino.h>
#include "edc/config_registry.h"
#include "edc/esp/device_runtime.h"
#include "edc/mcp_ota_tools.h"
#include "ota_keys.h"

#ifndef FIRMWARE_VERSION
#define FIRMWARE_VERSION "0.0.0"
#endif

// ---------------------------------------------------------------- 1. the product's settings
struct LampConfig : CoreConfig {
    uint16_t brightness = 50;                                  // percent
    std::unique_ptr<CoreConfig> clone() const override { return std::unique_ptr<CoreConfig>(new LampConfig(*this)); }
    void assignFrom(const CoreConfig& o) override { *this = static_cast<const LampConfig&>(o); }
    bool equals(const CoreConfig& o) const override { return coreEquals(o) && brightness == static_cast<const LampConfig&>(o).brightness; }
};
static LampConfig& L(CoreConfig& c) { return static_cast<LampConfig&>(c); }
static const LampConfig& L(const CoreConfig& c) { return static_cast<const LampConfig&>(c); }

static void registerLamp() {
    ProductProfile& p = deviceRegistry().profile();
    p.slug = "lamp";
    p.product = "lamp";                                         // "product" in the retained MQTT status (fleet discovery)
    p.board = FOTA_BOARD;                                       // "board" in it: the PlatformIO board id the OTA manifest is checked against
    p.portal_title = "Lamp setup";
    p.nvs_namespace = "lampcfg";
    p.ota_tx_power_dbm = 11;                                    // WiFi TX power during an OTA download (the default; 0 = leave it alone)
    SettingDef b;
    b.key = "brightness"; b.nvs_key = "bri"; b.type = SettingType::U16; b.def = "50"; b.min = 1; b.max = 100; b.hint = "a whole number 1..100";
    b.requires_reboot = false;
    b.remote_settable = false;                                  // opt in per setting; never for secrets or safety settings (add() refuses)
    b.get = [](const CoreConfig& c) { return std::to_string(L(c).brightness); };
    b.set = [](CoreConfig& c, const std::string& v) { L(c).brightness = (uint16_t)strtoul(v.c_str(), nullptr, 10); return true; };
    // a secret string setting would also set b.ref (the field by reference) so the log scrubber masks it without allocating
    deviceRegistry().add(b);
}

// ---------------------------------------------------------------- 2. the product's tool
static uint16_t gLevel = 0;
static std::vector<Prop> lampSetProps(void*) { return {propInt("percent", true, "Brightness in percent.", 0, 100)}; }
static void lampSetRun(void*, ToolCall& call) {
    gLevel = (uint16_t)call.args["percent"].as<int>();
    edcLog().printf("[lamp] level %u%%\n", (unsigned)gLevel);        // edcLog(), not Serial: the line is also kept for device_logs
    call.doc()["percent"] = gLevel;
    call.reply();
}

// ---------------------------------------------------------------- 3. the product's telemetry (the library decides WHEN to publish)
class LampTelemetry : public ITelemetrySource {
public:
    uint32_t latestSeq() const override { return (uint32_t)(millis() / 1000) + 1; }
    uint32_t sampleTimeMs(uint32_t seq) const override { return (seq - 1) * 1000u; }
    size_t format(uint32_t seq, std::optional<uint64_t> epochMs, const std::string& boot, char* out, size_t cap) const override {
        int n = epochMs ? snprintf(out, cap, "{\"t\":%llu,\"seq\":%u,\"boot\":\"%s\",\"level\":%u}", (unsigned long long)*epochMs, (unsigned)seq, boot.c_str(), (unsigned)gLevel)
                        : snprintf(out, cap, "{\"seq\":%u,\"boot\":\"%s\",\"level\":%u}", (unsigned)seq, boot.c_str(), (unsigned)gLevel);
        return n > 0 && (size_t)n < cap ? (size_t)n : 0;
    }
};

// ---------------------------------------------------------------- 4. the product's OTA policy (a lamp may always update)
static const char* const kHosts[] = {"fw.example.com"};
static const OtaProduct kOtaProduct = {"lamp", "fw.example.com", kExampleKeys, sizeof(kExampleKeys) / sizeof(kExampleKeys[0]), 180000};
class LampOtaPolicy : public fota::IDeviceHooks, public IOtaPolicy, public IOtaHost {
public:
    explicit LampOtaPolicy(DeviceRuntime*& rt) : rt_(rt) {}
    bool canUpdateNow(char* why, size_t cap) override { if (why && cap) why[0] = 0; return true; }
    fota::SelfTest selfTest() override {                       // confirm the new image once WiFi and the tunnel are up
        waiting_ = !rt_->wifiUp() ? "wifi" : !rt_->tunnel().isOpen() ? "tunnel" : "";
        return *waiting_ ? fota::SelfTest::pending : fota::SelfTest::pass;
    }
    const char* selfTestWaitingFor() const override { return waiting_; }
    void mqttHold(bool hold) override { rt_->mqtt().hold(hold); }
    bool wifiUp() override { return rt_->wifiUp(); }
private:
    DeviceRuntime*& rt_;
    const char* waiting_ = "";
};

// ---------------------------------------------------------------- wiring
static LampConfig gBoot, gWork, gPortalCfg;
static PreferencesKv gKv("lampcfg");
static RegistryConfigStore gStore(gKv);
static DeviceRuntime* gRt = nullptr;
static McpServer gMcp;
static OtaMcpTools gOtaTools(FIRMWARE_VERSION);
static LampTelemetry gTelemetry;
static LampOtaPolicy gPolicy(gRt);

class LampPlatform : public IPlatformInfo {
public:
    PlatformInfo get() override { PlatformInfo p; gRt->fillPlatform(p); p.build = std::string(FIRMWARE_VERSION) + " " + __DATE__ + " " + __TIME__; return p; }
};
static LampPlatform gPlatform;

static void build() {
    gMcp.setServerInfo("lamp", FIRMWARE_VERSION, "A toy lamp. lamp_set changes the brightness.");
    gMcp.addTool({"lamp_set", "Set the lamp", "Set the brightness in percent.", false, false, true, false, lampSetProps, lampSetRun, nullptr});
    gOtaTools.registerWith(gMcp);
    gRt->attachMcp(gMcp, &gPlatform, EDC_MIN_FREE_BLOCK);

    MqttRuntimeHooks mh;
    mh.telemetry = &gTelemetry;
    mh.bootId = []() { return std::string("00000001"); };
    mh.now32Ms = []() { return (uint32_t)millis(); };
    // The product's part of the retained status document. The runtime adds device_id, device_name, product, chip, board, rssi and config_hash
    // (docs/integration.md, "The retained status message"). Return 0 rather than a truncated document.
    mh.statusPayload = [](char* out, size_t cap) {
        const OtaService* ota = gRt->otaService();
        const OtaOverview ov = ota ? ota->overview() : OtaOverview();
        char avail[40];
        if (ov.available[0]) snprintf(avail, sizeof avail, "\"%s\"", ov.available); else snprintf(avail, sizeof avail, "null");
        const int n = snprintf(out, cap, "{\"fw\":\"%s\",\"level\":%u,\"fw_version\":\"%s\",\"uptime_s\":%u,\"wifi_rssi\":%d,"
                                         "\"ota\":{\"state\":\"%s\",\"last_result\":\"%s\",\"available\":%s}}",
                               FIRMWARE_VERSION, (unsigned)gLevel, FIRMWARE_VERSION, (unsigned)(millis() / 1000), gRt->wifiUp() ? (int)WiFi.RSSI() : 0,
                               ota ? ov.state : "unavailable", ov.last_result, avail);
        return n > 0 && (size_t)n < cap ? (size_t)n : (size_t)0;
    };
    gRt->mqtt().setHooks(mh);

    OtaRuntimeInit oi;
    oi.product = &kOtaProduct; oi.hostList = kHosts; oi.chip = FOTA_CHIP; oi.board = FOTA_BOARD; oi.version = FIRMWARE_VERSION;
    oi.hooks = &gPolicy; oi.host = &gPolicy; oi.policy = &gPolicy;
    gRt->beginOta(oi);
    gOtaTools.setApi(gRt->otaService());
}

void setup() {
    registerLamp();
    DeviceHooks h;
    h.build = build;
    h.statusLineMiddle = []() { return std::string(" level=") + std::to_string(gLevel); };
    h.consoleStatusLine = []() { return std::string("lamp: level=") + std::to_string(gLevel); };
    // button on GPIO 9 (the C3 DevKitM-1's BOOT button); the dev kits' on-board WS2812 is the status LED and the `identify` LED:
    // GPIO 8 on the ESP32-C3-DevKitM-1, GPIO 48 on the ESP32-S3-DevKitC-1 (v1.1 of that board moved it to GPIO 38)
#if CONFIG_IDF_TARGET_ESP32S3
    static const DeviceBoard kBoard{9, 48, 15000, LedKind::Ws2812};
#else
    static const DeviceBoard kBoard{9, 8, 15000, LedKind::Ws2812};
#endif
    static DeviceRuntime rt(FIRMWARE_VERSION, kBoard, gStore, gBoot, gWork, gPortalCfg, h);
    gRt = &rt;
    rt.setup();
}

void loop() { gRt->loop(); }
