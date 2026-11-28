// MQTT over TLS: transport decision, heap guard, backoff/session state machine, sizing. Pure logic only.
#include <unity.h>
#include <ArduinoJson.h>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <optional>
#include <vector>
#include "edc/config_registry.h"
#include "edc/crash_record.h"
#include "edc/mqtt_logic.h"
#include "edc/device_status.h"

void setUp() {}
void tearDown() {}

static CoreConfig mkCfg() { CoreConfig c; initCoreDefaults(c, "1a2b", "12345678"); return c; }
static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

void test_default_tls_follows_the_port() {
    TEST_ASSERT_TRUE(mqttDefaultTls(8883));
    TEST_ASSERT_FALSE(mqttDefaultTls(1883));
    TEST_ASSERT_FALSE(mqttDefaultTls(0));
    TEST_ASSERT_FALSE(mqttDefaultTls(8884));
    TEST_ASSERT_FALSE(mqttDefaultTls(443));
}
void test_stored_tls_flag_upgrade_rule() {
    // existing NVS config WITHOUT the key: tls iff the port is 8883
    TEST_ASSERT_TRUE(mqttTlsFromStored(false, false, 8883));
    TEST_ASSERT_FALSE(mqttTlsFromStored(false, true, 1883));       // a stray value is ignored when the key is absent
    TEST_ASSERT_FALSE(mqttTlsFromStored(false, false, 1883));
    // key present: the stored value wins (the owner chose it)
    TEST_ASSERT_TRUE(mqttTlsFromStored(true, true, 1883));
    TEST_ASSERT_FALSE(mqttTlsFromStored(true, false, 8883));
}
void test_new_configs_default_to_tls_on_8883() {
    CoreConfig c = mkCfg();
    TEST_ASSERT_TRUE(c.mqtt_tls);
    TEST_ASSERT_EQUAL(8883, c.mqtt_port);
    TEST_ASSERT_FALSE(c.mqtt_enabled);                              // still opt-in
}

// ================================================================ transport plan: TLS is verified, never insecure
static CoreConfig cfg(bool tls, uint16_t port, const char* host = "mqtt.example.com") {
    CoreConfig c = mkCfg();
    c.mqtt_enabled = true; c.mqtt_host = host; c.mqtt_port = port; c.mqtt_tls = tls;
    return c;
}
void test_tls_plan_verifies_the_server_name_and_is_never_insecure() {
    MqttTransportPlan p = mqttTransportPlan(cfg(true, 8883));
    TEST_ASSERT_TRUE(p.tls);
    TEST_ASSERT_TRUE(p.verify_server);
    TEST_ASSERT_FALSE(p.insecure);
    TEST_ASSERT_EQUAL_STRING("mqtt.example.com", p.server_name.c_str());   // SNI + hostname check use the configured host
    TEST_ASSERT_EQUAL_STRING("mqtt.example.com", p.host.c_str());
    TEST_ASSERT_EQUAL(8883, p.port);
}
void test_no_configuration_can_make_the_plan_insecure() {
    for (bool tls : {true, false})
        for (uint16_t port : {(uint16_t)1883, (uint16_t)8883, (uint16_t)1, (uint16_t)65535})
            for (const char* host : {"mqtt.example.com", "10.0.0.2", "localhost", "a.b"}) {
                MqttTransportPlan p = mqttTransportPlan(cfg(tls, port, host));
                TEST_ASSERT_FALSE(p.insecure);
                TEST_ASSERT_EQUAL(tls, p.verify_server);              // TLS => always verified
                TEST_ASSERT_EQUAL(tls, p.tls);                        // the flag, not the port, decides (explicit choice)
                TEST_ASSERT_EQUAL_STRING(tls ? host : "", p.server_name.c_str());
            }
}
void test_plain_plan_is_plain_tcp_and_says_so() {
    MqttTransportPlan p = mqttTransportPlan(cfg(false, 1883, "10.0.0.2"));
    TEST_ASSERT_FALSE(p.tls);
    TEST_ASSERT_FALSE(p.verify_server);
    TEST_ASSERT_EQUAL(1883, p.port);
    TEST_ASSERT_TRUE(has(mqttTransportLabel(p), "PLAIN"));
    TEST_ASSERT_TRUE(has(mqttTransportLabel(mqttTransportPlan(cfg(true, 8883))), "TLS"));
    TEST_ASSERT_FALSE(has(mqttTransportLabel(mqttTransportPlan(cfg(true, 8883))), "PLAIN"));
}

void test_topics_use_the_effective_prefix() {
    deviceRegistry().profile().slug = "dev";
    CoreConfig c = cfg(true, 8883);
    c.device_name = "dev-bench";
    TEST_ASSERT_EQUAL_STRING("dev/dev-bench/telemetry", mqttTopic(c, "telemetry").c_str());
    c.mqtt_prefix = "lab/lamp";
    TEST_ASSERT_EQUAL_STRING("lab/lamp/status", mqttTopic(c, "status").c_str());
    TEST_ASSERT_EQUAL_STRING("lab/lamp/online", mqttTopic(c, "online").c_str());
}
void test_pubsubclient_state_reasons_have_no_secrets_and_are_specific() {
    TEST_ASSERT_TRUE(has(mqttStateReason(-4), "timeout"));
    TEST_ASSERT_TRUE(has(mqttStateReason(-3), "lost"));
    TEST_ASSERT_TRUE(has(mqttStateReason(-2), "connect"));
    TEST_ASSERT_TRUE(has(mqttStateReason(4), "credentials"));
    TEST_ASSERT_TRUE(has(mqttStateReason(5), "not authorized"));
    TEST_ASSERT_TRUE(has(mqttStateReason(999), "unknown"));
}
void test_packet_fit_accounts_for_the_mqtt_header_and_topic() {
    TEST_ASSERT_TRUE(mqttPacketFits(20, MQTT_BUFFER_BYTES - 7 - 20));
    TEST_ASSERT_FALSE(mqttPacketFits(20, MQTT_BUFFER_BYTES - 7 - 20 + 1));
    TEST_ASSERT_FALSE(mqttPacketFits(MQTT_BUFFER_BYTES, 0));
}
void test_buffer_is_at_least_2k_and_a_single_small_allocation() {
    TEST_ASSERT_TRUE(MQTT_BUFFER_BYTES >= 1536);
    TEST_ASSERT_TRUE(MQTT_BUFFER_BYTES <= 4096);                     // "no single allocation > 4 KB" at publish time
}

