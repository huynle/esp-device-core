// MQTT decision logic, pure and host-tested: which transport, heap guard, backoff/session state machine, the telemetry publisher
// (what is published is the product's: see ITelemetrySource) and sizes. The device glue only moves bytes. No Arduino headers.
#pragma once
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include "edc/device_config.h"
#include "edc/device_status.h"
#include "edc/edc_config.h"
#include "edc/platform_info.h"

constexpr size_t MQTT_BUFFER_BYTES = EDC_MQTT_BUFFER;
// "<64-char prefix>/telemetry": the longest topic this firmware publishes to
constexpr size_t MQTT_MAX_TOPIC_BYTES = 64 + 1 + 9;
// PubSubClient::publish needs MQTT_MAX_HEADER_SIZE (5) + 2 length bytes + topic + payload inside its buffer
constexpr size_t MQTT_PACKET_OVERHEAD = 5 + 2;

// ---- transport -------------------------------------------------------------------------------------------------------

struct MqttTransportPlan {
    bool tls = false;
    bool verify_server = false;     // certificate chain (CA bundle) AND host name; always true with tls
    bool insecure = false;          // setInsecure(): NEVER true, there is no way to ask for it (debug builds only affect the tunnel)
    std::string server_name;        // SNI + certificate host name check; empty for plain TCP
    std::string host;
    uint16_t port = 0;
};
MqttTransportPlan mqttTransportPlan(const CoreConfig& c);
std::string mqttTransportLabel(const MqttTransportPlan& p);            // "TLS (...)" / "PLAIN TCP (unencrypted)"

std::string mqttTopic(const CoreConfig& c, const char* leaf);
const char* mqttStateReason(int pubSubClientState);                    // no secrets, no host names
bool mqttPacketFits(size_t topicLen, size_t payloadLen);

// ---- the retained status message ------------------------------------------------------------------------------------------
// What a product's own status document may take so that the identity keys (device_status.h) still fit one packet on the longest topic
// (1537 B with the default 2 KB buffer). A bigger document is still published, without the identity keys that no longer fit.
constexpr size_t MQTT_STATUS_RESERVED = STATUS_IDENTITY_MAX_BYTES + MQTT_MAX_TOPIC_BYTES + MQTT_PACKET_OVERHEAD;
constexpr size_t MQTT_STATUS_PRODUCT_BUDGET = MQTT_BUFFER_BYTES > MQTT_STATUS_RESERVED ? MQTT_BUFFER_BYTES - MQTT_STATUS_RESERVED : 0;
// The product's status document in buf[0..n) plus the identity keys, limited to what fits one MQTT packet on a `topicLen` topic (and `cap`).
// Null identity, not a JSON object, or no room: the product's document unchanged (n). No allocation.
size_t mqttStatusWithIdentity(char* buf, size_t n, size_t cap, size_t topicLen, const StatusIdentity* id);

// ---- memory guard ----------------------------------------------------------------------------------------------------
// What one mbedTLS client session allocates on the pinned framework (D24). Each record buffer (in and out, allocated one after the other by
// mbedtls_ssl_setup) is header 13 + IV 16 + MAC 48 (SHA-384 HMAC) + CBC padding 256 + content length: 16717 B with the framework's 16384.
constexpr size_t MQTT_TLS_RECORD_OVERHEAD = 13 + 16 + 48 + 256;
constexpr size_t MQTT_TLS_RECORD_BUFFER_BYTES = EDC_TLS_CONTENT_LEN + MQTT_TLS_RECORD_OVERHEAD;
constexpr size_t MQTT_TLS_SESSION_BYTES = EDC_MQTT_TLS_SESSION_BYTES;   // measured: what a running session holds in total
bool mqttHeapAllowsStart(bool tls, size_t freeHeap, size_t largestBlock);
bool mqttHeapForcesDrop(bool tls, size_t freeHeap, size_t largestBlock);

// ---- backoff + session ----------------------------------------------------------------------------------------------
uint32_t mqttBackoffMs(uint32_t failures);                            // 10 s, 20 s, ... capped at 5 min

