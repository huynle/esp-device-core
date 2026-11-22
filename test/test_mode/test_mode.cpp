#include <unity.h>
#include "edc/mode_logic.h"

static CoreConfig mk() { CoreConfig c; initCoreDefaults(c, "1a2b", "12345678"); return c; }

void setUp() {}
void tearDown() {}

static CoreConfig complete() {
    CoreConfig c = mk();
    c.wifi_ssid = "Home"; c.gateway_host = "gw.example.org"; c.tunnel_token = "mgt_abcdefgh";
    return c;
}
static CoreConfig fresh() { return mk(); }
static const uint64_t S = 1000;

// ================================================================ decideMode
void test_no_config_is_provisioning_with_open_ap_and_no_services() {
    ModeState st; ModeFlags f;
    ModeDecision d = decideMode(fresh(), 0, WifiState::Disconnected, st, f);
    TEST_ASSERT_TRUE(d.mode == Mode::Provisioning);
    TEST_ASSERT_TRUE(d.apOpen);
    TEST_ASSERT_FALSE(d.services);                   // no tunnel / MQTT while unconfigured
    TEST_ASSERT_FALSE(d.connectSta);
}
void test_provisioning_ap_stays_open_indefinitely() {
    ModeState st; ModeFlags f;
    decideMode(fresh(), 0, WifiState::Disconnected, st, f);
    ModeDecision d = decideMode(fresh(), 24 * 3600 * S, WifiState::Disconnected, st, f);
    TEST_ASSERT_TRUE(d.apOpen);
    TEST_ASSERT_TRUE(d.mode == Mode::Provisioning);
}
void test_incomplete_or_invalid_config_is_provisioning() {
    ModeState st; ModeFlags f;
    CoreConfig c = complete(); c.tunnel_token = "";
    TEST_ASSERT_TRUE(decideMode(c, 0, WifiState::Connected, st, f).mode == Mode::Provisioning);
    ModeState st2;
    c = complete(); c.gateway_port = 0;           // an invalid setting => not valid
    TEST_ASSERT_TRUE(decideMode(c, 0, WifiState::Connected, st2, f).mode == Mode::Provisioning);
}
void test_valid_config_is_normal_ap_closed_services_on() {
    ModeState st; ModeFlags f;
    ModeDecision d = decideMode(complete(), 5 * S, WifiState::Connected, st, f);
    TEST_ASSERT_TRUE(d.mode == Mode::Normal);
    TEST_ASSERT_FALSE(d.apOpen);
    TEST_ASSERT_TRUE(d.services);
    TEST_ASSERT_TRUE(d.connectSta);
}
void test_wifi_fail_opens_ap_after_180s_for_600s_then_closes() {
    ModeState st; ModeFlags f;
    CoreConfig c = complete();
    TEST_ASSERT_FALSE(decideMode(c, 100 * S, WifiState::Connecting, st, f).apOpen);
    TEST_ASSERT_FALSE(decideMode(c, 179 * S, WifiState::Connecting, st, f).apOpen);
    ModeDecision d = decideMode(c, 180 * S, WifiState::Disconnected, st, f);
    TEST_ASSERT_TRUE(d.apOpen);
    TEST_ASSERT_TRUE(d.mode == Mode::Normal);
    TEST_ASSERT_TRUE(d.connectSta);                  // AP+STA: keeps trying the stored network
    TEST_ASSERT_EQUAL(600, d.apRemainingS);
    d = decideMode(c, 479 * S, WifiState::Disconnected, st, f);
    TEST_ASSERT_TRUE(d.apOpen);
    TEST_ASSERT_EQUAL(301, d.apRemainingS);
    d = decideMode(c, 780 * S, WifiState::Disconnected, st, f);       // 180 + 600
    TEST_ASSERT_FALSE(d.apOpen);
    d = decideMode(c, 5000 * S, WifiState::Disconnected, st, f);      // and it does not reopen on its own
    TEST_ASSERT_FALSE(d.apOpen);
}
void test_no_fallback_ap_if_wifi_connected_in_time() {
    ModeState st; ModeFlags f;
    CoreConfig c = complete();
    decideMode(c, 20 * S, WifiState::Connected, st, f);
    TEST_ASSERT_FALSE(decideMode(c, 200 * S, WifiState::Disconnected, st, f).apOpen);   // later loss does not open the AP
    TEST_ASSERT_FALSE(decideMode(c, 1000 * S, WifiState::Disconnected, st, f).apOpen);
}
void test_connect_just_before_180s_prevents_fallback() {
    ModeState st; ModeFlags f;
    CoreConfig c = complete();
    decideMode(c, 179 * S, WifiState::Connected, st, f);
    TEST_ASSERT_FALSE(decideMode(c, 181 * S, WifiState::Connected, st, f).apOpen);
}
void test_portal_request_opens_ap_for_600s_without_leaving_normal_mode() {
    ModeState st; ModeFlags f;
    CoreConfig c = complete();
    decideMode(c, 10 * S, WifiState::Connected, st, f);
    f.portalRequest = true;
    ModeDecision d = decideMode(c, 50 * S, WifiState::Connected, st, f);
    f.portalRequest = false;
    TEST_ASSERT_TRUE(d.apOpen);
    TEST_ASSERT_TRUE(d.mode == Mode::Normal);
    TEST_ASSERT_TRUE(d.services);                    // tunnel keeps running while the AP is open
    TEST_ASSERT_TRUE(decideMode(c, 649 * S, WifiState::Connected, st, f).apOpen);
    TEST_ASSERT_FALSE(decideMode(c, 650 * S, WifiState::Connected, st, f).apOpen);
}
void test_portal_request_again_extends_window() {
    ModeState st; ModeFlags f; CoreConfig c = complete();
    f.portalRequest = true;
    decideMode(c, 10 * S, WifiState::Connected, st, f);
    ModeFlags none;
    decideMode(c, 300 * S, WifiState::Connected, st, none);
    f.portalRequest = true;
    decideMode(c, 400 * S, WifiState::Connected, st, f);
    TEST_ASSERT_TRUE(decideMode(c, 900 * S, WifiState::Connected, st, none).apOpen);
    TEST_ASSERT_FALSE(decideMode(c, 1000 * S, WifiState::Connected, st, none).apOpen);
}
void test_portal_close_after_save_closes_window() {
    ModeState st; ModeFlags f; CoreConfig c = complete();
    f.portalRequest = true;
    decideMode(c, 10 * S, WifiState::Connected, st, f);
    ModeFlags close; close.portalClose = true;
    TEST_ASSERT_FALSE(decideMode(c, 20 * S, WifiState::Connected, st, close).apOpen);
}
void test_portal_request_in_provisioning_changes_nothing() {
    ModeState st; ModeFlags f; f.portalRequest = true;
    ModeDecision d = decideMode(fresh(), 5 * S, WifiState::Disconnected, st, f);
    TEST_ASSERT_TRUE(d.apOpen);
    TEST_ASSERT_TRUE(d.mode == Mode::Provisioning);
    TEST_ASSERT_FALSE(d.services);
}