void test_backoff_is_exponential_from_10s_to_5min() {
    TEST_ASSERT_EQUAL(0, mqttBackoffMs(0));
    TEST_ASSERT_EQUAL(10000, mqttBackoffMs(1));
    TEST_ASSERT_EQUAL(20000, mqttBackoffMs(2));
    TEST_ASSERT_EQUAL(40000, mqttBackoffMs(3));
    TEST_ASSERT_EQUAL(80000, mqttBackoffMs(4));
    TEST_ASSERT_EQUAL(160000, mqttBackoffMs(5));
    TEST_ASSERT_EQUAL(300000, mqttBackoffMs(6));
    TEST_ASSERT_EQUAL(300000, mqttBackoffMs(7));
    TEST_ASSERT_EQUAL(300000, mqttBackoffMs(1000000));
}

void test_heap_start_thresholds_tls_is_stricter_than_plain() {
    // plenty of memory: both start
    TEST_ASSERT_TRUE(mqttHeapAllowsStart(true, 90000, 40000));
    TEST_ASSERT_TRUE(mqttHeapAllowsStart(false, 90000, 40000));
    // TLS needs two ~16.7 KB record buffers (allocated one at a time): the largest block must hold one of them, with a margin
    TEST_ASSERT_TRUE(mqttHeapAllowsStart(true, EDC_MQTT_TLS_START_FREE, EDC_MQTT_TLS_START_BLOCK));
    TEST_ASSERT_FALSE(mqttHeapAllowsStart(true, 90000, EDC_MQTT_TLS_START_BLOCK - 1));
    TEST_ASSERT_FALSE(mqttHeapAllowsStart(true, EDC_MQTT_TLS_START_FREE - 1, 40000));
    // plain TCP is much cheaper
    TEST_ASSERT_TRUE(mqttHeapAllowsStart(false, EDC_MQTT_PLAIN_START_FREE, EDC_MQTT_PLAIN_START_BLOCK));
    TEST_ASSERT_FALSE(mqttHeapAllowsStart(false, EDC_MQTT_PLAIN_START_FREE - 1, 40000));
    TEST_ASSERT_FALSE(mqttHeapAllowsStart(false, 90000, EDC_MQTT_PLAIN_START_BLOCK - 1));
    TEST_ASSERT_TRUE(EDC_MQTT_TLS_START_BLOCK > EDC_MQTT_PLAIN_START_BLOCK);
}
void test_heap_drop_thresholds_and_hysteresis() {
    TEST_ASSERT_FALSE(mqttHeapForcesDrop(true, 60000, 30000));
    TEST_ASSERT_TRUE(mqttHeapForcesDrop(true, 60000, EDC_MQTT_DROP_BLOCK - 1));
    TEST_ASSERT_FALSE(mqttHeapForcesDrop(true, 60000, EDC_MQTT_DROP_BLOCK));
    TEST_ASSERT_TRUE(mqttHeapForcesDrop(true, EDC_MQTT_DROP_FREE - 1, 30000));
    TEST_ASSERT_TRUE(mqttHeapForcesDrop(false, 60000, EDC_MQTT_DROP_BLOCK - 1));
    // hysteresis: what lets it start is strictly above what makes it drop
    TEST_ASSERT_TRUE(EDC_MQTT_TLS_START_BLOCK > EDC_MQTT_DROP_BLOCK);
    TEST_ASSERT_TRUE(EDC_MQTT_TLS_START_FREE > EDC_MQTT_DROP_FREE);
    TEST_ASSERT_TRUE(EDC_MQTT_PLAIN_START_BLOCK > EDC_MQTT_DROP_BLOCK);
}
void test_the_tunnel_and_the_mcp_guard_win_mqtt_is_shed_first() {
    TEST_ASSERT_TRUE_MESSAGE(EDC_MQTT_DROP_BLOCK > EDC_MIN_FREE_BLOCK, "MQTT must be dropped before MCP requests start to be refused (8 KB)");
    TEST_ASSERT_TRUE(EDC_MQTT_DROP_BLOCK >= EDC_MIN_FREE_BLOCK + 2048);
}

