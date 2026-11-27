// Runtime device configuration: the core settings every device has (WiFi, gateway tunnel, MQTT, OTA, setup PIN) plus a hook for a
// product's own settings. Everything that is a "setting" is declared once in the ConfigRegistry (config_registry.h); the console, the
// setup portal, masking, validation and the key/value (NVS) mapping are driven from those declarations. No Arduino headers.
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include "edc/ota_settings.h"

enum class GatewayAuth : uint8_t {
    TunnelToken = 0,
    EnrollCode = 1,   // reserved for a later enrollment phase; rejected by validate()
};

// The core settings. A product derives from it to add its own fields (and registers them with the registry, see config_registry.h),
// overriding the three virtuals so a copy, an assignment and a comparison keep the product part.
struct CoreConfig {
    std::string device_name;
    std::string wifi_ssid;
    std::string wifi_pass;
    std::string gateway_host;
    uint16_t gateway_port = 443;
    GatewayAuth gateway_auth = GatewayAuth::TunnelToken;
    std::string tunnel_token;
    bool mqtt_enabled = false;
    std::string mqtt_host;
    uint16_t mqtt_port = 8883;    // TLS port
    bool mqtt_tls = true;         // TLS with the CA bundle + host name check; plain TCP only when switched off explicitly
    std::string mqtt_user;
    std::string mqtt_pass;
    std::string mqtt_prefix;      // empty => "<slug>/<device_name>"
    std::string ota_password;     // LAN push OTA (ArduinoOTA); empty => disabled
    // Signed pull OTA (esp-fleet-ota). Auto-check is OFF by default.
    std::string ota_auto = OTA_DEFAULT_AUTO;          // off | check (only records availability) | install (installs when the device allows)
    uint32_t ota_interval_h = OTA_INTERVAL_H_DEFAULT; // 1..8760
    std::string ota_channel = OTA_DEFAULT_CHANNEL;    // stable | beta | dev (dev only when the product opts in: ProductProfile::allow_dev_channel)
    std::string setup_pin;        // 8 digits

    virtual ~CoreConfig() = default;
    virtual std::unique_ptr<CoreConfig> clone() const { return std::unique_ptr<CoreConfig>(new CoreConfig(*this)); }
    virtual void assignFrom(const CoreConfig& o) { *this = o; }
    virtual bool equals(const CoreConfig& o) const { return coreEquals(o); }
    bool coreEquals(const CoreConfig& o) const;
    bool operator==(const CoreConfig& o) const { return equals(o); }
    bool operator!=(const CoreConfig& o) const { return !equals(o); }
};

constexpr uint16_t MQTT_TLS_PORT = 8883;
bool mqttDefaultTls(uint16_t port);                                   // 8883 -> true
bool mqttTlsFromStored(bool hasKey, bool stored, uint16_t port);      // upgrade rule for flash written before the TLS flag existed: no key => tls iff port == 8883

class IConfigStore {
public:
    virtual ~IConfigStore() = default;
    virtual bool load(CoreConfig& out) = 0;          // false: nothing (valid) stored
    virtual bool save(const CoreConfig& cfg) = 0;
    virtual void erase() = 0;
};

// In-memory store for tests. `Config` is the product's config type.
template <class Config>
class MemConfigStoreT : public IConfigStore {
public:
    bool load(CoreConfig& out) override { if (!present) return false; out.assignFrom(data); return true; }
    bool save(const CoreConfig& cfg) override {
        if (failSave) return false;
        data.assignFrom(cfg);
        present = true;
        saves++;
        return true;
    }
    void erase() override { present = false; data = Config(); erases++; }
    bool present = false;
    bool failSave = false;
    Config data;
    int saves = 0, erases = 0;
};

// Setup PIN: 8 decimal digits derived from a hardware-RNG word.
std::string setupPinFromRandom(uint32_t r);
// A fresh core config: device name "<slug>-<mac4>" (slug from the registry's profile), defaults for everything else, the given PIN.
// A product derives its own makeDefaultConfig() from this.
void initCoreDefaults(CoreConfig& c, const std::string& mac4, const std::string& setupPin);
std::string effectiveMqttPrefix(const CoreConfig& c);

// Normalises (trim/lowercase hosts and name) then checks every non-empty field, core settings first and then each registered product
// setting's validator. Returns human readable errors, each prefixed "<field>: ". Empty list = syntactically valid.
std::vector<std::string> validate(CoreConfig& c);
// Boot: a stored ota_channel this build may not select (e.g. "dev" on a production build) becomes stable, so the unit still boots
// normally. Returns the warning to print, "" when nothing changed. Does not write the store.
std::string otaChannelBootFallback(CoreConfig& c);
// Fields a unit still needs before it can leave setup mode.
std::vector<std::string> missingRequired(const CoreConfig& c);
// validate() clean AND nothing missing. Works on a copy; does not modify `c`.
bool isComplete(const CoreConfig& c);

// Strict plain decimal (digits and at most one '.') -> hundredths, rounded. false if malformed/huge.
bool parseHundredths(const std::string& s, uint32_t& out);
bool isValidHost(const std::string& h);           // lowercase hostname or dotted IPv4
bool isValidDeviceName(const std::string& n);

// ---- renderers: secrets are NEVER included, only "set"/"unset" ----
const char* maskSecret(const std::string& s);
std::string cleanText(const std::string& s);       // control characters -> '?'
std::string renderShow(const CoreConfig& c);                              // console `show`
std::string configStatusJson(const CoreConfig& c, const char* fwVersion);  // portal /status
