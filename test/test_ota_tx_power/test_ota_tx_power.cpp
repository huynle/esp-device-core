// The OTA TX power guard: while a pull OTA download / verify runs, the WiFi TX power is lowered to ProductProfile::ota_tx_power_dbm and
// the previous value is restored on every way out. The dBm -> Arduino WIFI_POWER_* mapping, the guard itself against a fake radio, and the
// guard driven by OtaService through every exit path (success, failure, timeout, refusal, a failed start).
#include <unity.h>
#include <string>
#include <vector>
#include "../test_ota_service/fake_ota.h"
#include "edc/config_registry.h"
#include "edc/ota_tx_power.h"

void setUp() {}
void tearDown() {}

struct FakeRadio : IWifiTxPower {
    int8_t q = 78;                 // quarter dBm, like esp_wifi_get_max_tx_power (19.5 dBm)
    bool readOk = true, writeOk = true;
    std::vector<int> writes;
    bool read(int8_t& out) override { if (!readOk) return false; out = q; return true; }
    bool write(int8_t v) override { writes.push_back(v); if (!writeOk) return false; q = v; return true; }
};
struct Lines {
    std::vector<std::string> l;
    std::function<void(const char*)> fn() { return [this](const char* s) { l.push_back(s); }; }
};

// ---------------------------------------------------------------- mapping
void test_dbm_maps_to_the_highest_valid_level_not_above_it() {
    TEST_ASSERT_EQUAL(44, otaTxPowerLevel(11));     // WIFI_POWER_11dBm
    TEST_ASSERT_EQUAL(84, otaTxPowerLevel(21));
    TEST_ASSERT_EQUAL(80, otaTxPowerLevel(20));
    TEST_ASSERT_EQUAL(52, otaTxPowerLevel(14));     // 13 dBm: never above the request
    TEST_ASSERT_EQUAL(34, otaTxPowerLevel(10));     // 8.5
    TEST_ASSERT_EQUAL(28, otaTxPowerLevel(7));
    TEST_ASSERT_EQUAL(20, otaTxPowerLevel(5));
    TEST_ASSERT_EQUAL(8, otaTxPowerLevel(2));
    TEST_ASSERT_EQUAL(8, otaTxPowerLevel(1));       // clamped up to the lowest level ESP-IDF accepts (2 dBm)
    TEST_ASSERT_EQUAL(84, otaTxPowerLevel(30));     // clamped down to 21
    TEST_ASSERT_EQUAL(84, otaTxPowerLevel(255));
    TEST_ASSERT_EQUAL(0, otaTxPowerLevel(0));       // 0: the feature is off
}
void test_quarter_dbm_is_formatted_without_trailing_zeros() {
    char b[12];
    TEST_ASSERT_EQUAL_STRING("19.5", otaTxPowerText(78, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("11", otaTxPowerText(44, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("8.5", otaTxPowerText(34, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("20.25", otaTxPowerText(81, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("20.75", otaTxPowerText(83, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("-1", otaTxPowerText(-4, b, sizeof b));
}
void test_the_profile_default_is_11_dbm() {
    ProductProfile p;
    TEST_ASSERT_EQUAL(11, p.ota_tx_power_dbm);
}

// ---------------------------------------------------------------- the guard
void test_the_guard_lowers_for_the_download_and_restores_the_value_it_read() {
    FakeRadio r; Lines out;
    OtaTxPowerGuard g(r, 11, out.fn());
    g.downloadStarting();
    TEST_ASSERT_EQUAL(44, r.q);
    TEST_ASSERT_TRUE(g.lowered());
    g.downloadEnded();
    TEST_ASSERT_EQUAL(78, r.q);
    TEST_ASSERT_FALSE(g.lowered());
    TEST_ASSERT_EQUAL(2, (int)r.writes.size());
    TEST_ASSERT_EQUAL(2, (int)out.l.size());
    TEST_ASSERT_EQUAL_STRING("[ota] wifi tx power 11 dBm for the download (was 19.5 dBm)", out.l[0].c_str());
    TEST_ASSERT_EQUAL_STRING("[ota] wifi tx power restored to 19.5 dBm", out.l[1].c_str());
}
void test_the_guard_is_edge_safe() {
    FakeRadio r; Lines out;
    OtaTxPowerGuard g(r, 11, out.fn());
    g.downloadEnded();                              // ended without a start: nothing
    TEST_ASSERT_EQUAL(0, (int)r.writes.size());
    g.downloadStarting();
    g.downloadStarting();                           // a second start must not read the LOWERED value as the one to restore
    g.downloadEnded();
    g.downloadEnded();
    TEST_ASSERT_EQUAL(78, r.q);
    TEST_ASSERT_EQUAL(2, (int)r.writes.size());
}
void test_zero_switches_the_feature_off() {
    FakeRadio r; Lines out;
    OtaTxPowerGuard g(r, 0, out.fn());
    g.downloadStarting();
    g.downloadEnded();
    TEST_ASSERT_EQUAL(0, (int)r.writes.size());
    TEST_ASSERT_EQUAL(0, (int)out.l.size());
}
void test_the_guard_never_raises_the_power() {
    FakeRadio r; Lines out;
    r.q = 34;                                       // the product already runs at 8.5 dBm
    OtaTxPowerGuard g(r, 11, out.fn());
    g.downloadStarting();
    g.downloadEnded();
    TEST_ASSERT_EQUAL(0, (int)r.writes.size());
    TEST_ASSERT_EQUAL(34, r.q);
    TEST_ASSERT_EQUAL(1, (int)out.l.size());
    TEST_ASSERT_EQUAL_STRING("[ota] wifi tx power stays 8.5 dBm for the download (at or below 11 dBm)", out.l[0].c_str());
}
void test_an_unreadable_power_is_left_alone() {
    FakeRadio r; Lines out;
    r.readOk = false;
    OtaTxPowerGuard g(r, 11, out.fn());
    g.downloadStarting();
    g.downloadEnded();
    TEST_ASSERT_EQUAL_MESSAGE(0, (int)r.writes.size(), "nothing to restore to: never lower what cannot be put back");
    TEST_ASSERT_EQUAL_STRING("[ota] wifi tx power unchanged for the download: could not read it", out.l[0].c_str());
}
void test_a_failed_write_is_reported_and_nothing_is_restored() {
    FakeRadio r; Lines out;
    r.writeOk = false;
    OtaTxPowerGuard g(r, 11, out.fn());
    g.downloadStarting();
    TEST_ASSERT_FALSE(g.lowered());
    g.downloadEnded();
    TEST_ASSERT_EQUAL(1, (int)r.writes.size());
    TEST_ASSERT_EQUAL_STRING("[ota] wifi tx power unchanged for the download: could not set 11 dBm", out.l[0].c_str());
}
void test_a_failed_restore_is_reported() {
    FakeRadio r; Lines out;
    OtaTxPowerGuard g(r, 11, out.fn());
    g.downloadStarting();
    r.writeOk = false;
    g.downloadEnded();
    TEST_ASSERT_FALSE(g.lowered());
    TEST_ASSERT_EQUAL_STRING("[ota] wifi tx power: could not restore 19.5 dBm", out.l.back().c_str());
}
void test_a_null_log_is_fine() {
    FakeRadio r;
    OtaTxPowerGuard g(r, 11, nullptr);
    g.downloadStarting();
    g.downloadEnded();
    TEST_ASSERT_EQUAL(78, r.q);
}

// ---------------------------------------------------------------- driven by OtaService
struct Host : IOtaHost {
    void mqttHold(bool) override {}
    bool wifiUp() override { return true; }
};
struct Policy : IOtaPolicy, fota::IDeviceHooks {
    bool allow = true;
    bool canUpdateNow(char* why, size_t cap) override { if (why && cap) why[0] = 0; return allow; }
    const char* selfTestWaitingFor() const override { return ""; }
    void onBeforeUpdate() override {}
    fota::SelfTest selfTest() override { return fota::SelfTest::pass; }
};
struct Rig {
    FakeRadio radio;
    Lines out;
    Host host;
    Policy policy;
    FakeOtaEngine eng;
    OtaService svc;
    OtaTxPowerGuard guard;
    int8_t qDuringUpdateCall = 0;
    Rig() : svc(eng, host, policy, "stable"), guard(radio, 11, out.fn()) {
        eng.hooks = &policy;
        eng.onCall = [this](const char* c) { if (std::string(c) == "update") qDuringUpdateCall = radio.q; };
        svc.setDownloadWatcher(&guard);
        svc.begin(0);
    }
    void start() {
        TEST_ASSERT_TRUE(svc.check().ok);
        TEST_ASSERT_TRUE(svc.update("0.4.1").ok);
        svc.tick(1);
    }
};
void test_the_service_lowers_before_the_download_connects() {
    Rig r;
    r.start();
    TEST_ASSERT_EQUAL_MESSAGE(44, r.qDuringUpdateCall, "lowered before the engine opens the download's TLS session");
    TEST_ASSERT_EQUAL(44, r.radio.q);
    r.eng.state = fota::State::verifying;
    r.svc.tick(2);
    TEST_ASSERT_EQUAL_MESSAGE(44, r.radio.q, "still lowered while verifying");
}
void test_a_failed_download_restores() {
    Rig r;
    r.start();
    r.eng.state = fota::State::failed;
    r.svc.tick(2);
    TEST_ASSERT_EQUAL(78, r.radio.q);
}
void test_a_download_timeout_restores() {   // the library ends a stalled download in `failed` too (timeout reason); any non-download state counts
    Rig r;
    r.start();
    r.eng.state = fota::State::idle;
    r.svc.tick(2);
    TEST_ASSERT_EQUAL(78, r.radio.q);
}
void test_a_refused_start_restores() {
    Rig r;
    TEST_ASSERT_TRUE(r.svc.check().ok);
    TEST_ASSERT_TRUE(r.svc.update("0.4.1").ok);
    r.eng.updateResult = fota::Reason::device_refused;   // the library's own hook check refuses inside update()
    r.svc.tick(1);
    TEST_ASSERT_EQUAL(44, r.qDuringUpdateCall);
    TEST_ASSERT_EQUAL(78, r.radio.q);
    TEST_ASSERT_FALSE(r.guard.lowered());
}
void test_a_policy_refusal_never_touches_the_power() {
    Rig r;
    r.policy.allow = false;
    TEST_ASSERT_TRUE(r.svc.check().ok);
    TEST_ASSERT_FALSE(r.svc.update("0.4.1").ok);
    r.svc.tick(1);
    TEST_ASSERT_EQUAL(0, (int)r.radio.writes.size());
}
void test_success_keeps_it_low_until_the_reboot() {
    Rig r;
    r.start();
    r.eng.state = fota::State::rebooting;
    r.svc.tick(2);
    TEST_ASSERT_EQUAL_MESSAGE(44, r.radio.q, "the reboot resets the radio; nothing else may use the radio until then");
}
void test_auto_install_is_guarded_too() {
    Rig r;
    r.svc.setAuto(OtaAutoMode::Install, 1);
    r.svc.tick(3600000ULL + 1);
    TEST_ASSERT_EQUAL(1, r.eng.count("update"));
    TEST_ASSERT_EQUAL(44, r.qDuringUpdateCall);
    r.eng.state = fota::State::failed;
    r.svc.tick(3600000ULL + 2);
    TEST_ASSERT_EQUAL(78, r.radio.q);
}
void test_no_watcher_is_fine() {
    FakeRadio radio; Host host; Policy policy; FakeOtaEngine eng;
    OtaService svc(eng, host, policy, "stable");
    eng.hooks = &policy;
    svc.begin(0);
    TEST_ASSERT_TRUE(svc.check().ok);
    TEST_ASSERT_TRUE(svc.update("0.4.1").ok);
    svc.tick(1);
    eng.state = fota::State::failed;
    svc.tick(2);
    TEST_ASSERT_EQUAL(1, eng.count("update"));
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_dbm_maps_to_the_highest_valid_level_not_above_it);
    RUN_TEST(test_quarter_dbm_is_formatted_without_trailing_zeros);
    RUN_TEST(test_the_profile_default_is_11_dbm);
    RUN_TEST(test_the_guard_lowers_for_the_download_and_restores_the_value_it_read);
    RUN_TEST(test_the_guard_is_edge_safe);
    RUN_TEST(test_zero_switches_the_feature_off);
    RUN_TEST(test_the_guard_never_raises_the_power);
    RUN_TEST(test_an_unreadable_power_is_left_alone);
    RUN_TEST(test_a_failed_write_is_reported_and_nothing_is_restored);
    RUN_TEST(test_a_failed_restore_is_reported);
    RUN_TEST(test_a_null_log_is_fine);
    RUN_TEST(test_the_service_lowers_before_the_download_connects);
    RUN_TEST(test_a_failed_download_restores);
    RUN_TEST(test_a_download_timeout_restores);
    RUN_TEST(test_a_refused_start_restores);
    RUN_TEST(test_a_policy_refusal_never_touches_the_power);
    RUN_TEST(test_success_keeps_it_low_until_the_reboot);
    RUN_TEST(test_auto_install_is_guarded_too);
    RUN_TEST(test_no_watcher_is_fine);
    return UNITY_END();
}
