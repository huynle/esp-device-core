// MQTT telemetry on the device (publish only: no subscription, no callback, so there is no command path). The decisions (TLS or plain, heap
// guard, backoff, what is published) are the pure classes in edc/mqtt_logic.h; this moves the bytes. TLS uses the CA bundle and connects by
// host NAME (SNI + certificate host name check); certificate checking is never switched off here (a source lint pins that). ESP targets only.
#pragma once
#if defined(ARDUINO)
#include <PubSubClient.h>
#include <functional>
#include <string>
#include "edc/esp/esp_glue.h"
#include "edc/heap_watch.h"
#include "edc/mqtt_logic.h"

struct MqttRuntimeHooks {
    const ITelemetrySource* telemetry = nullptr;                          // the product's samples; null: no telemetry topic traffic
    std::function<std::string()> bootId;                                  // per-boot id carried in every payload
    std::function<uint32_t()> now32Ms;                                    // low 32 bits of the clock the telemetry source stamps samples with
    std::function<size_t(char* out, size_t cap)> statusPayload;           // the retained status document; 0 = nothing to publish
    std::function<void(const std::string&)> log;                          // one console line; null: Serial
};

class MqttRuntime {
public:
    MqttRuntime(const CoreConfig& cfg, HeapWatch& heap) : cfg_(cfg), heap_(heap) {}
    void setHooks(const MqttRuntimeHooks& h) { hooks_ = h; }
    // The identity keys added to every retained status document (device_status.h). Set by DeviceRuntime before the product builds, kept
    // apart from the hooks so a product's setHooks() cannot drop it. Null: the product's document goes out as it is.
    void setIdentity(const std::function<StatusIdentity()>& f) { identity_ = f; }
    // Call every loop pass. `online`: services allowed and WiFi up. `tunnelUp`: the tunnel has its TLS memory first.
    void loop(uint64_t nowMs, bool online, bool tunnelUp);
    // Close MQTT on purpose (a firmware download needs the heap) and keep it closed until hold(false). The retained "online" topic goes to 0.
    void hold(bool on);
    bool held() const { return held_; }
    MqttSession& session() { return session_; }
    const MqttSession& session() const { return session_; }
private:
    void stopClients();
    void connect(uint64_t now);
    void publish(const std::string& topic, size_t n, bool retained);
    void say(const std::string& s);

    const CoreConfig& cfg_;
    HeapWatch& heap_;
    MqttRuntimeHooks hooks_;
    std::function<StatusIdentity()> identity_;
    MqttSession session_;
    TelemetryPublisher pub_;
    NetworkClient plain_;
    NetworkClientSecure tls_;
    PubSubClient client_;
    char buf_[MQTT_BUFFER_BYTES];                 // payload scratch (BSS): nothing is allocated per publish
    std::string target_, topicTelemetry_, topicStatus_, topicOnline_;    // PubSubClient keeps the host pointer: must outlive connect
    uint64_t lastStatusMs_ = 0;
    bool bufferSet_ = false, wasUp_ = false, held_ = false, clientSet_ = false;   // clientSet_: connect() attached a network client
};
#endif
