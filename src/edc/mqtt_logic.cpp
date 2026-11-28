#include "edc/mqtt_logic.h"
#include <algorithm>

MqttTransportPlan mqttTransportPlan(const CoreConfig& c) {
    MqttTransportPlan p;
    p.tls = c.mqtt_tls;
    p.verify_server = c.mqtt_tls;
    p.insecure = false;
    p.host = c.mqtt_host;
    p.server_name = c.mqtt_tls ? c.mqtt_host : std::string();
    p.port = c.mqtt_port;
    return p;
}

std::string mqttTransportLabel(const MqttTransportPlan& p) {
    if (p.tls) return "TLS (server certificate and host name '" + p.server_name + "' verified)";
    return "PLAIN TCP (unencrypted)";
}

std::string mqttTopic(const CoreConfig& c, const char* leaf) { return effectiveMqttPrefix(c) + "/" + leaf; }

const char* mqttStateReason(int s) {
    switch (s) {
        case -4: return "broker did not answer in time (timeout)";
        case -3: return "connection lost";
        case -2: return "connect failed (TCP/TLS)";
        case -1: return "disconnected";
        case 0: return "connected";
        case 1: return "broker refused: unacceptable protocol version";
        case 2: return "broker refused: client id rejected";
        case 3: return "broker unavailable";
        case 4: return "broker refused: bad credentials";
        case 5: return "broker refused: not authorized";
        default: return "unknown MQTT state";
    }
}

bool mqttPacketFits(size_t topicLen, size_t payloadLen) { return MQTT_PACKET_OVERHEAD + topicLen + payloadLen <= MQTT_BUFFER_BYTES; }

bool mqttHeapAllowsStart(bool tls, size_t freeHeap, size_t largestBlock) {
    if (tls) return freeHeap >= EDC_MQTT_TLS_START_FREE && largestBlock >= EDC_MQTT_TLS_START_BLOCK;
    return freeHeap >= EDC_MQTT_PLAIN_START_FREE && largestBlock >= EDC_MQTT_PLAIN_START_BLOCK;
}

bool mqttHeapForcesDrop(bool, size_t freeHeap, size_t largestBlock) {
    return largestBlock < EDC_MQTT_DROP_BLOCK || freeHeap < EDC_MQTT_DROP_FREE;
}

uint32_t mqttBackoffMs(uint32_t failures) {
    if (failures == 0) return 0;
    if (failures >= 6) return 300000;
    return 10000u << (failures - 1);
}

// ---------------------------------------------------------------- session
namespace {
constexpr uint64_t STABLE_UP_MS = 60000;      // an up time shorter than this does not reset the backoff (flapping)
constexpr uint64_t SHED_STABLE_UP_MS = 600000; // the same for a low-memory shed: the heap must have held the session this long (D24)
constexpr size_t MAX_ERROR = 96;
std::string bounded(const std::string& s) { return s.size() > MAX_ERROR ? s.substr(0, MAX_ERROR) : s; }
}

void MqttSession::configure(bool enabled, bool tls) {
    enabled_ = enabled;
    tls_ = tls;
    if (enabled_ && state_ == MqttState::Off) state_ = MqttState::Waiting;
}

MqttAction MqttSession::wait(const char* kind, const std::string& detail) {
    state_ = MqttState::Waiting;
    if (waitKind_ != kind) log_ = std::string("[mqtt] waiting: ") + detail;     // once per reason, not once per tick
    if (std::string(kind) != "memory") recheckAtMs_ = 0;
    waitKind_ = kind;
    waitDetail_ = detail;
    return MqttAction::None;
}

void MqttSession::memoryShort(uint64_t now, const std::string& detail) {
    wait("memory", detail);
    recheckAtMs_ = now + EDC_MQTT_MEMORY_RECHECK_MS;
}

void MqttSession::fail(uint64_t now, const std::string& reason, uint64_t stableUpMs) {
    if (state_ == MqttState::Up && now - upSinceMs_ >= stableUpMs) failures_ = 0;
    failures_++;
    lastError_ = bounded(reason);
    nextAtMs_ = now + mqttBackoffMs(failures_);
    state_ = MqttState::Backoff;
    waitKind_.clear();
    log_ = "[mqtt] " + lastError_ + "; retry in " + std::to_string(mqttBackoffMs(failures_) / 1000) + " s";
}

