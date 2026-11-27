// Device-side glue of esp-device-core: everything that touches Arduino / ESP-IDF. Compiled only for ESP targets (ARDUINO defined); the
// decisions behind it are the pure classes in edc/ and are host-tested. Include this header only from firmware code.
#pragma once
#if defined(ARDUINO)
#include <Arduino.h>
#include <Preferences.h>
#include <NetworkClientSecure.h>
#include <WiFi.h>
#include <esp_mac.h>
#include <esp_random.h>
#include <esp_task_wdt.h>
#include <esp_timer.h>
#include <functional>
#include <string>
#include "edc/config_store.h"
#include "edc/console_out.h"
#include "edc/crash_record.h"
#include "edc/log_ring.h"
#include "edc/device_config.h"
#include "edc/edc_config.h"
#include "edc/platform_info.h"

// ---- the CA bundle compiled into the Arduino core (Let's Encrypt roots and others): every outgoing TLS session of this library uses it ----
struct EdcCaBundle { const uint8_t* data; size_t len; };
EdcCaBundle edcCaBundle();

// TLS for the tunnel / MQTT / firmware download: verified against the CA bundle and the host name. `EDC_TLS_INSECURE=1` (a debug build
// flag) turns certificate checking off for the TUNNEL only; MQTT and the OTA download never do (a source lint pins that).
void edcTlsVerified(NetworkClientSecure& c, int timeoutSeconds);
void edcTlsForTunnel(NetworkClientSecure& c, int timeoutSeconds);

// ---- key/value store on NVS ----
class PreferencesKv : public IKvStore {
public:
    explicit PreferencesKv(const char* nvsNamespace) : ns_(nvsNamespace) {}
    bool begin(bool readOnly) override;
    void end() override;
    bool isKey(const char* key) override;
    std::string getString(const char* key, const std::string& def) override;
    bool getBool(const char* key, bool def) override;
    uint8_t getU8(const char* key, uint8_t def) override;
    uint16_t getU16(const char* key, uint16_t def) override;
    uint32_t getU32(const char* key, uint32_t def) override;
    size_t putString(const char* key, const std::string& v) override;
    size_t putBool(const char* key, bool v) override;
    size_t putU8(const char* key, uint8_t v) override;
    size_t putU16(const char* key, uint16_t v) override;
    size_t putU32(const char* key, uint32_t v) override;
    void remove(const char* key) override;
    void clear() override;
private:
    const char* ns_;
    Preferences p_;
};

// ---- USB-CDC console output through the chunked writer (the 256-byte TX ring must not be overrun) ----
class SerialSink : public IConsoleSink {
public:
    size_t space() override;
    size_t write(const uint8_t* p, size_t n) override;
    void wait() override;
    uint64_t nowMs() override;
    bool connected() override;
};
void consolePrintln(IConsoleSink& sink, const std::string& s);   // logged (the ring) + chunked

// ---- the console log ring (edc/log_ring.h): everything printed through these is also kept for the device_logs tool, with every secret
// of the watched configurations masked. Products print with edcLog() (a Print: print, println, printf) instead of Serial. ----
ConsoleLog& edcConsoleLog();                   // the device's log: a static ring of EDC_LOG_RING_BYTES, a mutex around it
SecretScrubber& edcSecretScrubber();           // the runtime watches the boot, console and portal configurations
Print& edcLog();                               // Serial (through the chunked writer) + the ring
void edcConsoleWrite(IConsoleSink& sink, const char* p, size_t n);          // the same, for raw bytes
void edcConsoleWriteUnlogged(IConsoleSink& sink, const char* p, size_t n);  // Serial only: the "> " prompt

// ---- crash record (edc/crash_record.h) in RTC no-init memory, written by the panic hook ----
// Call once, first thing in setup (DeviceRuntime does): reads and clears what the previous boot left, then installs the hook for this one.
void edcCrashBegin(const char* fwVersion);
const CrashReport& edcLastCrash();             // what the previous boot died of (present == false: it did not crash)

// ---- platform values for a device-info tool ----
const char* edcResetReasonName();
void edcFillPlatform(PlatformInfo& p);        // heap, reset reason, WiFi (never a password), station MAC, chip
bool edcTimeValid();                           // SNTP has set the clock
uint64_t edcEpochNowMs();                      // 0 while the time is not valid
std::string edcMacSuffix();                    // last 4 hex digits of the MAC, e.g. "1a2b"

// First boot / corrupted-PIN handling shared by every device: loads the stored configuration into `c` (a default-constructed product
// config). With nothing stored it creates the defaults (name "<slug>-<mac4>", a random setup PIN), lets `seedFirstBoot` fill development-build
// values, and saves; a stored config with an invalid PIN gets a fresh one. Turns the radio on first (RF on => esp_random() is a true RNG).
// Returns true when a configuration was found in flash.
bool edcLoadOrCreateConfig(CoreConfig& c, IConfigStore& store, const std::function<void(CoreConfig&)>& seedFirstBoot);
#endif
