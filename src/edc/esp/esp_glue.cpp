#include "edc/esp/esp_glue.h"
#if defined(ARDUINO)
#include <sys/time.h>
#include <time.h>

extern const uint8_t rootca_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t rootca_crt_bundle_end[] asm("_binary_x509_crt_bundle_end");

EdcCaBundle edcCaBundle() { return {rootca_crt_bundle_start, (size_t)(rootca_crt_bundle_end - rootca_crt_bundle_start)}; }

void edcTlsVerified(NetworkClientSecure& c, int timeoutSeconds) {
    const EdcCaBundle b = edcCaBundle();
    c.setCACertBundle(b.data, b.len);
    c.setTimeout(timeoutSeconds);
}

void edcTlsForTunnel(NetworkClientSecure& c, int timeoutSeconds) {
#if EDC_TLS_INSECURE
    c.setInsecure();                                       // DEBUG ONLY (build flag); never the default
    c.setTimeout(timeoutSeconds);
#else
    edcTlsVerified(c, timeoutSeconds);
#endif
}

// ---------------------------------------------------------------- PreferencesKv
bool PreferencesKv::begin(bool readOnly) { return p_.begin(ns_, readOnly); }
void PreferencesKv::end() { p_.end(); }
bool PreferencesKv::isKey(const char* k) { return p_.isKey(k); }
std::string PreferencesKv::getString(const char* k, const std::string& d) { return p_.getString(k, d.c_str()).c_str(); }
bool PreferencesKv::getBool(const char* k, bool d) { return p_.getBool(k, d); }
uint8_t PreferencesKv::getU8(const char* k, uint8_t d) { return p_.getUChar(k, d); }
uint16_t PreferencesKv::getU16(const char* k, uint16_t d) { return p_.getUShort(k, d); }
uint32_t PreferencesKv::getU32(const char* k, uint32_t d) { return p_.getUInt(k, d); }
size_t PreferencesKv::putString(const char* k, const std::string& v) { return p_.putString(k, v.c_str()); }
size_t PreferencesKv::putBool(const char* k, bool v) { return p_.putBool(k, v); }
size_t PreferencesKv::putU8(const char* k, uint8_t v) { return p_.putUChar(k, v); }
size_t PreferencesKv::putU16(const char* k, uint16_t v) { return p_.putUShort(k, v); }
size_t PreferencesKv::putU32(const char* k, uint32_t v) { return p_.putUInt(k, v); }
void PreferencesKv::remove(const char* k) { p_.remove(k); }
void PreferencesKv::clear() { p_.clear(); }

// ---------------------------------------------------------------- serial
size_t SerialSink::space() { int n = Serial.availableForWrite(); return n > 0 ? (size_t)n : 0; }
size_t SerialSink::write(const uint8_t* p, size_t n) { return Serial.write(p, n); }
void SerialSink::wait() { delay(1); esp_task_wdt_reset(); }
uint64_t SerialSink::nowMs() { return (uint64_t)(esp_timer_get_time() / 1000); }
bool SerialSink::connected() { return (bool)Serial; }

void consolePrintln(IConsoleSink& sink, const std::string& s) {
    edcConsoleWrite(sink, s.data(), s.size());
    edcConsoleWrite(sink, "\r\n", 2);
}

// ---------------------------------------------------------------- the console log ring
namespace {
uint8_t gRingMem[LOG_RING_BYTES];                             // static: about 4 KB of BSS, never the heap
StaticSemaphore_t gLogMutexMem;
SemaphoreHandle_t logMutex() {
    static SemaphoreHandle_t m = xSemaphoreCreateRecursiveMutexStatic(&gLogMutexMem);
    return m;
}
void logLock(void*) { xSemaphoreTakeRecursive(logMutex(), portMAX_DELAY); }
void logUnlock(void*) { xSemaphoreGiveRecursive(logMutex()); }
uint32_t logMs() { return (uint32_t)(esp_timer_get_time() / 1000); }

class EdcLogPrint : public Print {
public:
    size_t write(uint8_t c) override { return write(&c, 1); }
    size_t write(const uint8_t* p, size_t n) override {
        edcConsoleWrite(sink_, (const char*)p, n);
        return n;
    }
private:
    SerialSink sink_;
};
} // namespace

