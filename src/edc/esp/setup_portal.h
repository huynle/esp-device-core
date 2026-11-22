// The setup access point on the device: WPA2 AP (password = the setup PIN), captive DNS, the HTTP server on port 80 serving PortalLogic, and
// the WiFi scan that fills the network dropdown. ESP targets only.
#pragma once
#if defined(ARDUINO)
#include <DNSServer.h>
#include <string>
#include <vector>
#include "edc/esp/esp_glue.h"
#include "edc/portal.h"

class SetupPortal {
public:
    // `bootCfg`: the configuration the unit booted with (SSID prefix, PIN). `slug` names the AP: "<slug>-setup-<mac4>".
    SetupPortal(const CoreConfig& bootCfg, std::string apSsidPrefix, std::string mac4)
        : cfg_(bootCfg), ssid_(std::move(apSsidPrefix) + "-setup-" + std::move(mac4)), server_(80) {}
    void attach(PortalLogic* logic) { logic_ = logic; }
    bool running() const { return running_; }
    void start();                                          // idempotent
    void stop();
    // Serves one pass of the portal and the scan. Returns the delay (ms) after which the device must reboot, 0 for none.
    uint32_t service(uint64_t nowMs);
    const std::string& apSsid() const { return ssid_; }
    static bool pinValid(const std::string& p);
private:
    struct Conn {
        WiFiClient client;
        HttpRequestParser parser;
        uint64_t startMs = 0;
        bool active = false;
    };
    void scan(uint64_t now);
    const CoreConfig& cfg_;
    std::string ssid_;
    PortalLogic* logic_ = nullptr;
    DNSServer dns_;
    WiFiServer server_;
    Conn conns_[2];
    uint64_t nextScanMs_ = 0;
    bool running_ = false;
};
#endif
