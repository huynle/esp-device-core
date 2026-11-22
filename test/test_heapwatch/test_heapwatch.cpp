// Heap watermark and the MQTT shed counter.
#include <unity.h>
#include <ArduinoJson.h>
#include <fstream>
#include <sstream>
#include <string>
#include "edc/heap_watch.h"
#include "edc/mqtt_logic.h"
#include "edc/platform_info.h"

void setUp() {}
void tearDown() {}
static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

// ---- HeapWatch
void test_heapwatch_starts_unknown() {
    HeapWatch w;
    TEST_ASSERT_FALSE(w.hasSample());
    TEST_ASSERT_EQUAL(0, w.minLargestBlock());
    TEST_ASSERT_EQUAL(0, w.minFree());
}
void test_heapwatch_tracks_the_smallest_largest_block_and_smallest_free() {
    HeapWatch w;
    w.sample(38000, 28000);
    TEST_ASSERT_TRUE(w.hasSample());
    TEST_ASSERT_EQUAL(28000, w.minLargestBlock());
    w.sample(40000, 30000);                       // better values never raise the minimum
    TEST_ASSERT_EQUAL(28000, w.minLargestBlock());
    TEST_ASSERT_EQUAL(38000, w.minFree());
    w.sample(21300, 9000);                        // a dip is remembered
    w.sample(90000, 70000);                       // and survives recovery
    TEST_ASSERT_EQUAL(9000, w.minLargestBlock());
    TEST_ASSERT_EQUAL(21300, w.minFree());
}
void test_heapwatch_zero_block_is_a_real_minimum_not_unknown() {
    HeapWatch w;
    w.sample(50000, 40000);
    w.sample(100, 0);
    TEST_ASSERT_EQUAL(0, w.minLargestBlock());
    TEST_ASSERT_TRUE(w.hasSample());
    w.sample(90000, 80000);
    TEST_ASSERT_EQUAL(0, w.minLargestBlock());    // 0 stays: it was observed
}
void test_heapwatch_first_sample_sets_the_minimum_even_if_huge() {
    HeapWatch w;
    w.sample(4000000000u, 4000000000u);
    TEST_ASSERT_EQUAL(4000000000u, w.minLargestBlock());
}

// ---- MQTT sheds
static MqttInputs ok() {
    MqttInputs in; in.wifi_ok = true; in.time_valid = true; in.tunnel_settled = true; in.free_heap = 90000; in.largest_block = 40000;
    return in;
}
void test_mqtt_sheds_counts_only_low_memory_drops_of_a_running_session() {
    MqttSession s;
    s.configure(true, true);
    TEST_ASSERT_EQUAL(0, s.stats().sheds);
    s.tick(0, ok()); s.connectResult(0, true, "");
    MqttInputs low = ok(); low.client_connected = true; low.free_heap = EDC_MQTT_DROP_FREE - 1;
    TEST_ASSERT_TRUE(s.tick(100000, low) == MqttAction::Disconnect);
    TEST_ASSERT_EQUAL(1, s.stats().sheds);
    // waiting for memory before a start is NOT a shed
    MqttSession w;
    w.configure(true, true);
    MqttInputs tight = ok(); tight.largest_block = EDC_MQTT_TLS_START_BLOCK - 1;
    w.tick(0, tight); w.tick(1000, tight);
    TEST_ASSERT_EQUAL(0, w.stats().sheds);
    // neither is a connection loss, a connect failure or WiFi loss
    MqttSession f;
    f.configure(true, true);
    f.tick(0, ok()); f.connectResult(0, false, "x");
    TEST_ASSERT_EQUAL(0, f.stats().sheds);
    f.tick(10000, ok()); f.connectResult(10000, true, "");
    MqttInputs lost = ok(); lost.client_connected = false;
    f.tick(200000, lost);
    TEST_ASSERT_EQUAL(0, f.stats().sheds);
}
void test_mqtt_sheds_accumulate_across_reconnects() {
    MqttSession s;
    s.configure(true, true);
    uint64_t now = 0;
    for (int i = 1; i <= 3; i++) {
        s.tick(now, ok());
        while (s.state() != MqttState::Connecting) { now += 10000; s.tick(now, ok()); }
        s.connectResult(now, true, "");
        MqttInputs low = ok(); low.client_connected = true; low.largest_block = EDC_MQTT_DROP_BLOCK - 1;
        now += 100000;
        s.tick(now, low);
        TEST_ASSERT_EQUAL(i, s.stats().sheds);
        now += 400000;
    }
}

// ---- device info
class P : public IPlatformInfo {
public:
    PlatformInfo get() override {
        PlatformInfo p;
        p.heap_free = 38000; p.heap_min_free = 17200; p.heap_largest_block = 28000; p.heap_min_largest_block = 21000;
        p.mqtt.enabled = true; p.mqtt.sheds = 3;
        return p;
    }
};

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_heapwatch_starts_unknown);
    RUN_TEST(test_heapwatch_tracks_the_smallest_largest_block_and_smallest_free);
    RUN_TEST(test_heapwatch_zero_block_is_a_real_minimum_not_unknown);
    RUN_TEST(test_heapwatch_first_sample_sets_the_minimum_even_if_huge);
    RUN_TEST(test_mqtt_sheds_counts_only_low_memory_drops_of_a_running_session);
    RUN_TEST(test_mqtt_sheds_accumulate_across_reconnects);
    return UNITY_END();
}