// ================================================================ session state machine
static MqttInputs ok() {
    MqttInputs in;
    in.wifi_ok = true; in.time_valid = true; in.tunnel_settled = true;
    in.free_heap = 90000; in.largest_block = 40000; in.client_connected = false;
    return in;
}
void test_session_off_when_disabled() {
    MqttSession s;
    s.configure(false, true);
    TEST_ASSERT_TRUE(s.tick(1000, ok()) == MqttAction::None);
    TEST_ASSERT_TRUE(s.state() == MqttState::Off);
    TEST_ASSERT_EQUAL_STRING("off", s.statusText(1000).c_str());
}
void test_session_connects_when_everything_is_in_order_and_goes_up() {
    MqttSession s;
    s.configure(true, true);
    TEST_ASSERT_TRUE(s.tick(1000, ok()) == MqttAction::Connect);
    TEST_ASSERT_TRUE(s.state() == MqttState::Connecting);
    s.connectResult(1500, true, "");
    TEST_ASSERT_TRUE(s.state() == MqttState::Up);
    MqttInputs in = ok(); in.client_connected = true;
    TEST_ASSERT_TRUE(s.tick(2000, in) == MqttAction::None);
    TEST_ASSERT_EQUAL_STRING("up", s.statusText(2000).c_str());
    TEST_ASSERT_TRUE(s.stats().connected);
    TEST_ASSERT_EQUAL(0, s.stats().reconnects);                      // the first connection is not a reconnect
}
void test_failure_backs_off_exponentially_and_logs_each_reason_once() {
    MqttSession s;
    s.configure(true, true);
    uint64_t now = 0;
    const uint32_t expect[] = {10000, 20000, 40000, 80000, 160000, 300000, 300000};
    for (uint32_t d : expect) {
        TEST_ASSERT_TRUE(s.tick(now, ok()) == MqttAction::Connect);
        s.connectResult(now, false, "TLS handshake failed: certificate verify failed");
        TEST_ASSERT_TRUE(s.state() == MqttState::Backoff);
        TEST_ASSERT_EQUAL(d, s.retryInMs(now));
        std::string log = s.takeLog();
        TEST_ASSERT_TRUE(has(log, "certificate verify failed"));
        TEST_ASSERT_TRUE(has(log, std::to_string(d / 1000).c_str()));
        TEST_ASSERT_EQUAL_STRING("", s.takeLog().c_str());           // exactly one line per backoff step
        TEST_ASSERT_TRUE(s.tick(now + d - 1, ok()) == MqttAction::None);   // not before the delay is over
        TEST_ASSERT_TRUE(has(s.statusText(now + 1), "backoff"));
        TEST_ASSERT_TRUE(has(s.statusText(now + 1), "certificate verify failed"));
        now += d;
    }
    TEST_ASSERT_EQUAL_STRING("TLS handshake failed: certificate verify failed", s.lastError().c_str());
}
void test_a_stable_connection_resets_the_backoff() {
    MqttSession s;
    s.configure(true, true);
    s.tick(0, ok()); s.connectResult(0, false, "x");
    s.tick(10000, ok()); s.connectResult(10000, false, "x");
    TEST_ASSERT_EQUAL(20000, s.retryInMs(10000));
    s.tick(30000, ok()); s.connectResult(30000, true, "");
    MqttInputs in = ok(); in.client_connected = false;                   // dropped after 70 s of being up
    s.tick(100000, in);
    s.takeLog();
    TEST_ASSERT_EQUAL(10000, s.retryInMs(100000));                       // started again at 10 s, not 40 s
}
void test_connection_loss_after_a_long_up_time_restarts_the_backoff_and_counts_a_reconnect() {
    MqttSession s;
    s.configure(true, true);
    s.tick(0, ok()); s.connectResult(0, false, "x");
    s.tick(10000, ok()); s.connectResult(10000, true, "");
    MqttInputs up = ok(); up.client_connected = true;
    TEST_ASSERT_TRUE(s.tick(500000, up) == MqttAction::None);
    MqttInputs lost = ok(); lost.client_connected = false;
    TEST_ASSERT_TRUE(s.tick(600000, lost) == MqttAction::None);
    TEST_ASSERT_TRUE(s.state() == MqttState::Backoff);
    TEST_ASSERT_EQUAL(10000, s.retryInMs(600000));
    TEST_ASSERT_TRUE(has(s.lastError(), "lost"));
    TEST_ASSERT_TRUE(has(s.takeLog(), "lost"));
    TEST_ASSERT_TRUE(s.tick(610000, ok()) == MqttAction::Connect);
    s.connectResult(610000, true, "");
    TEST_ASSERT_EQUAL(1, s.stats().reconnects);
}
void test_flapping_connection_keeps_backing_off() {
    MqttSession s;
    s.configure(true, true);
    uint64_t now = 0;
    uint32_t last = 0;
    for (int i = 0; i < 4; i++) {
        s.tick(now, ok());
        s.connectResult(now, true, "");
        MqttInputs lost = ok(); lost.client_connected = false;
        s.tick(now + 5000, lost);                                         // up for only 5 s
        uint32_t d = s.retryInMs(now + 5000);
        TEST_ASSERT_TRUE(d >= last);
        last = d;
        now += 5000 + d;
    }
    TEST_ASSERT_TRUE(last >= 40000);
}
void test_low_memory_blocks_the_start_without_counting_as_a_failure_and_logs_once() {
    MqttSession s;
    s.configure(true, true);
    MqttInputs low = ok(); low.largest_block = EDC_MQTT_TLS_START_BLOCK - 1;
    TEST_ASSERT_TRUE(s.tick(1000, low) == MqttAction::None);
    TEST_ASSERT_TRUE(s.state() == MqttState::Waiting);
    TEST_ASSERT_TRUE(has(s.statusText(1000), "low memory"));
    TEST_ASSERT_TRUE(has(s.takeLog(), "low memory"));
    TEST_ASSERT_TRUE(s.tick(2000, low) == MqttAction::None);
    TEST_ASSERT_EQUAL_STRING("", s.takeLog().c_str());                   // same reason: not logged again
    TEST_ASSERT_TRUE(s.tick(3000, ok()) == MqttAction::Connect);          // memory is back: no backoff was accrued
}
void test_low_memory_drops_a_running_connection_and_backs_off() {
    MqttSession s;
    s.configure(true, true);
    s.tick(0, ok()); s.connectResult(0, true, "");
    MqttInputs low = ok(); low.client_connected = true; low.largest_block = EDC_MQTT_DROP_BLOCK - 1;
    TEST_ASSERT_TRUE(s.tick(100000, low) == MqttAction::Disconnect);
    TEST_ASSERT_TRUE(s.state() == MqttState::Backoff);
    TEST_ASSERT_TRUE(has(s.lastError(), "low memory"));
    TEST_ASSERT_TRUE(s.retryInMs(100000) >= 10000);
    // and it does not come back until the START threshold (hysteresis), after the delay
    MqttInputs mid = ok(); mid.largest_block = EDC_MQTT_DROP_BLOCK + 100;
    TEST_ASSERT_TRUE(s.tick(200000, mid) == MqttAction::None);
    TEST_ASSERT_TRUE(s.tick(200001, ok()) == MqttAction::Connect);
}
void test_tls_waits_for_valid_time_but_plain_does_not() {
    MqttSession t;
    t.configure(true, true);
    MqttInputs noTime = ok(); noTime.time_valid = false;
    TEST_ASSERT_TRUE(t.tick(0, noTime) == MqttAction::None);
    TEST_ASSERT_TRUE(has(t.statusText(0), "time"));
    MqttSession p;
    p.configure(true, false);
    TEST_ASSERT_TRUE(p.tick(0, noTime) == MqttAction::Connect);
}
void test_tls_waits_for_the_tunnel_to_settle_first() {
    MqttSession s;
    s.configure(true, true);
    MqttInputs in = ok(); in.tunnel_settled = false;
    TEST_ASSERT_TRUE(s.tick(0, in) == MqttAction::None);
    TEST_ASSERT_TRUE(has(s.statusText(0), "tunnel"));
    TEST_ASSERT_TRUE(s.tick(1, ok()) == MqttAction::Connect);
    MqttSession p;
    p.configure(true, false);
    TEST_ASSERT_TRUE(p.tick(0, in) == MqttAction::Connect);               // plain TCP is cheap: no need to wait
}
void test_wifi_loss_disconnects_without_a_failure() {
    MqttSession s;
    s.configure(true, true);
    s.tick(0, ok()); s.connectResult(0, true, "");
    MqttInputs down = ok(); down.wifi_ok = false; down.client_connected = true;
    TEST_ASSERT_TRUE(s.tick(5000, down) == MqttAction::Disconnect);
    TEST_ASSERT_TRUE(s.state() == MqttState::Waiting);
    TEST_ASSERT_TRUE(has(s.statusText(5000), "wifi"));
    TEST_ASSERT_TRUE(s.tick(6000, ok()) == MqttAction::Connect);          // straight back when WiFi returns
}
void test_ota_hold_pauses_mqtt_without_counting_a_failure_and_resumes_after_release() {
    MqttSession s;
    s.configure(true, true);
    s.tick(0, ok()); s.connectResult(0, true, "");
    MqttInputs h = ok(); h.client_connected = true; h.held = true;
    TEST_ASSERT_TRUE(s.tick(1000, h) == MqttAction::Disconnect);          // the TLS session is closed for the download
    TEST_ASSERT_TRUE(s.state() == MqttState::Waiting);
    TEST_ASSERT_TRUE(has(s.statusText(1000), "firmware update"));
    h.client_connected = false;
    for (uint64_t t = 2000; t < 600000; t += 10000) TEST_ASSERT_TRUE(s.tick(t, h) == MqttAction::None);   // never connects while held
    TEST_ASSERT_EQUAL(0, (int)s.stats().reconnects);
    TEST_ASSERT_TRUE_MESSAGE(s.stats().last_error.empty(), "a deliberate pause is not an error");
    TEST_ASSERT_TRUE(s.tick(700000, ok()) == MqttAction::Connect);        // released: straight back, no backoff
}
void test_ota_hold_wins_over_a_fresh_connect_and_over_backoff() {
    MqttSession s;
    s.configure(true, true);
    MqttInputs h = ok(); h.held = true;
    TEST_ASSERT_TRUE(s.tick(0, h) == MqttAction::None);
    TEST_ASSERT_TRUE(s.state() == MqttState::Waiting);
    TEST_ASSERT_TRUE(s.tick(1, ok()) == MqttAction::Connect);
    MqttSession p;
    p.configure(true, false);                                              // plain TCP too
    TEST_ASSERT_TRUE(p.tick(0, h) == MqttAction::None);
}
void test_disabling_while_up_disconnects() {
    MqttSession s;
    s.configure(true, true);
    s.tick(0, ok()); s.connectResult(0, true, "");
    s.configure(false, true);
    MqttInputs in = ok(); in.client_connected = true;
    TEST_ASSERT_TRUE(s.tick(1000, in) == MqttAction::Disconnect);
    TEST_ASSERT_TRUE(s.state() == MqttState::Off);
}
void test_publish_counters_published_and_dropped() {
    MqttSession s;
    s.configure(true, true);
    s.onPublish(true); s.onPublish(true); s.onPublish(false);
    TEST_ASSERT_EQUAL(2, s.stats().published);
    TEST_ASSERT_EQUAL(1, s.stats().dropped);
    s.onDropped();
    TEST_ASSERT_EQUAL(2, s.stats().dropped);
}
void test_stats_carry_enabled_tls_and_last_error() {
    MqttSession s;
    s.configure(true, true);
    MqttStats a = s.stats();
    TEST_ASSERT_TRUE(a.enabled);
    TEST_ASSERT_TRUE(a.tls);
    TEST_ASSERT_EQUAL_STRING("", a.last_error.c_str());
    s.tick(0, ok()); s.connectResult(0, false, "broker refused: bad credentials");
    TEST_ASSERT_EQUAL_STRING("broker refused: bad credentials", s.stats().last_error.c_str());
    s.configure(true, false);
    TEST_ASSERT_FALSE(s.stats().tls);
}
void test_last_error_is_bounded() {
    MqttSession s;
    s.configure(true, true);
    s.tick(0, ok());
    s.connectResult(0, false, std::string(500, 'x'));
    TEST_ASSERT_TRUE(s.lastError().size() <= 96);
}