// ================================================================ button
void test_short_press_does_nothing() {
    ButtonMonitor b;
    uint64_t t = 1000;
    for (; t < 1000 + 4900; t += 10) TEST_ASSERT_TRUE(b.update(true, t) == ButtonEvent::None);
    for (; t < 8000; t += 10) TEST_ASSERT_TRUE(b.update(false, t) == ButtonEvent::None);
}
void test_hold_5s_requests_portal_once_hold_15s_resets_once() {
    ButtonMonitor b;
    int portal = 0, reset = 0;
    for (uint64_t t = 0; t <= 20000; t += 10) {
        ButtonEvent e = b.update(true, t);
        if (e == ButtonEvent::PortalRequest) { portal++; TEST_ASSERT_TRUE(t >= 5000 && t < 5100); }
        if (e == ButtonEvent::FactoryReset) { reset++; TEST_ASSERT_TRUE(t >= 15000 && t < 15100); }
    }
    TEST_ASSERT_EQUAL(1, portal);
    TEST_ASSERT_EQUAL(1, reset);
}
void test_hold_5s_then_release_never_resets() {
    ButtonMonitor b;
    int portal = 0, reset = 0;
    uint64_t t = 0;
    for (; t <= 9000; t += 10) { auto e = b.update(true, t); portal += e == ButtonEvent::PortalRequest; reset += e == ButtonEvent::FactoryReset; }
    for (; t <= 30000; t += 10) { auto e = b.update(false, t); portal += e == ButtonEvent::PortalRequest; reset += e == ButtonEvent::FactoryReset; }
    TEST_ASSERT_EQUAL(1, portal);
    TEST_ASSERT_EQUAL(0, reset);
}
void test_hold_14_9s_then_release_does_not_reset() {
    ButtonMonitor b;
    int reset = 0;
    uint64_t t = 0;
    for (; t < 14900; t += 10) reset += b.update(true, t) == ButtonEvent::FactoryReset;
    for (; t < 20000; t += 10) reset += b.update(false, t) == ButtonEvent::FactoryReset;
    TEST_ASSERT_EQUAL(0, reset);
}
void test_events_rearm_after_release() {
    ButtonMonitor b;
    int portal = 0;
    for (int round = 0; round < 3; round++) {
        uint64_t base = 100000ull * round;
        for (uint64_t t = 0; t <= 6000; t += 10) portal += b.update(true, base + t) == ButtonEvent::PortalRequest;
        for (uint64_t t = 6010; t <= 8000; t += 10) b.update(false, base + t);
    }
    TEST_ASSERT_EQUAL(3, portal);
}
void test_debounce_bounces_do_not_restart_or_fire() {
    ButtonMonitor b;
    // contact bounce for 20 ms, then solid press from t=20
    b.update(true, 0); b.update(false, 5); b.update(true, 10); b.update(false, 15);
    int portal = 0;
    for (uint64_t t = 20; t <= 5100; t += 10) portal += b.update(true, t) == ButtonEvent::PortalRequest;
    TEST_ASSERT_EQUAL(1, portal);
}
void test_release_glitch_shorter_than_debounce_does_not_break_hold() {
    ButtonMonitor b;
    int portal = 0;
    for (uint64_t t = 0; t <= 8000; t += 10) {
        bool pressed = !(t == 3000);                      // one 10 ms dropout
        portal += b.update(pressed, t) == ButtonEvent::PortalRequest;
    }
    TEST_ASSERT_EQUAL(1, portal);
}
void test_late_sampling_returns_portal_before_reset() {
    ButtonMonitor b;
    b.update(true, 0);
    b.update(true, 50);
    TEST_ASSERT_TRUE(b.update(true, 16000) == ButtonEvent::PortalRequest);     // both thresholds passed in one gap
    TEST_ASSERT_TRUE(b.update(true, 16010) == ButtonEvent::FactoryReset);      // reset only on the following sample
    TEST_ASSERT_TRUE(b.update(true, 16020) == ButtonEvent::None);
}
void test_button_held_at_boot_counts_from_first_sample() {
    ButtonMonitor b;
    TEST_ASSERT_TRUE(b.update(true, 100) == ButtonEvent::None);
    TEST_ASSERT_TRUE(b.update(true, 5200) == ButtonEvent::PortalRequest);
}
void test_custom_thresholds() {
    ButtonMonitor b(1000, 2000, 10);
    b.update(true, 0); b.update(true, 20);
    TEST_ASSERT_TRUE(b.update(true, 1100) == ButtonEvent::PortalRequest);
    TEST_ASSERT_TRUE(b.update(true, 2100) == ButtonEvent::FactoryReset);
}
void test_default_thresholds_are_5s_and_15s() {
    TEST_ASSERT_EQUAL(5000, EDC_BUTTON_PORTAL_MS);
    TEST_ASSERT_EQUAL(15000, EDC_BUTTON_RESET_MS);
    TEST_ASSERT_EQUAL(180000, STA_FALLBACK_MS);
    TEST_ASSERT_EQUAL(600000, AP_WINDOW_MS);
}

