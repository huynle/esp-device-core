// The crash record (edc/crash_record.h): sealed with magic + CRC in "RTC memory" (a plain struct here, the fake of RTC_NOINIT_ATTR), read once
// at the next boot together with the reset reason, then cleared; its JSON forms and the console line.
#include <unity.h>
#include <ArduinoJson.h>
#include <cstring>
#include <string>
#include "edc/crash_record.h"

void setUp() {}
void tearDown() {}

static CrashRecord garbage() {                                         // what RTC memory holds after a power-on: anything
    CrashRecord r;
    uint8_t* p = (uint8_t*)&r;
    for (size_t i = 0; i < sizeof r; i++) p[i] = (uint8_t)(i * 37 + 11);
    return r;
}
static const uint32_t kBt[] = {0x42001234, 0x42005678, 0x4200abcd, 0x40380010, 0x42000100, 0x42000200, 0x42000300, 0x42000400, 0x42000500, 0x42000600};
static CrashCapture panicCapture() {
    CrashCapture c;
    c.exc = "LoadProhibited";
    c.pc = 0x42001234; c.has_pc = true;
    c.addr = 0x00000000; c.cause = 5; c.has_regs = true;
    c.core = 1;
    c.arch = CrashArch::RiscV;
    c.bt = kBt; c.bt_len = 3;
    c.uptime_s = 1234;
    c.fw = "0.4.0";
    return c;
}
static JsonDocument parse(const char* s, size_t n) {
    JsonDocument d;
    TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, s, n), s);
    return d;
}

// ================================================================ the record
void test_a_written_record_is_valid_and_garbage_is_not() {
    CrashRecord r = garbage();
    TEST_ASSERT_FALSE(crashRecordValid(r));
    crashRecordWrite(r, panicCapture());
    TEST_ASSERT_TRUE(crashRecordValid(r));
    TEST_ASSERT_EQUAL_HEX32(CRASH_MAGIC, r.magic);
    TEST_ASSERT_EQUAL(sizeof(CrashRecord), r.size);
    TEST_ASSERT_EQUAL(crashRecordCrc(r), r.crc);
}
void test_any_flipped_byte_or_another_layout_invalidates_the_record() {
    CrashRecord r;
    crashRecordWrite(r, panicCapture());
    for (size_t i = 0; i < sizeof r; i++) {
        CrashRecord x = r;
        ((uint8_t*)&x)[i] ^= 0x10;
        TEST_ASSERT_FALSE_MESSAGE(crashRecordValid(x), std::to_string(i).c_str());
    }
    CrashRecord v = r;
    v.version = CRASH_VERSION + 1;
    v.crc = crashRecordCrc(v);
    TEST_ASSERT_FALSE_MESSAGE(crashRecordValid(v), "a record of another version is not read");
    CrashRecord s = r;
    s.size = (uint16_t)(sizeof(CrashRecord) + 4);
    s.crc = crashRecordCrc(s);
    TEST_ASSERT_FALSE(crashRecordValid(s));
}
void test_clear_invalidates() {
    CrashRecord r;
    crashRecordWrite(r, panicCapture());
    crashRecordClear(r);
    TEST_ASSERT_FALSE(crashRecordValid(r));
}
void test_strings_are_cut_and_made_safe_and_the_backtrace_is_capped() {
    CrashCapture c = panicCapture();
    c.exc = "a \"quoted\" \\ exception text that is far too long to be kept";
    c.fw = "1.2.3-a-very-long-prerelease-tag+build";
    c.bt_len = 10;
    CrashRecord r;
    crashRecordWrite(r, c);
    TEST_ASSERT_EQUAL(CRASH_EXC_MAX - 1, strlen(r.exc));
    TEST_ASSERT_NULL(strchr(r.exc, '"'));
    TEST_ASSERT_NULL(strchr(r.exc, '\\'));
    TEST_ASSERT_EQUAL(CRASH_FW_MAX - 1, strlen(r.fw));
    TEST_ASSERT_EQUAL(CRASH_BT_MAX, r.bt_len);
    TEST_ASSERT_TRUE(r.flags & CRASH_BT_MORE);                          // more frames than kept
    c.exc = nullptr; c.fw = nullptr; c.bt = nullptr; c.bt_len = 4;
    crashRecordWrite(r, c);
    TEST_ASSERT_TRUE(crashRecordValid(r));
    TEST_ASSERT_EQUAL_STRING("", r.exc);
    TEST_ASSERT_EQUAL(0, r.bt_len);
}