// ================================================================ telemetry publisher (the payload is the product's)
struct FakeSource : ITelemetrySource {
    uint32_t latest = 0;
    uint32_t t32 = 5000;
    size_t payloadLen = 20;
    mutable std::vector<std::optional<uint64_t>> seenEpoch;
    mutable std::string seenBoot;
    uint32_t latestSeq() const override { return latest; }
    uint32_t sampleTimeMs(uint32_t) const override { return t32; }
    size_t format(uint32_t seq, std::optional<uint64_t> epochMs, const std::string& boot, char* out, size_t cap) const override {
        seenEpoch.push_back(epochMs);
        seenBoot = boot;
        if (payloadLen + 1 > cap) return 0;
        memset(out, 'x', payloadLen);
        out[payloadLen] = 0;
        (void)seq;
        return payloadLen;
    }
};
void test_publisher_emits_each_new_sample_once_newest_only() {
    FakeSource src; TelemetryPublisher pub; char buf[64];
    TEST_ASSERT_EQUAL_MESSAGE(0, pub.nextTelemetry(src, "b1", std::nullopt, 6000, buf, sizeof buf), "nothing yet");
    src.latest = 3;
    TEST_ASSERT_EQUAL(20, (int)pub.nextTelemetry(src, "b1", std::nullopt, 6000, buf, sizeof buf));
    TEST_ASSERT_EQUAL(3, pub.lastSeq());
    TEST_ASSERT_EQUAL_MESSAGE(0, pub.nextTelemetry(src, "b1", std::nullopt, 6100, buf, sizeof buf), "the same sample is not sent twice");
    src.latest = 9;                                           // several samples arrived: only the newest goes out, the seq shows the gap
    TEST_ASSERT_EQUAL(20, (int)pub.nextTelemetry(src, "b1", std::nullopt, 6200, buf, sizeof buf));
    TEST_ASSERT_EQUAL(9, pub.lastSeq());
    TEST_ASSERT_EQUAL_STRING("b1", src.seenBoot.c_str());
}
void test_a_payload_that_does_not_fit_is_not_marked_as_sent_and_is_retried() {
    FakeSource src; src.latest = 1; TelemetryPublisher pub; char tiny[8], big[64];
    TEST_ASSERT_EQUAL(0, (int)pub.nextTelemetry(src, "b", std::nullopt, 6000, tiny, sizeof tiny));
    TEST_ASSERT_EQUAL(0, pub.lastSeq());
    TEST_ASSERT_EQUAL(20, (int)pub.nextTelemetry(src, "b", std::nullopt, 6001, big, sizeof big));
}
void test_the_epoch_is_now_minus_the_sample_age_and_absent_until_time_is_valid() {
    FakeSource src; src.latest = 1; src.t32 = 9800; TelemetryPublisher pub; char buf[64];
    pub.nextTelemetry(src, "b", 1700000000500ULL, 10000, buf, sizeof buf);
    TEST_ASSERT_TRUE(src.seenEpoch[0].has_value());
    TEST_ASSERT_EQUAL_UINT64(1700000000300ULL, *src.seenEpoch[0]);     // the sample's own time, not the publish time
    src.latest = 2;
    pub.nextTelemetry(src, "b", std::nullopt, 10100, buf, sizeof buf);
    TEST_ASSERT_FALSE_MESSAGE(src.seenEpoch[1].has_value(), "SNTP not synced: no time");
    src.latest = 3;
    pub.nextTelemetry(src, "b", std::optional<uint64_t>(0), 10200, buf, sizeof buf);
    TEST_ASSERT_FALSE(src.seenEpoch[2].has_value());
}
void test_sample_epoch_is_derived_from_now_minus_age() {
    TEST_ASSERT_FALSE(sampleEpochMs(0, 10000, 9800).has_value());                       // epoch unknown (no SNTP yet)
    TEST_ASSERT_FALSE(sampleEpochMs(1000000000ULL, 10000, 9800).has_value());           // before 2023-11: not a real time
    auto t = sampleEpochMs(1700000000500ULL, 10000, 9800);
    TEST_ASSERT_TRUE(t.has_value());
    TEST_ASSERT_EQUAL_UINT64(1700000000300ULL, *t);                                     // 200 ms older than "now"
    auto wrap = sampleEpochMs(1700000000500ULL, 100, 0xFFFFFF9Cu);                      // 32-bit uptime wrapped: age 200 ms
    TEST_ASSERT_EQUAL_UINT64(1700000000300ULL, *wrap);
}

