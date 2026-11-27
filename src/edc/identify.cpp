#include "edc/identify.h"
#include <cstdio>
#include <utility>

const char* ledKindName(LedKind k) {
    switch (k) {
        case LedKind::ActiveLow: return "active_low";
        case LedKind::Ws2812: return "ws2812";
        default: return "active_high";
    }
}

bool ledPinHigh(LedKind k, LedColor c) { return k == LedKind::ActiveLow ? !c.on() : c.on(); }

void IdentifyBlinker::start(uint64_t nowMs, uint32_t seconds) {
    start_ = nowMs;
    until_ = nowMs + (uint64_t)seconds * 1000u;
}

bool IdentifyBlinker::level(uint64_t nowMs) const {
    if (!active(nowMs) || nowMs < start_) return false;
    const uint32_t step = (uint32_t)((nowMs - start_) % IDENTIFY_CYCLE_MS) / IDENTIFY_STEP_MS;
    return step < 5 && step % 2 == 0;   // steps 0, 2, 4 on; 1, 3 and the pause (5..9) off
}

LedColor ledFrame(const IdentifyBlinker& b, uint64_t nowMs, bool normalOn) {
    if (b.active(nowMs)) return b.level(nowMs) ? LED_IDENTIFY : LED_OFF;
    return normalOn ? LED_NORMAL_ON : LED_OFF;
}

void LedWriter::show(LedColor c) {
    if (written_ && c == last_) return;
    d_.write(c);
    last_ = c;
    written_ = true;
}

void IdentifyService::configure(bool hasLed, LedKind kind, const std::string& deviceId, const std::string& deviceName) {
    hasLed_ = hasLed;
    kind_ = kind;
    id_ = deviceId;
    name_ = deviceName;
}

IdentifyResult IdentifyService::request(bool hasSeconds, int64_t seconds) {
    IdentifyResult r;
    if (!hasSeconds) seconds = IDENTIFY_DEFAULT_S;
    if (seconds < (int64_t)IDENTIFY_MIN_S || seconds > (int64_t)IDENTIFY_MAX_S) {
        r.code = "bad_argument";
        return r;
    }
    r.ok = true;
    r.seconds = (uint32_t)seconds;
    r.blinking = hasLed_;
    if (hasLed_) blinker_.start(now_(), r.seconds);
    char line[128];
    snprintf(line, sizeof line, "[identify] %s %s for %u s%s", id_.empty() ? "unknown" : id_.c_str(), name_.c_str(), (unsigned)r.seconds,
             hasLed_ ? "" : " (no LED on this board)");
    if (log_) log_(line);
    return r;
}

namespace {

const char* const kNoLed = "no LED on this board";
const char* const kDesc =
    "Find this physical board: blink its LED in a pattern nothing else uses (three fast blinks, then a pause; white on an RGB LED) for "
    "`seconds` (default 10, 1..60), without stopping anything else, and print the device id and name on its console. Calling again restarts "
    "the time. Afterwards the LED shows its normal state again. Read-only: it changes no setting and no output but the LED. A board without "
    "an LED answers blinking:false.";

std::vector<Prop> props(void*) {
    return {propIntDef("seconds", false, "How long to blink, in seconds.", IDENTIFY_MIN_S, IDENTIFY_MAX_S, IDENTIFY_DEFAULT_S)};
}

void run(void* ctx, ToolCall& call) {
    IdentifyService& svc = *(IdentifyService*)ctx;
    const bool hasSeconds = call.args["seconds"].is<int64_t>();
    const IdentifyResult r = svc.request(hasSeconds, hasSeconds ? call.args["seconds"].as<int64_t>() : 0);
    JsonDocument& d = call.doc();
    if (!r.ok) {   // the core checks types only; the range is checked here
        d["error"] = "seconds must be " + std::to_string(IDENTIFY_MIN_S) + ".." + std::to_string(IDENTIFY_MAX_S);
        d["code"] = r.code;
        return call.reply(true);
    }
    d["blinking"] = r.blinking;
    if (r.blinking) {
        d["seconds"] = r.seconds;
        d["led_kind"] = ledKindName(svc.kind());
    } else {
        d["reason"] = kNoLed;
    }
    d["device_id"] = svc.deviceId();
    d["device_name"] = svc.deviceName();
    call.reply();
}

} // namespace

bool addIdentifyTool(McpServer& server, IdentifyService& svc) {
    return server.addTool({"identify", "Identify the board", kDesc, true, false, true, false, props, run, &svc});
}

std::string identifyConsoleCommand(IdentifyService& svc, bool hasSeconds, int64_t seconds) {
    const IdentifyResult r = svc.request(hasSeconds, seconds);
    if (!r.ok) return "error: identify seconds must be a whole number " + std::to_string(IDENTIFY_MIN_S) + ".." + std::to_string(IDENTIFY_MAX_S);
    if (!r.blinking) return std::string("identify: ") + kNoLed + " (" + (svc.deviceId().empty() ? "unknown" : svc.deviceId()) + " " + svc.deviceName() + ")";
    return std::string("identify: blinking the ") + ledKindName(svc.kind()) + " LED for " + std::to_string(r.seconds) + " s";
}