SecretScrubber& edcSecretScrubber() {
    static SecretScrubber s;
    return s;
}

ConsoleLog& edcConsoleLog() {
    static LogRing ring(gRingMem, sizeof gRingMem);
    static ConsoleLog log(ring, &edcSecretScrubber());
    static const bool locked = (log.setLock(logLock, logUnlock, nullptr), true);   // once, before the first use
    (void)locked;
    return log;
}

Print& edcLog() {
    static EdcLogPrint p;
    return p;
}

void edcConsoleWrite(IConsoleSink& sink, const char* p, size_t n) {
    if (!p || !n) return;
    if (!xPortInIsrContext()) edcConsoleLog().write(p, n, logMs());   // the ring first: kept even when no terminal is attached
    consoleWriteAll(sink, p, n);
}

void edcConsoleWriteUnlogged(IConsoleSink& sink, const char* p, size_t n) { consoleWriteAll(sink, p, n); }

// ---------------------------------------------------------------- platform
const char* edcResetReasonName() {
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON: return "power-on";
        case ESP_RST_EXT: return "external-pin";
        case ESP_RST_SW: return "software";
        case ESP_RST_PANIC: return "panic";
        case ESP_RST_INT_WDT: return "interrupt-watchdog";
        case ESP_RST_TASK_WDT: return "task-watchdog";
        case ESP_RST_WDT: return "other-watchdog";
        case ESP_RST_DEEPSLEEP: return "deep-sleep";
        case ESP_RST_BROWNOUT: return "brownout";
        case ESP_RST_SDIO: return "sdio";
        default: return "unknown";
    }
}

void edcFillPlatform(PlatformInfo& p) {
    p.reset_reason = edcResetReasonName();
    p.wifi_mac_valid = esp_read_mac(p.wifi_mac, ESP_MAC_WIFI_STA) == ESP_OK;   // from eFuse: valid before WiFi starts
    p.chip = CONFIG_IDF_TARGET;                                                 // "esp32c3", "esp32s3", ...
    p.heap_free = ESP.getFreeHeap();
    p.heap_min_free = ESP.getMinFreeHeap();
    p.heap_largest_block = ESP.getMaxAllocHeap();
    p.wifi_connected = WiFi.status() == WL_CONNECTED;
    if (p.wifi_connected) {
        p.wifi_rssi = WiFi.RSSI();
        p.wifi_ip = WiFi.localIP().toString().c_str();
        p.wifi_ssid = WiFi.SSID().c_str();       // the SSID only: PlatformInfo has no field for any password
    }
}

bool edcTimeValid() { return time(nullptr) > 1700000000; }

uint64_t edcEpochNowMs() {
    if (!edcTimeValid()) return 0;
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

std::string edcMacSuffix() {
    uint64_t mac = ESP.getEfuseMac();                         // octet0 in the low byte
    char b[8];
    snprintf(b, sizeof b, "%02x%02x", (unsigned)((mac >> 32) & 0xFF), (unsigned)((mac >> 40) & 0xFF));
    return b;
}

static bool pinOk(const std::string& p) {
    if (p.size() != 8) return false;
    for (char c : p) if (c < '0' || c > '9') return false;
    return true;
}

bool edcLoadOrCreateConfig(CoreConfig& c, IConfigStore& store, const std::function<void(CoreConfig&)>& seedFirstBoot) {
    WiFi.mode(WIFI_STA);                                      // RF on => esp_random() is a true RNG
    const bool found = store.load(c);
    if (found) {
        const std::string warn = otaChannelBootFallback(c);   // e.g. "dev" stored by a bench build, read by a production build
        if (!warn.empty()) edcLog().printf("[config] %s\n", warn.c_str());
    }
    if (!found) {
        initCoreDefaults(c, edcMacSuffix(), setupPinFromRandom(esp_random()));
        if (seedFirstBoot) seedFirstBoot(c);
        store.save(c);
    } else if (!pinOk(c.setup_pin)) {
        c.setup_pin = setupPinFromRandom(esp_random());       // corrupted pin: never run an AP with a weak/empty password
        store.save(c);
    }
    return found;
}
#endif
