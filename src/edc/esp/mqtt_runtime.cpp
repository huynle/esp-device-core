#include "edc/esp/mqtt_runtime.h"
#if defined(ARDUINO)
#include <esp_heap_caps.h>
#include <mbedtls/ssl.h>

// D24: the pure thresholds assume the framework's record buffers; a product with a bigger mbedTLS content length must raise EDC_TLS_CONTENT_LEN.
static_assert(MQTT_TLS_RECORD_BUFFER_BYTES >= MBEDTLS_SSL_IN_CONTENT_LEN + MQTT_TLS_RECORD_OVERHEAD, "EDC_TLS_CONTENT_LEN below the in record");
static_assert(MQTT_TLS_RECORD_BUFFER_BYTES >= MBEDTLS_SSL_OUT_CONTENT_LEN + MQTT_TLS_RECORD_OVERHEAD, "EDC_TLS_CONTENT_LEN below the out record");

// mbedtls_ssl_setup allocates the in and the out record buffer separately (internal RAM, CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC). The largest free
// block only proves room for the first, so allocate both and free them at once: microseconds, no DNS/TCP/TLS, and TLSF merges them back.
static bool tlsRecordBuffersFit() {
    const uint32_t caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    void* in = heap_caps_malloc(MQTT_TLS_RECORD_BUFFER_BYTES, caps);
    if (!in) return false;
    void* out = heap_caps_malloc(MQTT_TLS_RECORD_BUFFER_BYTES, caps);
    if (out) heap_caps_free(out);
    heap_caps_free(in);
    return out != nullptr;
}

void MqttRuntime::say(const std::string& s) {
    if (hooks_.log) hooks_.log(s); else edcLog().println(s.c_str());
}

// PubSubClient::disconnect() dereferences its network client, which is attached only by connect(): with MQTT disabled or
// before the first connect, an OTA check's hold(true) must not touch it (it crashed with a load access fault).
void MqttRuntime::stopClients() { if (clientSet_) client_.disconnect(); tls_.stop(); plain_.stop(); }

void MqttRuntime::hold(bool on) {
    held_ = on;
    if (!on) return;
    if (client_.connected() && !topicOnline_.empty()) client_.publish(topicOnline_.c_str(), "0", true);   // the retained "online" must not stay 1
    stopClients();                                                       // frees the MQTT TLS session BEFORE the download opens its own
    wasUp_ = false;
}