// ---------------------------------------------------------------- the retained status message carries the identity
static StatusIdentity worstIdentity() {
    StatusIdentity id;
    id.device_id = "a0:b1:c2:d3:e4:f5"; id.device_name = std::string(32, 'n'); id.product = std::string(32, 'p');
    id.chip = std::string(16, 'c'); id.board = std::string(48, 'b'); id.rssi = -2147483647 - 1; id.config_hash = std::string(64, 'f');
    id.last_crash = "{\"reason\":\"" + std::string(CRASH_REASON_MAX - 1, 'r') + "\",\"exc\":\"" + std::string(CRASH_EXC_MAX - 1, 'e') + "\",\"pc\":\"0xffffffff\"}";
    TEST_ASSERT_TRUE(id.last_crash.size() < CRASH_SUMMARY_MAX_BYTES);
    return id;
}
static size_t fill(char* buf, size_t total) {                    // a JSON object of exactly `total` bytes: {"x":"aaaa..."}
    const size_t pad = total - 8;
    buf[0] = 0;
    strcat(buf, "{\"x\":\"");
    memset(buf + 6, 'a', pad);
    buf[6 + pad] = '"'; buf[7 + pad] = '}'; buf[8 + pad] = 0;
    return total;
}
void test_the_status_gets_the_identity_when_the_packet_has_room() {
    static char buf[MQTT_BUFFER_BYTES];
    const StatusIdentity id = worstIdentity();
    const size_t n = mqttStatusWithIdentity(buf, fill(buf, 200), sizeof buf, 20, &id);
    TEST_ASSERT_TRUE(n > 200);
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, buf, n));
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", d["device_id"].as<const char*>());
    TEST_ASSERT_TRUE(mqttPacketFits(20, n));
}
void test_the_identity_is_left_out_when_it_would_not_fit_the_packet_even_if_the_buffer_has_room() {
    static char buf[MQTT_BUFFER_BYTES * 2];
    const StatusIdentity id = worstIdentity();
    const size_t len = MQTT_BUFFER_BYTES - MQTT_PACKET_OVERHEAD - 40 - 50;   // fits on a 40-byte topic, but not with 300 more bytes
    fill(buf, len);
    TEST_ASSERT_EQUAL(len, mqttStatusWithIdentity(buf, len, sizeof buf, 40, &id));
    TEST_ASSERT_EQUAL(len, strlen(buf));
    TEST_ASSERT_TRUE(mqttPacketFits(40, len));                      // the product's payload still goes out
}
void test_no_identity_leaves_the_status_unchanged() {
    char buf[64];
    const size_t len = fill(buf, 20);
    TEST_ASSERT_EQUAL(len, mqttStatusWithIdentity(buf, len, sizeof buf, 10, nullptr));
}
void test_a_product_status_inside_its_budget_always_gets_the_full_identity() {
    TEST_ASSERT_EQUAL(MQTT_BUFFER_BYTES, MQTT_STATUS_PRODUCT_BUDGET + STATUS_IDENTITY_MAX_BYTES + MQTT_MAX_TOPIC_BYTES + MQTT_PACKET_OVERHEAD);
    TEST_ASSERT_TRUE_MESSAGE(MQTT_STATUS_PRODUCT_BUDGET >= 1536, "a product keeps at least 1.5 KB for its own status fields");
    TEST_ASSERT_EQUAL_MESSAGE(1537, MQTT_STATUS_PRODUCT_BUDGET, "documented in docs/integration.md (0.3.0: last_crash added)");
    TEST_ASSERT_TRUE(STATUS_IDENTITY_MAX_BYTES >= 320 + STATUS_LAST_CRASH_MAX_BYTES);
    static char buf[MQTT_BUFFER_BYTES];
    const StatusIdentity id = worstIdentity();
    const size_t n = mqttStatusWithIdentity(buf, fill(buf, MQTT_STATUS_PRODUCT_BUDGET), sizeof buf, MQTT_MAX_TOPIC_BYTES, &id);
    TEST_ASSERT_TRUE(n > MQTT_STATUS_PRODUCT_BUDGET);
    TEST_ASSERT_TRUE(mqttPacketFits(MQTT_MAX_TOPIC_BYTES, n));
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, buf, n));
    TEST_ASSERT_EQUAL(9, d.as<JsonObject>().size());                  // x + 7 identity keys + last_crash (0.3.0)
    TEST_ASSERT_EQUAL_STRING(std::string(CRASH_REASON_MAX - 1, 'r').c_str(), d["last_crash"]["reason"]);
}