// ================================================================ LED
void test_led_state_priority() {
    TEST_ASSERT_TRUE(chooseLedState(true, true, false, true) == LedState::Fault);
    TEST_ASSERT_TRUE(chooseLedState(false, true, false, false) == LedState::Unconfigured);
    TEST_ASSERT_TRUE(chooseLedState(false, true, true, true) == LedState::PortalOpen);
    TEST_ASSERT_TRUE(chooseLedState(false, false, true, true) == LedState::TunnelConnected);
    TEST_ASSERT_TRUE(chooseLedState(false, false, true, false) == LedState::WifiConnecting);
}
void test_led_patterns_are_periodic_and_distinct() {
    const LedState all[] = {LedState::Unconfigured, LedState::WifiConnecting, LedState::TunnelConnected, LedState::Fault, LedState::PortalOpen};
    for (LedState s : all) {
        uint32_t p = ledPeriodMs(s);
        TEST_ASSERT_TRUE(p > 0);
        for (uint64_t t = 0; t < p; t += 7)
            TEST_ASSERT_EQUAL(ledLevel(s, t), ledLevel(s, t + 10 * (uint64_t)p));
    }
    // distinct waveforms: compare one-second traces
    for (size_t i = 0; i < 5; i++)
        for (size_t j = i + 1; j < 5; j++) {
            bool differ = false;
            for (uint64_t t = 0; t < 4000; t += 10) differ |= ledLevel(all[i], t) != ledLevel(all[j], t);
            TEST_ASSERT_TRUE(differ);
        }
}
void test_led_pattern_samples() {
    TEST_ASSERT_TRUE(ledLevel(LedState::Fault, 0));
    TEST_ASSERT_FALSE(ledLevel(LedState::Fault, 70));
    TEST_ASSERT_TRUE(ledLevel(LedState::Fault, 130));
    TEST_ASSERT_TRUE(ledLevel(LedState::TunnelConnected, 1000));      // mostly solid
    TEST_ASSERT_FALSE(ledLevel(LedState::TunnelConnected, 1950));
    TEST_ASSERT_TRUE(ledLevel(LedState::PortalOpen, 50));             // double blink
    TEST_ASSERT_FALSE(ledLevel(LedState::PortalOpen, 150));
    TEST_ASSERT_TRUE(ledLevel(LedState::PortalOpen, 250));
    TEST_ASSERT_FALSE(ledLevel(LedState::PortalOpen, 500));
}


