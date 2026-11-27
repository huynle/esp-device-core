// Platform values the core cannot know (heap, reset reason, WiFi/tunnel state, gateway host). The firmware glue
// implements IPlatformInfo; tests inject a fake. The struct deliberately has NO secret-bearing field (no tunnel token,
// WiFi/MQTT/OTA password, setup PIN): a device-info tool can only ever expose what is declared here. No Arduino headers.
#pragma once
#include <cstdint>
#include <string>

// MQTT state for a device-info tool (no credentials, no host, no topics: only counters, flags and a short reason).
struct MqttStats {
    bool enabled = false, tls = false, connected = false;
    uint32_t reconnects = 0, published = 0, dropped = 0;
    uint32_t sheds = 0;              // times a running session was dropped for low memory
    std::string last_error;          // short reason of the last failure, empty if none
};

struct PlatformInfo {
    std::string device_name;
    uint8_t wifi_mac[6] = {0, 0, 0, 0, 0, 0};   // station WiFi MAC, octet 0 first: the device id (formatMac in device_status.h)
    bool wifi_mac_valid = false;                 // false: the platform could not read it
    std::string chip;                // e.g. "esp32c3" (CONFIG_IDF_TARGET)
    std::string config_hash;         // configHash() of the running configuration (non-secret settings only)
    std::string build;               // e.g. "0.2.0 Nov 14 2026 12:00:00"
    std::string reset_reason;        // from the platform, e.g. "power-on", "task-watchdog"
    std::string last_crash = "null";   // what the previous boot died of: crashReportJson() (edc/crash_record.h), "null" when it did not crash
    std::string last_crash_summary = "null";  // the same, short (crashReportSummaryJson): the last_crash key of the retained MQTT status
    uint32_t heap_free = 0, heap_min_free = 0;
    uint32_t heap_min_largest_block = 0;   // smallest largest-free-block seen since boot (HeapWatch)
    uint32_t heap_largest_block = 0;   // largest single allocation that would succeed right now (fragmentation!)
    bool wifi_connected = false;
    int wifi_rssi = 0;
    std::string wifi_ip;
    std::string wifi_ssid;           // the SSID is not a secret; the password is not representable here
    bool tunnel_up = false;
    uint32_t tunnel_reconnects = 0;
    int tunnel_last_close_code = 0;  // 0: none yet
    std::string gateway_host;
    bool mqtt_enabled = false;
    MqttStats mqtt;
};

class IPlatformInfo {
public:
    virtual ~IPlatformInfo() = default;
    virtual PlatformInfo get() = 0;
};
