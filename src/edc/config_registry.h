// The settings registry: every setting a device has (the core ones this library owns, and the ones a product adds) is declared once,
// with its type, default, validation, secrecy, reboot need and whether a REMOTE caller may change it. The console, the setup portal,
// the NVS mapping and masking are driven from these declarations.
//
// Safety rule: remote_settable is false unless a product opts in, and it can NEVER be true for a secret or a safety-relevant setting:
// ConfigRegistry::add() refuses such a declaration and applyRemote() re-checks at the moment of use. No Arduino headers.
#pragma once
#include <ArduinoJson.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "edc/device_config.h"

enum class SettingType : uint8_t { Str, Bool, U8, U16, U32 };   // also the NVS storage type

struct SettingDef {
    const char* key = "";                  // console / status key, [a-z0-9_]
    const char* nvs_key = "";              // key in the NVS namespace, 1..15 chars, byte-compatible with what is already stored
    SettingType type = SettingType::Str;
    const char* def = "";                  // default as text: Str as is, Bool "1"/"0", numbers in decimal (a fresh config must equal it)
    bool secret = false;                   // masked everywhere, redacted in console logs
    bool requires_reboot = true;           // a change only takes effect after a reboot
    bool remote_settable = false;          // may a remote caller change it? DEFAULT FALSE; never with secret or safety
    bool safety = false;                   // safety-relevant (limits, outputs): never remote_settable
    const char* hint = "";                 // console: "error: <key> must be <hint>" for an unparsable value
    uint32_t max = 0xFFFFFFFFu;            // inclusive upper bound for U8 / U16 / U32 (also capped by the type)
    uint32_t min = 0;                      // inclusive lower bound for numbers
    // typed access to the field, in canonical text form (Bool "1"/"0", numbers decimal, Str raw)
    std::string (*get)(const CoreConfig&) = nullptr;
    bool (*set)(CoreConfig&, const std::string&) = nullptr;          // false: the config rejects the text
    // Optional, Str only: the field itself, by reference. The log scrubber (edc/log_ring.h) uses it to mask a secret without allocating;
    // a secret without it is read through `get` (one allocation per log line and config).
    const std::string* (*ref)(const CoreConfig&) = nullptr;
    void (*validate)(const CoreConfig&, std::vector<std::string>& errors) = nullptr;   // append "<key>: <why>" (never the value)
    std::string (*show)(const CoreConfig&) = nullptr;                // text for the console `show`; null: the raw value (masked for secrets)
    void (*json)(const CoreConfig&, JsonObject out) = nullptr;       // fields for the portal /status; null: "<key>": value (masked for secrets)
    bool core = false;                     // set by the library for its own keys
    bool tail = false;                     // core keys listed after the product keys (OTA settings, setup PIN)
    bool console_settable = true;          // the console `set` accepts it (not the setup PIN)
    // (since 0.7.0) Str only, optional: the values a REMOTE caller may set, '|'-separated (e.g. "stable|beta"); applyRemote() refuses any
    // other value. The console and the portal are not limited by it (a bench build's console may still select `dev`). Empty: any value
    // the validators accept. Shown as `choices` by config_get.
    const char* remote_choices = "";
};

// A product extends the setup portal. Optional.
class IPortalExtension {
public:
    virtual ~IPortalExtension() = default;
    virtual std::string renderFields(const CoreConfig& c) const = 0;                    // HTML fieldset(s) inserted before the submit button
    virtual void applyForm(const std::map<std::string, std::string>& form, CoreConfig& c, std::vector<std::string>& errors) const = 0;
};

// Context handed to a product console command.
struct ConsoleCommandCtx {
    const std::vector<std::string>& words;    // words[0] is the command (lower-cased), the rest are its arguments
    // Applies `mutate` to a copy, validates, and keeps it only if every field in `touched` is clean. Returns `okMessage` or the errors.
    std::function<std::string(const std::function<void(CoreConfig&)>& mutate, const std::vector<const char*>& touched, const std::string& okMessage)> change;
    std::function<std::string(const char* usage)> usage;
};
struct ConsoleCommandDef {
    const char* name;                         // lower-case word
    const char* help;                         // full help line(s) incl. leading spaces and trailing newline, shown after `name`
    std::string (*run)(const ConsoleCommandCtx&);
};

struct ProductProfile {
    std::string slug = "device";             // default device name "<slug>-<mac4>", default MQTT prefix "<slug>/<device name>"
    std::string product;                     // "product" in the MQTT status (fleet discovery); empty: the slug. <= 32 chars, [a-z0-9._-]
    std::string board;                       // "board" in the MQTT status, e.g. the PlatformIO board id; empty: "" is published. <= 48 chars
    std::string portal_title = "Device setup";
    std::string nvs_namespace = "devcfg";
    const IPortalExtension* portal = nullptr;
    std::vector<ConsoleCommandDef> commands;
    std::string ota_update_note = "the device may refuse, e.g. while busy";   // console help: what `ota update` may be refused for
    // Build-time opt-in for the `dev` OTA channel (bench / development builds). false (production): `dev` is refused by the console and
    // validation, and a stored "dev" falls back to stable at boot with a console warning. Set it in code, never from a setting.
    bool allow_dev_channel = false;
    // WiFi TX power (dBm) while a pull OTA download / verify runs; the previous power is restored afterwards. Lower current peaks on a weak
    // supply (a mitigation, not a fix for one). Mapped to the highest Arduino WIFI_POWER_* level not above it, 2..21; never raises it. 0 = off.
    uint8_t ota_tx_power_dbm = 11;
};

class ConfigRegistry {
public:
    ConfigRegistry();                         // registers the core settings

    // Registers a product setting. Refused (false, `why` set, nothing registered) for: an empty or malformed key, a duplicate key, an
    // empty / over-long (> 15) / duplicate NVS key, missing get/set, a default that does not parse for the type, and remote_settable on a
    // secret or safety setting.
    bool add(const SettingDef& d, std::string* why = nullptr);
    const SettingDef* find(const std::string& key) const;
    const std::vector<SettingDef>& all() const { return defs_; }          // display order: core head, product keys, core tail
    bool isSecret(const std::string& key) const;
    bool isRemoteSettable(const std::string& key) const;                 // false for unknown keys
    // The one place the remote rule lives: declared remote_settable AND neither secret nor safety-relevant.
    static bool remoteAllowed(const SettingDef& d) { return d.remote_settable && !d.secret && !d.safety; }
    bool parse(const SettingDef& d, const std::string& text, std::string& canonical) const;   // type + range check -> canonical text

    // The ONLY way a remote caller changes a setting. Refuses unknown keys, anything not declared remote_settable (checked again here,
    // whatever add() accepted), unparsable or out-of-range values and values the validators reject; the config is untouched on refusal.
    bool applyRemote(CoreConfig& c, const std::string& key, const std::string& value, std::string& err) const;

    ProductProfile& profile() { return profile_; }
    const ProductProfile& profile() const { return profile_; }
    void resetProduct();                      // drops the product settings and the profile (tests, re-registration)

private:
    void rebuildOrder();
    std::vector<SettingDef> defs_;
    ProductProfile profile_;
};

ConfigRegistry& deviceRegistry();             // the process-wide registry (a device has exactly one product)