int main() {
    UNITY_BEGIN();
    RUN_TEST(test_no_config_is_provisioning_with_open_ap_and_no_services);
    RUN_TEST(test_provisioning_ap_stays_open_indefinitely);
    RUN_TEST(test_incomplete_or_invalid_config_is_provisioning);
    RUN_TEST(test_valid_config_is_normal_ap_closed_services_on);
    RUN_TEST(test_wifi_fail_opens_ap_after_180s_for_600s_then_closes);
    RUN_TEST(test_no_fallback_ap_if_wifi_connected_in_time);
    RUN_TEST(test_connect_just_before_180s_prevents_fallback);
    RUN_TEST(test_portal_request_opens_ap_for_600s_without_leaving_normal_mode);
    RUN_TEST(test_portal_request_again_extends_window);
    RUN_TEST(test_portal_close_after_save_closes_window);
    RUN_TEST(test_portal_request_in_provisioning_changes_nothing);
    RUN_TEST(test_short_press_does_nothing);
    RUN_TEST(test_hold_5s_requests_portal_once_hold_15s_resets_once);
    RUN_TEST(test_hold_5s_then_release_never_resets);
    RUN_TEST(test_hold_14_9s_then_release_does_not_reset);
    RUN_TEST(test_events_rearm_after_release);
    RUN_TEST(test_debounce_bounces_do_not_restart_or_fire);
    RUN_TEST(test_release_glitch_shorter_than_debounce_does_not_break_hold);
    RUN_TEST(test_late_sampling_returns_portal_before_reset);
    RUN_TEST(test_button_held_at_boot_counts_from_first_sample);
    RUN_TEST(test_custom_thresholds);
    RUN_TEST(test_default_thresholds_are_5s_and_15s);
    RUN_TEST(test_led_state_priority);
    RUN_TEST(test_led_patterns_are_periodic_and_distinct);
    RUN_TEST(test_led_pattern_samples);
    return UNITY_END();
}