void MqttRuntime::connect(uint64_t now) {
    const MqttTransportPlan plan = mqttTransportPlan(cfg_);
    if (plan.tls && !tlsRecordBuffersFit()) {                            // no room for the session: wait and recheck, not a failure
        session_.memoryShort(now, "low memory (no room for two " + std::to_string(MQTT_TLS_RECORD_BUFFER_BYTES) + " B TLS record buffers; largest block " +
                                      std::to_string(ESP.getMaxAllocHeap()) + " B, free " + std::to_string(ESP.getFreeHeap()) + " B)");
        return;
    }
    target_ = plan.tls ? plan.server_name : plan.host;                   // SNI + hostname check for TLS
    // reachability pre-check with a bounded plain TCP connect (like the tunnel): a dead broker must not block inside the TLS stack
    IPAddress ip;
    if (!WiFi.hostByName(target_.c_str(), ip)) { session_.connectResult(now, false, "DNS lookup of the broker failed"); return; }
    esp_task_wdt_reset();
    {
        WiFiClient probe;
        if (!probe.connect(ip, plan.port, 3000)) { session_.connectResult(now, false, "broker not reachable on TCP (timeout)"); esp_task_wdt_reset(); return; }
        probe.stop();
    }
    esp_task_wdt_reset();
    if (plan.tls) {
        tls_.stop();
        edcTlsVerified(tls_, 8);                                         // same CA bundle as the tunnel; never insecure
        client_.setClient(tls_);
        clientSet_ = true;
    } else {
        plain_.stop();
        plain_.setTimeout(3);
        client_.setClient(plain_);
        clientSet_ = true;
    }
    if (!bufferSet_) { client_.setBufferSize(MQTT_BUFFER_BYTES); bufferSet_ = true; }   // one allocation, sized from the measured worst case
    client_.setServer(target_.c_str(), plan.port);
    client_.setSocketTimeout(5);
    topicTelemetry_ = mqttTopic(cfg_, "telemetry");
    topicStatus_ = mqttTopic(cfg_, "status");
    topicOnline_ = mqttTopic(cfg_, "online");
    const char* user = cfg_.mqtt_user.empty() ? nullptr : cfg_.mqtt_user.c_str();
    const char* pass = cfg_.mqtt_user.empty() ? nullptr : cfg_.mqtt_pass.c_str();
    edcLog().printf("[mqtt] connecting (%s)\n", mqttTransportLabel(plan).c_str());
    esp_task_wdt_delete(nullptr);                                        // the TLS handshake blocks inside mbedTLS (bounded by setTimeout)
    const bool ok = client_.connect(cfg_.device_name.c_str(), user, pass, topicOnline_.c_str(), 1, true, "0");
    esp_task_wdt_add(nullptr);
    esp_task_wdt_reset();
    heap_.sample(ESP.getFreeHeap(), ESP.getMaxAllocHeap());             // right after the handshake: the lowest point of the TLS session
    if (ok) {
        client_.publish(topicOnline_.c_str(), "1", true);
        session_.connectResult(now, true, "");
        lastStatusMs_ = 0;                                               // publish the retained status right away
        return;
    }
    std::string reason = mqttStateReason(client_.state());
    if (plan.tls && client_.state() == -2) {
        char err[100] = {0};
        tls_.lastError(err, sizeof err);
        if (err[0]) reason = std::string("TLS connect failed: ") + err;
    }
    stopClients();                                                       // frees the TLS buffers
    session_.connectResult(now, false, reason);
}

void MqttRuntime::publish(const std::string& topic, size_t n, bool retained) {
    if (n == 0 || !mqttPacketFits(topic.size(), n)) { session_.onDropped(); return; }   // too big for the buffer: counted, never truncated
    session_.onPublish(client_.publish(topic.c_str(), (const uint8_t*)buf_, (unsigned int)n, retained));
}

void MqttRuntime::loop(uint64_t now, bool online, bool tunnelUp) {
    session_.configure(cfg_.mqtt_enabled, cfg_.mqtt_tls);
    MqttInputs in;
    in.wifi_ok = online;
    in.time_valid = edcTimeValid();
    in.tunnel_settled = tunnelUp || now > 90000;                         // the tunnel gets its TLS memory first
    in.free_heap = ESP.getFreeHeap();
    in.largest_block = ESP.getMaxAllocHeap();
    in.client_connected = client_.connected();
    in.held = held_;
    const MqttAction a = session_.tick(now, in);
    if (a == MqttAction::Disconnect) stopClients();
    else if (a == MqttAction::Connect) connect(now);
    const std::string logLine = session_.takeLog();
    if (!logLine.empty()) say(logLine);
    const bool up = session_.state() == MqttState::Up;
    if (!up) {
        if (wasUp_) stopClients();                                       // lost or shed: release the TLS session memory
        wasUp_ = false;
        return;
    }
    wasUp_ = true;
    client_.loop();
    if (hooks_.telemetry && hooks_.bootId && hooks_.now32Ms) {
        const size_t n = pub_.nextTelemetry(*hooks_.telemetry, hooks_.bootId(), std::optional<uint64_t>(edcEpochNowMs()),   // 0 = clock not synced
                                            hooks_.now32Ms(), buf_, sizeof buf_);
        if (n) publish(topicTelemetry_, n, false);
    }
    if (hooks_.statusPayload && now - lastStatusMs_ >= 10000) {
        lastStatusMs_ = now;
        size_t n = hooks_.statusPayload(buf_, sizeof buf_);
        if (n && identity_) {                                            // keys are only added; no room on one packet: the product's document as is
            const StatusIdentity id = identity_();
            n = mqttStatusWithIdentity(buf_, n, sizeof buf_, topicStatus_.size(), &id);
        }
        publish(topicStatus_, n, true);
    }
}
#endif