struct MqttInputs {
    bool wifi_ok = false;           // network services allowed and WiFi connected
    bool time_valid = false;        // SNTP synced (certificate validity needs it)
    bool tunnel_settled = false;    // the tunnel is up (or has had its chance): it gets the memory first
    size_t free_heap = 0, largest_block = 0;
    bool client_connected = false;  // what the MQTT client reports right now
    bool held = false;              // closed on purpose for a firmware update (OTA): no connect, no failure counted
};
enum class MqttAction { None, Connect, Disconnect };
enum class MqttState { Off, Waiting, Connecting, Up, Backoff };

class MqttSession {
public:
    void configure(bool enabled, bool tls);
    MqttAction tick(uint64_t nowMs, const MqttInputs& in);
    void connectResult(uint64_t nowMs, bool ok, const std::string& reason);
    void onPublish(bool ok) { if (ok) published_++; else dropped_++; }
    void onDropped() { dropped_++; }
    // The glue found no room for the TLS record buffers right before connecting: not a failure (no backoff step), recheck later.
    void memoryShort(uint64_t nowMs, const std::string& detail);

    MqttState state() const { return state_; }
    const std::string& lastError() const { return lastError_; }
    uint32_t retryInMs(uint64_t nowMs) const;
    std::string statusText(uint64_t nowMs) const;                     // off | up | connecting | down: <why> | backoff 40s: <reason>
    MqttStats stats() const;
    std::string takeLog();                                            // one pending console line, or ""

private:
    void fail(uint64_t nowMs, const std::string& reason, uint64_t stableUpMs);
    MqttAction wait(const char* kind, const std::string& detail);
    bool enabled_ = false, tls_ = true;
    MqttState state_ = MqttState::Off;
    uint32_t failures_ = 0, reconnects_ = 0, published_ = 0, dropped_ = 0, sheds_ = 0;
    uint64_t nextAtMs_ = 0, upSinceMs_ = 0, recheckAtMs_ = 0;
    bool everUp_ = false, shedPending_ = false;             // shedPending_: the last session was shed; the next connect logs the resume
    size_t attemptFree_ = 0, attemptBlock_ = 0;             // the heap when the current connect was decided
    std::string lastError_, waitKind_, waitDetail_, log_;
};

// ---- telemetry ------------------------------------------------------------------------------------------------------
// Epoch ms of a sample: now - age. nullopt while the epoch is not a real time (SNTP not synced): "t" is then omitted.
std::optional<uint64_t> sampleEpochMs(uint64_t epochNowMs, uint32_t now32Ms, uint32_t sampleT32Ms);

// What a product publishes on its telemetry topic. The library decides WHEN (a new sample exists, a packet fits) and attaches the
// wall-clock time; the product decides the payload fields. Implementations must not allocate per call (telemetry runs several times a second).
class ITelemetrySource {
public:
    virtual ~ITelemetrySource() = default;
    virtual uint32_t latestSeq() const = 0;                 // sequence of the newest sample; 0: nothing yet
    virtual uint32_t sampleTimeMs(uint32_t seq) const = 0;  // low 32 bits of the monotonic clock when that sample was taken
    // Writes the payload (NUL terminated) for sample `seq` into out[cap]. `epochMs` is the sample's wall-clock time, empty while the time is
    // not synced. Returns the length, or 0 when it does not fit (nothing is then published or marked as sent).
    virtual size_t format(uint32_t seq, std::optional<uint64_t> epochMs, const std::string& bootId, char* out, size_t cap) const = 0;
};

class TelemetryPublisher {
public:
    // The newest sample if it has not been published yet (older unpublished ones are skipped: seq shows the gap).
    // Returns the payload length, 0 if there is nothing new or it does not fit.
    size_t nextTelemetry(const ITelemetrySource& src, const std::string& bootId, std::optional<uint64_t> epochNowMs, uint32_t now32Ms,
                         char* out, size_t cap);
    uint32_t lastSeq() const { return lastSeq_; }
private:
    uint32_t lastSeq_ = 0;
};