// ================================================================ the next boot
void test_the_crash_is_reported_once_and_then_the_record_is_gone() {
    CrashRecord rtc = garbage();
    crashRecordWrite(rtc, panicCapture());
    CrashReport a = crashReportFromBoot(rtc, "panic");
    TEST_ASSERT_TRUE(a.present);
    TEST_ASSERT_TRUE(a.has_record);
    TEST_ASSERT_EQUAL_STRING("panic", a.reason.c_str());
    TEST_ASSERT_EQUAL_STRING("LoadProhibited", a.exc.c_str());
    TEST_ASSERT_EQUAL_HEX32(0x42001234, a.pc);
    TEST_ASSERT_EQUAL(5, a.cause);
    TEST_ASSERT_EQUAL(3, a.bt_len);
    TEST_ASSERT_EQUAL_HEX32(0x4200abcd, a.bt[2]);
    TEST_ASSERT_EQUAL(1234, a.uptime_s);
    TEST_ASSERT_EQUAL_STRING("0.4.0", a.fw.c_str());
    TEST_ASSERT_FALSE_MESSAGE(crashRecordValid(rtc), "consumed");
    CrashReport b = crashReportFromBoot(rtc, "software");               // the boot after that: nothing
    TEST_ASSERT_FALSE(b.present);
}
void test_a_watchdog_reset_without_a_record_is_still_reported() {
    for (const char* why : {"task-watchdog", "interrupt-watchdog", "other-watchdog", "panic"}) {
        CrashRecord rtc = garbage();
        CrashReport r = crashReportFromBoot(rtc, why);
        TEST_ASSERT_TRUE_MESSAGE(r.present, why);
        TEST_ASSERT_FALSE_MESSAGE(r.has_record, why);
        TEST_ASSERT_EQUAL_STRING(why, r.reason.c_str());
    }
}
void test_ordinary_resets_report_nothing() {
    for (const char* why : {"power-on", "software", "external-pin", "deep-sleep", "brownout", "unknown", ""}) {
        CrashRecord rtc = garbage();
        TEST_ASSERT_FALSE_MESSAGE(crashReportFromBoot(rtc, why).present, why);
        TEST_ASSERT_FALSE_MESSAGE(crashResetIsCrash(why), why);
    }
    CrashRecord rtc = garbage();
    TEST_ASSERT_FALSE(crashReportFromBoot(rtc, nullptr).present);
}
void test_a_valid_record_is_reported_whatever_the_reset_reason_says() {
    CrashRecord rtc;
    crashRecordWrite(rtc, panicCapture());
    CrashReport r = crashReportFromBoot(rtc, "external-pin");          // e.g. the reset button during the panic print delay
    TEST_ASSERT_TRUE(r.present);
    TEST_ASSERT_TRUE(r.has_record);
    TEST_ASSERT_EQUAL_STRING("external-pin", r.reason.c_str());
}