// ================================================================ D24: thresholds from what an mbedTLS session allocates, recovery after a shed
void test_the_tls_record_buffer_is_what_mbedtls_allocates_on_this_framework() {
    // ssl_misc.h: MBEDTLS_SSL_IN_BUFFER_LEN = HEADER 13 + IV 16 + MAC 48 (SHA-384) + CBC padding 256 + content 16384 (sdkconfig), the same out
    TEST_ASSERT_EQUAL(16384, EDC_TLS_CONTENT_LEN);
    TEST_ASSERT_EQUAL(16717, (int)MQTT_TLS_RECORD_BUFFER_BYTES);
}
void test_tls_start_block_is_one_record_buffer_plus_a_margin_not_two() {
    TEST_ASSERT_TRUE_MESSAGE(EDC_MQTT_TLS_START_BLOCK >= MQTT_TLS_RECORD_BUFFER_BYTES + 1024, "one record buffer + allocator header/alignment + slack");
    TEST_ASSERT_TRUE_MESSAGE(EDC_MQTT_TLS_START_BLOCK < 2 * MQTT_TLS_RECORD_BUFFER_BYTES, "the two buffers are separate allocations: no need for one 33 KB hole");
    TEST_ASSERT_FALSE(mqttHeapAllowsStart(true, 90000, MQTT_TLS_RECORD_BUFFER_BYTES));   // exactly one buffer, no margin: refused
}
void test_tls_start_free_holds_a_whole_session_and_stays_above_the_shed_line() {
    TEST_ASSERT_TRUE_MESSAGE(EDC_MQTT_TLS_START_FREE >= MQTT_TLS_SESSION_BYTES + EDC_MQTT_DROP_FREE + 4096,
                             "after the session settles, free heap is still above the shed threshold: no shed right after a start");
    TEST_ASSERT_TRUE(MQTT_TLS_SESSION_BYTES >= 2 * MQTT_TLS_RECORD_BUFFER_BYTES);
}
void test_the_fragmented_heap_seen_on_the_production_unit_can_start_a_tls_session() {
    // 2026-11-28, ~1.5 h uptime after a shed: 83300 B free, largest block 21492 B. Refused with the old 24576 B rule until a power cycle.
    TEST_ASSERT_TRUE(mqttHeapAllowsStart(true, 83300, 21492));
    TEST_ASSERT_FALSE_MESSAGE(mqttHeapAllowsStart(true, 37500, 28000), "a second session never starts on the heap the first one leaves");
    TEST_ASSERT_FALSE(mqttHeapAllowsStart(true, EDC_MQTT_TLS_START_FREE - 1, 40000));
    TEST_ASSERT_FALSE(mqttHeapAllowsStart(true, 90000, EDC_MQTT_TLS_START_BLOCK - 1));
}

