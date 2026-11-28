// USB console command parser . Pure logic, no Arduino headers.
// The console is the ONLY place that can reveal the setup PIN. Secrets typed here are never echoed.
#pragma once
#include <cstdint>
#include <string>
#include <vector>
#include <memory>
#include "edc/config_registry.h"
#include "edc/device_config.h"

class IConsoleHost {
public:
    virtual ~IConsoleHost() = default;
    virtual std::string statusText() = 0;        // one-screen runtime status (must not contain secrets)
    virtual void requestReboot() = 0;
    virtual void requestPortal() = 0;
    virtual void requestFactoryReset() = 0;      // host does: verified OFF, erase config, reboot
    // `ota status|check|update <version>`: returns the JSON line to print. Hosts without OTA keep the default.
    virtual std::string otaCommand(const std::string& sub, const std::string& arg) { (void)sub; (void)arg; return "error: ota not available"; }
    // `ota check force` / `ota update <version> force`: the console always calls this one. The default serves plain commands through
    // the two-argument form (hosts written before the flag) and refuses force.
    virtual std::string otaCommand(const std::string& sub, const std::string& arg, bool force) {
        if (force) return "error: this firmware does not support 'force'";
        return otaCommand(sub, arg);
    }
    // `identify [seconds]` (hasSeconds false: no argument). Hosts without an LED service keep the default.
    virtual std::string identifyCommand(bool hasSeconds, int64_t seconds) { (void)hasSeconds; (void)seconds; return "error: identify not available"; }
    // `provision {json}` (since 0.6.0): the device id the reply names (formatMac of the WiFi MAC; "" if unknown), and the product's
    // reason to refuse provisioning right now ("" = allowed; e.g. "output_on"). Defaults: no id, always allowed.
    virtual std::string deviceId() { return ""; }
    virtual std::string provisionRefusal() { return ""; }
};

constexpr size_t CONSOLE_MAX_LINE = 256;
// A `provision {json}` line carries every site setting incl. secrets at once (docs/integration.md "Provisioning over USB"): it may be
// up to this long. The line buffer allows it only for lines that start with "provision"; every other line stays at 256.
constexpr size_t CONSOLE_MAX_PROVISION_LINE = 1024;
constexpr int PROVISION_VERSION = 1;

// Accumulates serial bytes into lines. Overlong lines are flagged and dropped.
class LineBuffer {
public:
    enum class Result { None, Line, Overflow };
    Result feed(char c);                         // returns Line/Overflow when a terminator arrives
    const std::string& line() const { return line_; }
private:
    std::string line_;
    bool overflow_ = false;
    bool done_ = false;
};

class Console {
public:
    // `working` is the editable copy; `store` receives it on `save`.
    Console(CoreConfig& working, IConfigStore& store, IConsoleHost& host);
    // Executes one line, returns the text to print (without trailing newline; may be empty).
    std::string handle(const std::string& line);
    bool dirty() const;
    // (since 0.7.0) A remote change (config_set) was saved behind the console's back: take the value of every `changed` setting from `saved`
    // into the working copy AND the console's idea of what is saved, so a later `save` keeps it and `dirty()` still means "console edits".
    // An unsaved console edit of the same key is replaced (the saved remote value wins); other unsaved edits stay.
    void adoptSaved(const CoreConfig& saved, const std::vector<const SettingDef*>& changed);
    // The line with secret arguments replaced by "***" - the only form allowed in logs/history.
    static std::string redactForLog(const std::string& line);

private:
    std::string provision(const std::string& payload);
    CoreConfig& working_;
    std::unique_ptr<CoreConfig> saved_;
    IConfigStore& store_;
    IConsoleHost& host_;
};
