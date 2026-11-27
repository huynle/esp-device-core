// identify: find a physical board. The MCP tool `identify` {seconds?: 1..60, default 10} and the console `identify [seconds]` blink the
// board's LED in a pattern nothing else uses (three fast blinks, then a pause; white on a WS2812) for that long, without blocking the loop,
// and print "[identify] <device_id> <device_name> for <n> s" on the console. A second call restarts the timer; afterwards the LED shows
// its normal state again. A board without an LED answers {blinking:false, reason:"no LED on this board", ...} (not an error) and still
// prints the line. Read-only: it changes no configuration and no output but the LED. The LED itself is behind ILedDriver (the runtime
// implements it with digitalWrite or rgbLedWrite). Pure logic, no Arduino headers.
#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include "edc/mcp_server.h"

enum class LedKind : uint8_t { ActiveHigh, ActiveLow, Ws2812 };
const char* ledKindName(LedKind k);   // "active_high", "active_low", "ws2812"

struct LedColor {
    uint8_t r = 0, g = 0, b = 0;
    bool operator==(const LedColor& o) const { return r == o.r && g == o.g && b == o.b; }
    bool operator!=(const LedColor& o) const { return !(*this == o); }
    bool on() const { return r || g || b; }
};
constexpr LedColor LED_OFF{0, 0, 0};
constexpr LedColor LED_NORMAL_ON{16, 16, 16};    // the runtime's status LED on a WS2812: dim white
constexpr LedColor LED_IDENTIFY{96, 96, 96};     // identify: brighter white (not full: ~20 mA instead of ~60 mA on a WS2812)
// The pin level for a single-colour LED: on for any non-black colour; active_low inverts.
bool ledPinHigh(LedKind k, LedColor c);

constexpr uint32_t IDENTIFY_DEFAULT_S = 10, IDENTIFY_MIN_S = 1, IDENTIFY_MAX_S = 60;
constexpr uint32_t IDENTIFY_STEP_MS = 120;                       // on, off, on, off, on, then a pause
constexpr uint32_t IDENTIFY_CYCLE_MS = 10 * IDENTIFY_STEP_MS;    // 1200 ms

class IdentifyBlinker {
public:
    void start(uint64_t nowMs, uint32_t seconds);   // restarts the timer and the pattern
    void stop() { until_ = 0; }
    bool active(uint64_t nowMs) const { return nowMs < until_; }
    bool level(uint64_t nowMs) const;               // the pattern's on/off; false when not active
private:
    uint64_t start_ = 0, until_ = 0;
};

// What the LED shows now: the identify pattern while it runs (white or dark), else the normal LED (`normalOn`).
LedColor ledFrame(const IdentifyBlinker& b, uint64_t nowMs, bool normalOn);

class ILedDriver {
public:
    virtual ~ILedDriver() = default;
    virtual void write(LedColor c) = 0;
};
// Writes a frame only when it differs from the last one (a WS2812 write is an RMT transfer; the loop runs every few ms).
class LedWriter {
public:
    explicit LedWriter(ILedDriver& d) : d_(d) {}
    void show(LedColor c);
private:
    ILedDriver& d_;
    LedColor last_;
    bool written_ = false;
};

struct IdentifyResult {
    bool ok = false;                // false: bad argument (code set)
    bool blinking = false;
    uint32_t seconds = 0;
    const char* code = "";
};

class IdentifyService {
public:
    using ClockFn = std::function<uint64_t()>;
    using LogFn = std::function<void(const char* line)>;
    IdentifyService(ClockFn now, LogFn log) : now_(std::move(now)), log_(std::move(log)) {}
    void configure(bool hasLed, LedKind kind, const std::string& deviceId, const std::string& deviceName);
    // `hasSeconds` false: the default. Out of 1..60: refused (code bad_argument), nothing starts.
    IdentifyResult request(bool hasSeconds, int64_t seconds);
    bool active() const { return blinker_.active(now_()); }
    LedColor frame(bool normalOn) const { return ledFrame(blinker_, now_(), normalOn); }
    bool hasLed() const { return hasLed_; }
    LedKind kind() const { return kind_; }
    const std::string& deviceId() const { return id_; }
    const std::string& deviceName() const { return name_; }
private:
    ClockFn now_;
    LogFn log_;
    IdentifyBlinker blinker_;
    bool hasLed_ = false;
    LedKind kind_ = LedKind::ActiveHigh;
    std::string id_, name_;
};

// Registers `identify` (read-only, idempotent, closed world) on `server`. False when the name is taken. `svc` must outlive the server.
bool addIdentifyTool(McpServer& server, IdentifyService& svc);
// The console reply for `identify [seconds]`.
std::string identifyConsoleCommand(IdentifyService& svc, bool hasSeconds, int64_t seconds);
