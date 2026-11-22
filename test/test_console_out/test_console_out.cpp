// Chunked console writer against a model of the 256-byte USB-CDC TX ring (a long reply used to lose its tail on a real ESP32-C3: the
// driver gives up after a few failed waits when the write timeout is 0). Pure logic.
#include <unity.h>
#include <algorithm>
#include <cstring>
#include <string>
#include "edc/console_out.h"

void setUp() {}
void tearDown() {}
static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

// ================================================================ a model of the HWCDC TX ring
// capacity 256; the host drains `drainPerWait` bytes every wait(); `connected` false = no terminal (the driver then never blocks and
// replaces old data FIFO-style, so nothing can be "lost to us").
struct FakeCdc : IConsoleSink {
    size_t cap = CDC_TX_RING_BYTES, used = 0, drainPerWait = 64;
    bool isConnected = true;
    bool hostStalled = false;               // terminal attached but not reading
    uint64_t clock = 0;
    std::string received;                   // what the host terminal actually got
    size_t waits = 0;
    size_t space() override { return cap - used; }
    size_t write(const uint8_t* p, size_t n) override {
        n = std::min(n, space());
        received.append((const char*)p, n);
        used += n;
        return n;
    }
    void wait() override {
        waits++;
        clock += 1;
        if (!hostStalled) used -= std::min(used, drainPerWait);
    }
    uint64_t nowMs() override { return clock; }
    bool connected() override { return isConnected; }
};
// The OLD behaviour: HWCDC::write with tx_timeout 0 = enqueue what fits right now, drop the rest.
static std::string legacyWrite(const std::string& s) {
    FakeCdc c;
    c.write((const uint8_t*)s.data(), s.size());
    return c.received;
}
// ~900 characters, like the longest console reply of a device (a `show` of every setting)
static std::string longText() {
    std::string s;
    for (int i = 0; i < 24; i++) s += "setting_number_" + std::to_string(i) + " = some value that is long enough to matter\n";
    return s;
}

void test_the_old_zero_timeout_write_reproduces_the_real_device_symptom() {
    std::string text = longText();
    std::string got = legacyWrite(text);
    TEST_ASSERT_EQUAL(CDC_TX_RING_BYTES, got.size());
    TEST_ASSERT_TRUE(has(got, "setting_number_0 = "));                         // the start arrives ...
    TEST_ASSERT_FALSE(has(got, "setting_number_23"));                          // ... the tail is silently gone
}
void test_chunked_writer_delivers_everything_through_a_256_byte_ring() {
    for (size_t drain : {(size_t)1, (size_t)8, (size_t)64, (size_t)256}) {
        FakeCdc c;
        c.drainPerWait = drain;
        std::string text = longText();
        size_t n = consoleWriteAll(c, text.data(), text.size());
        TEST_ASSERT_EQUAL(text.size(), n);
        while (c.used) c.wait();                                               // let the host drain the tail
        TEST_ASSERT_TRUE_MESSAGE(c.received == text, "host must receive the exact bytes, in order");
    }
}
void test_chunked_writer_uses_small_chunks() {
    struct Spy : FakeCdc {
        size_t maxWrite = 0;
        size_t write(const uint8_t* p, size_t n) override { maxWrite = std::max(maxWrite, n); return FakeCdc::write(p, n); }
    } c;
    std::string text = longText();
    consoleWriteAll(c, text.data(), text.size());
    TEST_ASSERT_TRUE(c.maxWrite <= CONSOLE_CHUNK_BYTES);
    TEST_ASSERT_TRUE(CONSOLE_CHUNK_BYTES <= CDC_TX_RING_BYTES / 2);
}
void test_help_sized_output_also_goes_through() {
    std::string big;
    for (int i = 0; i < 40; i++) big += "line " + std::to_string(i) + " of a long help text with some words in it\n";
    TEST_ASSERT_TRUE(big.size() > 1500);
    FakeCdc c;
    c.drainPerWait = 16;
    TEST_ASSERT_EQUAL(big.size(), consoleWriteAll(c, big.data(), big.size()));
    while (c.used) c.wait();
    TEST_ASSERT_TRUE(c.received == big);
}
void test_short_output_needs_no_waiting() {
    FakeCdc c;
    TEST_ASSERT_EQUAL(5, consoleWriteAll(c, "hello", 5));
    TEST_ASSERT_EQUAL(0, c.waits);
    TEST_ASSERT_EQUAL_STRING("hello", c.received.c_str());
}
void test_no_terminal_never_blocks_and_never_waits() {
    FakeCdc c;
    c.isConnected = false;
    c.hostStalled = true;                                                      // would block forever if it waited
    std::string text = longText();
    TEST_ASSERT_EQUAL(text.size(), consoleWriteAll(c, text.data(), text.size()));
    TEST_ASSERT_EQUAL(0, c.waits);
}
void test_a_stalled_terminal_costs_at_most_the_stall_limit_then_the_rest_is_dropped() {
    FakeCdc c;
    c.hostStalled = true;                                                      // plugged in but not reading
    std::string text = longText();
    size_t n = consoleWriteAll(c, text.data(), text.size());
    TEST_ASSERT_TRUE_MESSAGE(n < text.size(), "gives up on the rest");
    TEST_ASSERT_TRUE(n >= CDC_TX_RING_BYTES - CONSOLE_CHUNK_BYTES);            // it still filled the ring
    TEST_ASSERT_TRUE_MESSAGE(c.clock <= CONSOLE_STALL_MS + 2, "bounded: the main loop (lease, Modbus polling) is not held up for long");
    TEST_ASSERT_TRUE(CONSOLE_STALL_MS <= 100);
}
void test_progress_resets_the_stall_timer_so_a_slow_but_alive_terminal_gets_everything() {
    FakeCdc c;
    c.drainPerWait = 2;                                                        // 2 bytes per ms: slow, but moving
    std::string text = longText();
    TEST_ASSERT_EQUAL(text.size(), consoleWriteAll(c, text.data(), text.size()));
    TEST_ASSERT_TRUE(c.clock > CONSOLE_STALL_MS);                              // total time exceeded the stall limit; progress kept it alive
}
void test_empty_and_null_are_harmless() {
    FakeCdc c;
    TEST_ASSERT_EQUAL(0, consoleWriteAll(c, "", 0));
    TEST_ASSERT_EQUAL(0, consoleWriteAll(c, nullptr, 0));
    TEST_ASSERT_EQUAL(0, c.waits);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_the_old_zero_timeout_write_reproduces_the_real_device_symptom);
    RUN_TEST(test_chunked_writer_delivers_everything_through_a_256_byte_ring);
    RUN_TEST(test_chunked_writer_uses_small_chunks);
    RUN_TEST(test_help_sized_output_also_goes_through);
    RUN_TEST(test_short_output_needs_no_waiting);
    RUN_TEST(test_no_terminal_never_blocks_and_never_waits);
    RUN_TEST(test_a_stalled_terminal_costs_at_most_the_stall_limit_then_the_rest_is_dropped);
    RUN_TEST(test_progress_resets_the_stall_timer_so_a_slow_but_alive_terminal_gets_everything);
    RUN_TEST(test_empty_and_null_are_harmless);
    return UNITY_END();
}