// ================================================================ JSON and the console line
void test_no_crash_is_null_everywhere() {
    CrashReport none;
    char b[CRASH_JSON_MAX_BYTES];
    TEST_ASSERT_EQUAL(4, crashReportJson(none, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("null", b);
    TEST_ASSERT_EQUAL(4, crashReportSummaryJson(none, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("null", b);
    TEST_ASSERT_EQUAL_STRING("none", crashReportLine(none).c_str());
}
void test_the_full_json_has_every_key() {
    CrashRecord rtc;
    crashRecordWrite(rtc, panicCapture());
    const CrashReport r = crashReportFromBoot(rtc, "panic");
    char b[CRASH_JSON_MAX_BYTES];
    const size_t n = crashReportJson(r, b, sizeof b);
    TEST_ASSERT_EQUAL(strlen(b), n);
    TEST_MESSAGE(b);
    JsonDocument d = parse(b, n);
    TEST_ASSERT_EQUAL_STRING("panic", d["reason"]);
    TEST_ASSERT_EQUAL_STRING("LoadProhibited", d["exc"]);
    TEST_ASSERT_EQUAL(1, d["core"].as<int>());
    TEST_ASSERT_EQUAL_STRING("0x42001234", d["pc"]);
    TEST_ASSERT_EQUAL_STRING("0x00000000", d["addr"]);
    TEST_ASSERT_EQUAL(5, d["cause"].as<int>());
    TEST_ASSERT_EQUAL(3, d["bt"].size());
    TEST_ASSERT_EQUAL_STRING("0x42005678", d["bt"][1]);
    TEST_ASSERT_FALSE(d["bt_more"].as<bool>());
    TEST_ASSERT_EQUAL(1234, d["uptime_s"].as<int>());
    TEST_ASSERT_EQUAL_STRING("0.4.0", d["fw"]);
    TEST_ASSERT_EQUAL(11, d.as<JsonObject>().size());
}
void test_without_a_record_only_the_reason_is_known() {
    CrashRecord rtc = garbage();
    const CrashReport r = crashReportFromBoot(rtc, "task-watchdog");
    char b[CRASH_JSON_MAX_BYTES];
    JsonDocument d = parse(b, crashReportJson(r, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("task-watchdog", d["reason"]);
    TEST_ASSERT_EQUAL(11, d.as<JsonObject>().size());
    for (const char* k : {"exc", "core", "pc", "addr", "cause", "uptime_s", "fw"}) TEST_ASSERT_TRUE_MESSAGE(d[k].isNull(), k);
    TEST_ASSERT_EQUAL(0, d["bt"].size());
    JsonDocument s = parse(b, crashReportSummaryJson(r, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("task-watchdog", s["reason"]);
    TEST_ASSERT_TRUE(s["pc"].isNull());
    TEST_ASSERT_TRUE(s["exc"].isNull());
    TEST_ASSERT_EQUAL_STRING("task-watchdog", crashReportLine(r).c_str());
}
void test_registers_that_could_not_be_read_are_null() {
    CrashCapture c = panicCapture();
    c.has_regs = false;
    CrashRecord rtc;
    crashRecordWrite(rtc, c);
    const CrashReport r = crashReportFromBoot(rtc, "panic");
    char b[CRASH_JSON_MAX_BYTES];
    JsonDocument d = parse(b, crashReportJson(r, b, sizeof b));
    TEST_ASSERT_TRUE(d["addr"].isNull());
    TEST_ASSERT_TRUE(d["cause"].isNull());
    TEST_ASSERT_EQUAL_STRING("0x42001234", d["pc"]);
}
void test_the_summary_is_reason_exc_and_pc() {
    CrashRecord rtc;
    crashRecordWrite(rtc, panicCapture());
    const CrashReport r = crashReportFromBoot(rtc, "panic");
    char b[CRASH_SUMMARY_MAX_BYTES];
    const size_t n = crashReportSummaryJson(r, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING("{\"reason\":\"panic\",\"exc\":\"LoadProhibited\",\"pc\":\"0x42001234\"}", b);
    TEST_ASSERT_EQUAL(strlen(b), n);
}
void test_the_console_line() {
    CrashRecord rtc;
    crashRecordWrite(rtc, panicCapture());
    const CrashReport r = crashReportFromBoot(rtc, "panic");
    TEST_ASSERT_EQUAL_STRING("panic exc=LoadProhibited core=1 pc=0x42001234 addr=0x00000000 cause=5 bt=0x42001234,0x42005678,0x4200abcd uptime=1234s fw=0.4.0",
                             crashReportLine(r).c_str());
}
void test_the_worst_case_fits_the_documented_bounds_and_a_short_buffer_gives_zero() {
    CrashCapture c = panicCapture();
    c.exc = "an exception text that is far too long to be kept whole";
    c.fw = "1.2.3-a-very-long-prerelease-tag+build";
    c.pc = c.addr = c.cause = 0xFFFFFFFF;
    c.uptime_s = 0xFFFFFFFF;
    c.core = 255;
    c.bt = kBt; c.bt_len = 10;
    CrashRecord rtc;
    crashRecordWrite(rtc, c);
    const CrashReport r = crashReportFromBoot(rtc, "interrupt-watchdog-xx");   // longer than any real name: cut to CRASH_REASON_MAX - 1
    char b[1024];
    const size_t n = crashReportJson(r, b, sizeof b);
    const size_t m = crashReportSummaryJson(r, b + 512, 512);
    char msg[120];
    snprintf(msg, sizeof msg, "worst case: full %zu B (bound %zu), summary %zu B (bound %zu)", n, CRASH_JSON_MAX_BYTES, m, CRASH_SUMMARY_MAX_BYTES);
    TEST_MESSAGE(msg);
    TEST_ASSERT_TRUE_MESSAGE(n > 0 && n < CRASH_JSON_MAX_BYTES, msg);            // < : room for the NUL
    TEST_ASSERT_TRUE_MESSAGE(m > 0 && m < CRASH_SUMMARY_MAX_BYTES, msg);
    parse(b, n);
    parse(b + 512, m);
    TEST_ASSERT_TRUE(parse(b, n)["bt_more"].as<bool>());
    TEST_ASSERT_EQUAL(0, crashReportJson(r, b, n));                              // no room for the NUL: nothing
    TEST_ASSERT_EQUAL(0, crashReportSummaryJson(r, b, 10));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_a_written_record_is_valid_and_garbage_is_not);
    RUN_TEST(test_any_flipped_byte_or_another_layout_invalidates_the_record);
    RUN_TEST(test_clear_invalidates);
    RUN_TEST(test_strings_are_cut_and_made_safe_and_the_backtrace_is_capped);
    RUN_TEST(test_the_crash_is_reported_once_and_then_the_record_is_gone);
    RUN_TEST(test_a_watchdog_reset_without_a_record_is_still_reported);
    RUN_TEST(test_ordinary_resets_report_nothing);
    RUN_TEST(test_a_valid_record_is_reported_whatever_the_reset_reason_says);
    RUN_TEST(test_no_crash_is_null_everywhere);
    RUN_TEST(test_the_full_json_has_every_key);
    RUN_TEST(test_without_a_record_only_the_reason_is_known);
    RUN_TEST(test_registers_that_could_not_be_read_are_null);
    RUN_TEST(test_the_summary_is_reason_exc_and_pc);
    RUN_TEST(test_the_console_line);
    RUN_TEST(test_the_worst_case_fits_the_documented_bounds_and_a_short_buffer_gives_zero);
    return UNITY_END();
}
