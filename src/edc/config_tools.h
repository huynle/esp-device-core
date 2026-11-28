// config_get / config_set (D25): read every setting, and change the remote-settable ones, over MCP. Registered by the runtime for every
// product (DeviceRuntime::attachMcp). Pure logic, host-tested, no Arduino headers.
//
// config_get (read-only): every setting of the registry, in registry order, with its declaration and its value in the RUNNING
// configuration (the one this boot uses; its hash is the retained status's config_hash). A secret's value is only "set" / "unset". The
// saved configuration (what the next boot will use) is read from the store: `saved_config_hash`, `restart_pending` and, per setting whose
// saved value differs, `pending`. Streamed one setting at a time; a string value is cut at CONFIG_GET_VALUE_MAX bytes ("truncated": true).
//
// config_set {changes:{key:value}, expect_config_hash}: all or nothing. Starts from the SAVED configuration, refuses when its hash is not
// expect_config_hash (code config_changed: no lost update), changes every key through ConfigRegistry::applyRemote (the only remote write
// path: refuses secrets, safety settings and anything not remote_settable), validates the whole result and saves it in one write. Settings
// declared requires_reboot = false are also applied to the running configuration (`applied`); the others are listed in `restart_required`.
// It never reboots. Codes: saved, unchanged, invalid, config_changed, busy, bad_request, store_failed. No reply carries a value of a secret.
#pragma once
#include <cstddef>
#include <functional>
#include <string>
#include <vector>
#include "edc/config_registry.h"
#include "edc/mcp_server.h"

constexpr size_t CONFIG_GET_VALUE_MAX = 256;    // bytes of a string value in config_get (longer: cut, "truncated": true)
constexpr size_t CONFIG_SET_MAX_CHANGES = 16;   // keys per config_set
constexpr size_t CONFIG_KEY_MAX = 32;           // bytes of a key in config_set (an unknown key is named in `errors`, so it is bounded)

struct ConfigToolsHooks {
    // A reason code while a change must not happen (e.g. "ota_in_progress"): config_set answers busy. Null or "": free.
    std::function<const char*()> busy;
    // After the running configuration took the settings that need no reboot (registry order), e.g. OtaService::setAuto.
    std::function<void(const std::vector<const SettingDef*>& applied)> appliedLive;
    // After a successful save: the saved configuration and every changed setting (registry order), e.g. for the console's copy.
    std::function<void(const CoreConfig& saved, const std::vector<const SettingDef*>& changed)> saved;
};

class ConfigTools {
public:
    // `store` is where the configuration is saved (NVS on the device); `running` is the boot configuration. Both must outlive the server.
    ConfigTools(IConfigStore& store, CoreConfig& running) : store_(store), running_(running) {}
    void setDeviceId(const std::string& id) { deviceId_ = id; }   // formatMac of the WiFi MAC, "" when unknown (same as ota_status)
    void setHooks(const ConfigToolsHooks& h) { hooks_ = h; }
    // Registers config_get and config_set, in this order. False when either name is taken.
    bool registerWith(McpServer& server);

private:
    static void runGet(void* self, ToolCall& call);
    static void runSet(void* self, ToolCall& call);
    static std::vector<Prop> setProps(void*);
    std::unique_ptr<CoreConfig> loadSaved();          // the stored configuration with the boot fallbacks applied; null when none
    IConfigStore& store_;
    CoreConfig& running_;
    std::string deviceId_;
    ConfigToolsHooks hooks_;
};