static MqttInputs heap(size_t freeHeap, size_t largest, bool connected) {
    MqttInputs in = ok(); in.free_heap = freeHeap; in.largest_block = largest; in.client_connected = connected;
    return in;
}
void test_mqtt_comes_back_without_a_reboot_after_a_shed_when_the_heap_recovers() {
    MqttSession s;
    s.configure(true, true);
    TEST_ASSERT_TRUE(s.tick(0, ok()) == MqttAction::Connect);
    s.connectResult(0, true, "");
    s.takeLog();
    TEST_ASSERT_TRUE(s.tick(60000, heap(37500, 28000, true)) == MqttAction::None);              // both sessions up: stays up
    const uint64_t shed = 5400000;                                                              // ~1.5 h
    TEST_ASSERT_TRUE(s.tick(shed, heap(11840, 7156, true)) == MqttAction::Disconnect);
    std::string l = s.takeLog();
    TEST_ASSERT_TRUE(has(l, "low memory") && has(l, "7156") && has(l, "11840"));                 // ONE line when shed, with the numbers
    TEST_ASSERT_EQUAL_STRING("", s.takeLog().c_str());
    TEST_ASSERT_EQUAL(1, s.stats().sheds);
    TEST_ASSERT_EQUAL(10000, s.retryInMs(shed));                                               // a long up time: the backoff starts at 10 s
    TEST_ASSERT_TRUE(s.tick(shed + 9999, heap(83300, 21492, false)) == MqttAction::None);
    TEST_ASSERT_TRUE(s.tick(shed + 10000, heap(83300, 21492, false)) == MqttAction::Connect);     // fragmented but enough: reconnects
    s.connectResult(shed + 12000, true, "");
    l = s.takeLog();
    TEST_ASSERT_TRUE_MESSAGE(has(l, "resumed after a low-memory shed"), l.c_str());               // ONE line when it resumes
    TEST_ASSERT_TRUE(has(l, "21492") && has(l, "83300"));
    TEST_ASSERT_EQUAL_STRING("", s.takeLog().c_str());
    TEST_ASSERT_TRUE(s.stats().connected);
    TEST_ASSERT_EQUAL(1, s.stats().reconnects);
    // a later ordinary reconnect does not claim to resume from a shed
    s.tick(shed + 20000000, heap(60000, 20000, false));
    s.takeLog();
    TEST_ASSERT_TRUE(s.tick(shed + 20010000, heap(83300, 21492, false)) == MqttAction::Connect);
    s.connectResult(shed + 20010000, true, "");
    l = s.takeLog();
    TEST_ASSERT_TRUE(has(l, "connected"));
    TEST_ASSERT_FALSE(has(l, "shed"));
}
void test_repeated_sheds_soon_after_resuming_back_off_instead_of_flapping() {
    MqttSession s;
    s.configure(true, true);
    uint64_t now = 0;
    const uint32_t expect[] = {10000, 20000, 40000, 80000, 160000, 300000, 300000};
    for (uint32_t d : expect) {
        TEST_ASSERT_TRUE(s.tick(now, heap(83300, 21492, false)) == MqttAction::Connect);
        s.connectResult(now, true, "");
        now += 120000;                                                                          // up 2 min: longer than the loss rule (60 s)
        TEST_ASSERT_TRUE(s.tick(now, heap(30000, 9000, true)) == MqttAction::Disconnect);       // ...but shed again: the heap cannot hold it
        TEST_ASSERT_EQUAL(d, s.retryInMs(now));
        TEST_ASSERT_TRUE(s.tick(now + d - 1, heap(83300, 21492, false)) == MqttAction::None);   // no attempt before the delay
        now += d;
    }
    TEST_ASSERT_EQUAL(7, s.stats().sheds);
}
void test_a_shed_after_a_long_stable_session_restarts_the_backoff_at_10s() {
    MqttSession s;
    s.configure(true, true);
    uint64_t now = 0;
    for (int i = 0; i < 3; i++) {                                                               // build up some backoff
        s.tick(now, ok()); s.connectResult(now, true, "");
        now += 120000;
        s.tick(now, heap(30000, 9000, true));
        now += s.retryInMs(now);
    }
    TEST_ASSERT_TRUE(s.tick(now, ok()) == MqttAction::Connect);
    s.connectResult(now, true, "");
    now += 3600000;                                                                             // an hour up: the heap held it
    s.tick(now, heap(30000, 9000, true));
    TEST_ASSERT_EQUAL(10000, s.retryInMs(now));
}
void test_no_room_for_the_record_buffers_waits_without_a_failure_and_rechecks_later() {
    MqttSession s;
    s.configure(true, true);
    TEST_ASSERT_TRUE(s.tick(0, heap(83300, 21492, false)) == MqttAction::Connect);
    s.takeLog();
    s.memoryShort(0, "low memory (no room for two 16717 B TLS record buffers; largest block 21492 B, free 83300 B)");
    TEST_ASSERT_TRUE(s.state() == MqttState::Waiting);
    TEST_ASSERT_TRUE(has(s.statusText(1), "TLS record buffers"));
    TEST_ASSERT_TRUE(has(s.takeLog(), "TLS record buffers"));
    TEST_ASSERT_TRUE_MESSAGE(s.stats().last_error.empty(), "waiting for memory is not an error");
    for (uint64_t t = 1; t < EDC_MQTT_MEMORY_RECHECK_MS; t += 1000)
        TEST_ASSERT_TRUE(s.tick(t, heap(83300, 21492, false)) == MqttAction::None);              // no probe every loop pass
    TEST_ASSERT_TRUE(s.tick(EDC_MQTT_MEMORY_RECHECK_MS, heap(83300, 21492, false)) == MqttAction::Connect);
    s.memoryShort(EDC_MQTT_MEMORY_RECHECK_MS, "low memory (no room for two 16717 B TLS record buffers; largest block 21492 B, free 83300 B)");
    TEST_ASSERT_EQUAL_STRING("", s.takeLog().c_str());                                       // the same reason again: not logged again
    TEST_ASSERT_TRUE(s.tick(2 * EDC_MQTT_MEMORY_RECHECK_MS, ok()) == MqttAction::Connect);
    s.connectResult(2 * EDC_MQTT_MEMORY_RECHECK_MS, false, "broker not reachable on TCP (timeout)");
    TEST_ASSERT_EQUAL_MESSAGE(10000, s.retryInMs(2 * EDC_MQTT_MEMORY_RECHECK_MS), "memory waits did not count as failures");
}
void test_a_recheck_delay_does_not_hold_back_wifi_or_update_handling() {
    MqttSession s;
    s.configure(true, true);
    s.tick(0, ok());
    s.memoryShort(0, "low memory (no room for two 16717 B TLS record buffers)");
    MqttInputs down = ok(); down.wifi_ok = false;
    s.tick(1000, down);
    TEST_ASSERT_TRUE(has(s.statusText(1000), "wifi"));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_publisher_emits_each_new_sample_once_newest_only);
    RUN_TEST(test_a_payload_that_does_not_fit_is_not_marked_as_sent_and_is_retried);
    RUN_TEST(test_the_epoch_is_now_minus_the_sample_age_and_absent_until_time_is_valid);
    RUN_TEST(test_default_tls_follows_the_port);
    RUN_TEST(test_stored_tls_flag_upgrade_rule);
    RUN_TEST(test_new_configs_default_to_tls_on_8883);
    RUN_TEST(test_tls_plan_verifies_the_server_name_and_is_never_insecure);
    RUN_TEST(test_no_configuration_can_make_the_plan_insecure);
    RUN_TEST(test_plain_plan_is_plain_tcp_and_says_so);
    RUN_TEST(test_topics_use_the_effective_prefix);
    RUN_TEST(test_pubsubclient_state_reasons_have_no_secrets_and_are_specific);
    RUN_TEST(test_packet_fit_accounts_for_the_mqtt_header_and_topic);
    RUN_TEST(test_the_status_gets_the_identity_when_the_packet_has_room);
    RUN_TEST(test_the_identity_is_left_out_when_it_would_not_fit_the_packet_even_if_the_buffer_has_room);
    RUN_TEST(test_no_identity_leaves_the_status_unchanged);
    RUN_TEST(test_a_product_status_inside_its_budget_always_gets_the_full_identity);
    RUN_TEST(test_buffer_is_at_least_2k_and_a_single_small_allocation);
    RUN_TEST(test_backoff_is_exponential_from_10s_to_5min);
    RUN_TEST(test_heap_start_thresholds_tls_is_stricter_than_plain);
    RUN_TEST(test_heap_drop_thresholds_and_hysteresis);
    RUN_TEST(test_the_tunnel_and_the_mcp_guard_win_mqtt_is_shed_first);
    RUN_TEST(test_session_off_when_disabled);
    RUN_TEST(test_session_connects_when_everything_is_in_order_and_goes_up);
    RUN_TEST(test_failure_backs_off_exponentially_and_logs_each_reason_once);
    RUN_TEST(test_a_stable_connection_resets_the_backoff);
    RUN_TEST(test_connection_loss_after_a_long_up_time_restarts_the_backoff_and_counts_a_reconnect);
    RUN_TEST(test_flapping_connection_keeps_backing_off);
    RUN_TEST(test_low_memory_blocks_the_start_without_counting_as_a_failure_and_logs_once);
    RUN_TEST(test_low_memory_drops_a_running_connection_and_backs_off);
    RUN_TEST(test_tls_waits_for_valid_time_but_plain_does_not);
    RUN_TEST(test_tls_waits_for_the_tunnel_to_settle_first);
    RUN_TEST(test_wifi_loss_disconnects_without_a_failure);
    RUN_TEST(test_ota_hold_pauses_mqtt_without_counting_a_failure_and_resumes_after_release);
    RUN_TEST(test_ota_hold_wins_over_a_fresh_connect_and_over_backoff);
    RUN_TEST(test_disabling_while_up_disconnects);
    RUN_TEST(test_publish_counters_published_and_dropped);
    RUN_TEST(test_stats_carry_enabled_tls_and_last_error);
    RUN_TEST(test_last_error_is_bounded);
    RUN_TEST(test_sample_epoch_is_derived_from_now_minus_age);
    RUN_TEST(test_the_tls_record_buffer_is_what_mbedtls_allocates_on_this_framework);
    RUN_TEST(test_tls_start_block_is_one_record_buffer_plus_a_margin_not_two);
    RUN_TEST(test_tls_start_free_holds_a_whole_session_and_stays_above_the_shed_line);
    RUN_TEST(test_the_fragmented_heap_seen_on_the_production_unit_can_start_a_tls_session);
    RUN_TEST(test_mqtt_comes_back_without_a_reboot_after_a_shed_when_the_heap_recovers);
    RUN_TEST(test_repeated_sheds_soon_after_resuming_back_off_instead_of_flapping);
    RUN_TEST(test_a_shed_after_a_long_stable_session_restarts_the_backoff_at_10s);
    RUN_TEST(test_no_room_for_the_record_buffers_waits_without_a_failure_and_rechecks_later);
    RUN_TEST(test_a_recheck_delay_does_not_hold_back_wifi_or_update_handling);
    return UNITY_END();
}