MqttAction MqttSession::tick(uint64_t now, const MqttInputs& in) {
    if (!enabled_) {
        const bool d = state_ == MqttState::Up || in.client_connected;
        state_ = MqttState::Off;
        waitKind_.clear();
        return d ? MqttAction::Disconnect : MqttAction::None;
    }
    if (in.held) {   // closed on purpose for a firmware download: not a failure, no backoff, back as soon as it is released
        const bool d = state_ == MqttState::Up || in.client_connected;
        wait("update", "paused for a firmware update");
        return d ? MqttAction::Disconnect : MqttAction::None;
    }
    if (!in.wifi_ok) {
        const bool d = state_ == MqttState::Up || in.client_connected;
        wait("wifi", "wifi is down");
        return d ? MqttAction::Disconnect : MqttAction::None;
    }
    if (state_ == MqttState::Up) {
        if (!in.client_connected) { fail(now, "connection lost", STABLE_UP_MS); return MqttAction::None; }
        if (mqttHeapForcesDrop(tls_, in.free_heap, in.largest_block)) {
            sheds_++;
            shedPending_ = true;
            fail(now, "dropped: low memory (largest block " + std::to_string(in.largest_block) + " B, free " + std::to_string(in.free_heap) + " B)",
                 SHED_STABLE_UP_MS);
            return MqttAction::Disconnect;
        }
        return MqttAction::None;
    }
    if (state_ == MqttState::Connecting) return MqttAction::None;       // the glue reports the result
    if (state_ == MqttState::Backoff && now < nextAtMs_) return MqttAction::None;
    if (state_ == MqttState::Waiting && now < recheckAtMs_) return MqttAction::None;   // the buffer probe said no: not every loop pass
    if (tls_ && !in.time_valid) return wait("time", "TLS needs valid time (waiting for time sync)");
    if (tls_ && !in.tunnel_settled) return wait("tunnel", "waiting for the tunnel to settle first");
    if (!mqttHeapAllowsStart(tls_, in.free_heap, in.largest_block))
        return wait("memory", "low memory (largest block " + std::to_string(in.largest_block) + " B, free " + std::to_string(in.free_heap) + " B)");
    state_ = MqttState::Connecting;                                 // waitKind_ is kept: a memoryShort() right after does not log again
    attemptFree_ = in.free_heap;
    attemptBlock_ = in.largest_block;
    return MqttAction::Connect;
}

void MqttSession::connectResult(uint64_t now, bool ok, const std::string& reason) {
    if (ok) {
        state_ = MqttState::Up;
        upSinceMs_ = now;
        if (everUp_) reconnects_++;
        everUp_ = true;
        waitKind_.clear();
        recheckAtMs_ = 0;
        log_ = shedPending_ ? "[mqtt] resumed after a low-memory shed (largest block " + std::to_string(attemptBlock_) + " B, free " +
                                  std::to_string(attemptFree_) + " B)"
                            : std::string("[mqtt] connected");
        shedPending_ = false;
        return;
    }
    fail(now, reason, STABLE_UP_MS);
}

uint32_t MqttSession::retryInMs(uint64_t now) const {
    return state_ == MqttState::Backoff && nextAtMs_ > now ? (uint32_t)(nextAtMs_ - now) : 0;
}

std::string MqttSession::statusText(uint64_t now) const {
    switch (state_) {
        case MqttState::Off: return "off";
        case MqttState::Up: return "up";
        case MqttState::Connecting: return "connecting";
        case MqttState::Waiting: return "down: " + waitDetail_;
        case MqttState::Backoff: return "backoff " + std::to_string((retryInMs(now) + 999) / 1000) + "s: " + lastError_;
    }
    return "off";
}

MqttStats MqttSession::stats() const {
    MqttStats s;
    s.enabled = enabled_;
    s.tls = tls_;
    s.connected = state_ == MqttState::Up;
    s.reconnects = reconnects_;
    s.published = published_;
    s.dropped = dropped_;
    s.sheds = sheds_;
    s.last_error = lastError_;
    return s;
}

std::string MqttSession::takeLog() {
    std::string l;
    l.swap(log_);
    return l;
}

// ---------------------------------------------------------------- telemetry
std::optional<uint64_t> sampleEpochMs(uint64_t epochNowMs, uint32_t now32, uint32_t sample32) {
    if (epochNowMs < 1700000000000ULL) return std::nullopt;           // not a real time: SNTP has not synced
    const uint32_t age = now32 - sample32;                            // wrapping 32-bit subtraction
    if (age > epochNowMs) return std::nullopt;
    return epochNowMs - age;
}

size_t TelemetryPublisher::nextTelemetry(const ITelemetrySource& src, const std::string& bootId, std::optional<uint64_t> epochNowMs, uint32_t now32,
                                         char* out, size_t cap) {
    const uint32_t latest = src.latestSeq();
    if (latest == 0 || latest == lastSeq_) return 0;
    size_t n = src.format(latest, sampleEpochMs(epochNowMs.value_or(0), now32, src.sampleTimeMs(latest)), bootId, out, cap);
    if (n > 0) lastSeq_ = latest;
    return n;
}

// ---------------------------------------------------------------- retained status
size_t mqttStatusWithIdentity(char* buf, size_t n, size_t cap, size_t topicLen, const StatusIdentity* id) {
    if (!id || MQTT_PACKET_OVERHEAD + topicLen >= MQTT_BUFFER_BYTES) return n;
    const size_t packetRoom = MQTT_BUFFER_BYTES - MQTT_PACKET_OVERHEAD - topicLen;      // the payload bytes one packet can carry
    return statusAppendIdentity(buf, n, std::min(cap, packetRoom), *id);
}
