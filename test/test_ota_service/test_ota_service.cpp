// OtaService (scheduler, queue, status JSON, console, status-line suffix) against a scripted engine and a test product policy.
// The REAL esp-fleet-ota state machine is exercised by the product's own integration test (it needs OpenSSL).
#include <unity.h>
#include <ArduinoJson.h>
#include <cstring>
#include <string>
#include <vector>
#include "fake_ota.h"

void setUp() {}
void tearDown() {}

static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }

// ================================================================ a test product: output / job / lease refuse an update; the self-test
// needs WiFi, the tunnel and a "link"
struct FakeDev : IOtaHost {
    bool out = false, job = false, lease = false, wifi = true, tunnel = true, link = true, offOk = true, held = false;
    std::vector<std::string> log;
    bool outputOn() { return out; }
    bool jobRunning() { return job; }
    bool leaseActive() { return lease; }
    bool outputOffVerified() { log.push_back("output_off"); out = false; return offOk; }
    void mqttHold(bool h) override { held = h; log.push_back(h ? "mqtt_hold" : "mqtt_release"); }
    bool wifiUp() override { return wifi; }
    bool tunnelUp() { return tunnel; }
    bool supplyLinkOk() { return link; }
    int count(const char* s) const { int n = 0; for (auto& l : log) n += l == s; return n; }
};
class TestHooks : public fota::IDeviceHooks, public IOtaPolicy {
public:
    TestHooks(FakeDev& dev, bool forceFail) : dev_(dev), force_(forceFail) {}
    bool canUpdateNow(char* why, size_t cap) override {
        const char* r = nullptr;
        if (dev_.outputOn()) r = "output_on";
        else if (dev_.jobRunning()) r = "job_running";
        else if (dev_.leaseActive()) r = "lease_active";
        if (why && cap) { strncpy(why, r ? r : "", cap - 1); why[cap - 1] = 0; }
        return r == nullptr;
    }
    void onBeforeUpdate() override { dev_.outputOffVerified(); dev_.mqttHold(true); }
    fota::SelfTest selfTest() override {
        if (force_) { waiting_ = "forced_fail"; return fota::SelfTest::fail; }
        if (!dev_.wifiUp()) { waiting_ = "wifi"; return fota::SelfTest::pending; }
        if (!dev_.tunnelUp()) { waiting_ = "tunnel"; return fota::SelfTest::pending; }
        if (!dev_.supplyLinkOk()) { waiting_ = "supply_link"; return fota::SelfTest::pending; }
        waiting_ = "";
        return fota::SelfTest::pass;
    }
    const char* selfTestWaitingFor() const override { return waiting_; }
private:
    FakeDev& dev_;
    bool force_;
    const char* waiting_ = "";
};
struct Rig {
    FakeDev dev;
    TestHooks hooks;
    FakeOtaEngine eng;
    OtaService svc;
    bool heldAtCall = false;
    explicit Rig(bool forceFail = false, const char* channel = "stable")
        : hooks(dev, forceFail), svc(eng, dev, hooks, channel) {
        eng.hooks = &hooks;
        eng.onCall = [this](const char*) { heldAtCall = dev.held; };
        svc.begin(0);
    }
};

static JsonObject parse(JsonDocument& d, const std::string& s) {
    TEST_ASSERT_FALSE_MESSAGE(deserializeJson(d, s), s.c_str());
    return d.as<JsonObject>();
}
static std::string statusOf(Rig& r) {
    char b[OTA_STATUS_JSON_MAX];
    size_t n = r.svc.statusJson(b, sizeof b);
    TEST_ASSERT_TRUE(n > 0);
    TEST_ASSERT_EQUAL((int)strlen(b), (int)n);
    return std::string(b, n);
}
static const uint64_t H = 3600000ULL;
void test_auto_mode_parse_and_names() {
    OtaAutoMode m;
    TEST_ASSERT_TRUE(parseOtaAuto("off", m)); TEST_ASSERT_TRUE(m == OtaAutoMode::Off);
    TEST_ASSERT_TRUE(parseOtaAuto("check", m)); TEST_ASSERT_TRUE(m == OtaAutoMode::Check);
    TEST_ASSERT_TRUE(parseOtaAuto("install", m)); TEST_ASSERT_TRUE(m == OtaAutoMode::Install);
    for (const char* bad : {"", "on", "OFF", "Install", "install ", "yes", "auto", "check,install"}) TEST_ASSERT_FALSE_MESSAGE(parseOtaAuto(bad, m), bad);
    TEST_ASSERT_EQUAL_STRING("off", otaAutoName(OtaAutoMode::Off));
    TEST_ASSERT_EQUAL_STRING("check", otaAutoName(OtaAutoMode::Check));
    TEST_ASSERT_EQUAL_STRING("install", otaAutoName(OtaAutoMode::Install));
}
void test_channel_validation_only_stable_and_beta() {
    TEST_ASSERT_TRUE(otaChannelValid("stable"));
    TEST_ASSERT_TRUE(otaChannelValid("beta"));
    for (const char* bad : {"", "Stable", "nightly", "stable/", "../beta", "stable\n", "beta "}) TEST_ASSERT_FALSE_MESSAGE(otaChannelValid(bad), bad);
}
void test_interval_hours_range() {
    TEST_ASSERT_EQUAL(24, OTA_INTERVAL_H_DEFAULT);
    TEST_ASSERT_TRUE(otaIntervalHoursValid(1));
    TEST_ASSERT_TRUE(otaIntervalHoursValid(24));
    TEST_ASSERT_TRUE(otaIntervalHoursValid(OTA_INTERVAL_H_MAX));
    TEST_ASSERT_FALSE(otaIntervalHoursValid(0));
    TEST_ASSERT_FALSE(otaIntervalHoursValid(OTA_INTERVAL_H_MAX + 1));
}
void test_status_json_has_the_documented_keys() {
    Rig r;
    JsonDocument d; JsonObject o = parse(d, statusOf(r));
    TEST_ASSERT_EQUAL_STRING(TEST_FW_VERSION, o["current_version"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("app0", o["running_slot"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("idle", o["state"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("none", o["last_result"]["kind"].as<const char*>());
    TEST_ASSERT_TRUE(o["available_version"].isNull());
    TEST_ASSERT_EQUAL_STRING("none", o["last_check"].as<const char*>());
    TEST_ASSERT_EQUAL(0, o["progress"].as<int>());
    TEST_ASSERT_EQUAL_STRING("stable", o["channel"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("off", o["auto"]["mode"].as<const char*>());
    TEST_ASSERT_EQUAL(24, o["auto"]["interval_h"].as<int>());
    TEST_ASSERT_FALSE(o["update_queued"].as<bool>());
    TEST_ASSERT_TRUE(o["self_test_waiting"].isNull());
    TEST_ASSERT_FALSE(has(statusOf(r), "auto_check"));                   // the library's own (install-capable) auto-check is not exposed
}
void test_status_json_after_a_check_and_during_a_download() {
    Rig r;
    r.eng.availableVersion = "0.4.1";
    r.svc.check();
    JsonDocument d; JsonObject o = parse(d, statusOf(r));
    TEST_ASSERT_EQUAL_STRING("available", o["state"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("0.4.1", o["available_version"].as<const char*>());
    r.eng.state = fota::State::downloading; r.eng.progress = 1000; r.eng.total = 4000;
    JsonDocument e; JsonObject p = parse(e, statusOf(r));
    TEST_ASSERT_EQUAL(1000, p["progress"].as<int>());
    TEST_ASSERT_EQUAL(4000, p["total"].as<int>());
}
void test_status_json_shows_the_channel_the_auto_mode_and_what_the_self_test_waits_for() {
    Rig r(false, "beta");
    r.svc.setAuto(OtaAutoMode::Install, 6);
    r.eng.state = fota::State::pending_verify;
    r.dev.tunnel = false;
    r.svc.tick(1000);
    JsonDocument d; JsonObject o = parse(d, statusOf(r));
    TEST_ASSERT_EQUAL_STRING("beta", o["channel"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("install", o["auto"]["mode"].as<const char*>());
    TEST_ASSERT_EQUAL(6, o["auto"]["interval_h"].as<int>());
    TEST_ASSERT_EQUAL_STRING("pending_verify", o["state"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("tunnel", o["self_test_waiting"].as<const char*>());
}
void test_status_json_too_small_buffer_returns_zero() {
    Rig r;
    char b[40];
    TEST_ASSERT_EQUAL(0, (int)r.svc.statusJson(b, sizeof b));
    TEST_ASSERT_EQUAL(0, (int)r.svc.statusJson(nullptr, 0));
}
void test_overview_for_the_device_info_tool() {
    Rig r;
    r.eng.last.kind = fota::ResultKind::rolled_back; r.eng.last.reason = fota::Reason::self_test_failed; strcpy(r.eng.last.version, "0.4.1");
    r.svc.check();
    OtaOverview o = r.svc.overview();
    TEST_ASSERT_EQUAL_STRING(TEST_FW_VERSION, o.version);
    TEST_ASSERT_EQUAL_STRING("app0", o.slot);
    TEST_ASSERT_EQUAL_STRING("available", o.state);
    TEST_ASSERT_EQUAL_STRING("rolled_back|self_test_failed|0.4.1", o.last_result);
    TEST_ASSERT_EQUAL_STRING("0.4.1", o.available);
}

void test_check_closes_mqtt_for_the_duration_and_reopens_it_afterwards() {
    Rig r;
    OtaCallResult c = r.svc.check();
    TEST_ASSERT_TRUE(c.ok);
    TEST_ASSERT_EQUAL_STRING("none", c.code);
    TEST_ASSERT_TRUE(c.update_available);
    TEST_ASSERT_EQUAL_STRING("0.4.1", c.available);
    TEST_ASSERT_TRUE_MESSAGE(r.heldAtCall, "MQTT must already be closed when the manifest TLS session opens");
    TEST_ASSERT_FALSE_MESSAGE(r.dev.held, "a plain check does not leave MQTT closed");
    TEST_ASSERT_EQUAL(1, r.eng.count("check"));
    TEST_ASSERT_EQUAL(0, r.eng.count("update"));
}
void test_check_without_news_reports_the_reason() {
    Rig r;
    r.eng.checkResult = fota::Reason::not_newer;
    OtaCallResult c = r.svc.check();
    TEST_ASSERT_FALSE(c.ok);
    TEST_ASSERT_EQUAL_STRING("not_newer", c.code);
    TEST_ASSERT_FALSE(c.update_available);
    TEST_ASSERT_FALSE(r.dev.held);
    r.eng.checkResult = fota::Reason::signature_invalid;
    TEST_ASSERT_EQUAL_STRING("signature_invalid", r.svc.check().code);
}
void test_check_never_installs_and_never_touches_the_output() {
    Rig r;
    r.dev.out = true;
    r.svc.check();
    TEST_ASSERT_TRUE(r.dev.out);
    TEST_ASSERT_EQUAL(0, r.dev.count("output_off"));
    TEST_ASSERT_EQUAL(0, r.eng.count("update"));
}
void test_check_while_downloading_or_pending_verify_is_busy_and_does_nothing() {
    for (fota::State s : {fota::State::downloading, fota::State::verifying, fota::State::rebooting, fota::State::pending_verify}) {
        Rig r;
        r.eng.state = s;
        OtaCallResult c = r.svc.check();
        TEST_ASSERT_FALSE(c.ok);
        TEST_ASSERT_EQUAL_STRING("busy", c.code);
        TEST_ASSERT_EQUAL(0, r.eng.count("check"));
        TEST_ASSERT_EQUAL(0, r.dev.count("mqtt_hold"));
    }
}

void test_update_requires_an_exact_version() {
    Rig r;
    r.svc.check();
    r.dev.log.clear();
    for (const char* v : {"", "latest", "0.4", "0.4.1 ", "0.4.2", "v0.4.1", "0.4.1-rc1", "0.4.0"}) {
        OtaCallResult u = r.svc.update(v);
        TEST_ASSERT_FALSE_MESSAGE(u.ok, v);
        TEST_ASSERT_EQUAL_STRING_MESSAGE(*v ? "version_mismatch" : "version_required", u.code, v);
    }
    TEST_ASSERT_FALSE(r.svc.update(nullptr).ok);
    r.svc.tick(10);
    TEST_ASSERT_EQUAL_MESSAGE(0, r.eng.count("update"), "nothing is installed unless the version equals the verified available one");
    TEST_ASSERT_EQUAL(0, r.dev.count("output_off"));
    TEST_ASSERT_EQUAL(0, r.dev.count("mqtt_hold"));
}
void test_update_without_a_verified_available_version_is_refused() {
    Rig r;
    OtaCallResult u = r.svc.update("0.4.1");
    TEST_ASSERT_FALSE(u.ok);
    TEST_ASSERT_EQUAL_STRING("no_update_available", u.code);
    r.svc.tick(10);
    TEST_ASSERT_EQUAL(0, r.eng.count("update"));
}
void test_update_returns_started_immediately_and_downloads_in_the_loop() {
    Rig r;
    r.svc.check();
    r.eng.calls.clear();
    OtaCallResult u = r.svc.update("0.4.1");
    TEST_ASSERT_TRUE(u.ok);
    TEST_ASSERT_EQUAL_STRING("started", u.code);
    TEST_ASSERT_EQUAL_MESSAGE(0, r.eng.count("update"), "the MCP reply must go out before the (blocking) re-check / TLS handshake");
    JsonDocument d; JsonObject o = parse(d, statusOf(r));
    TEST_ASSERT_TRUE(o["update_queued"].as<bool>());
    r.svc.tick(100);
    TEST_ASSERT_EQUAL(1, r.eng.count("update"));
    TEST_ASSERT_EQUAL_STRING("0.4.1", r.eng.lastUpdateVersion.c_str());
    TEST_ASSERT_TRUE(r.eng.state == fota::State::downloading);
    TEST_ASSERT_TRUE_MESSAGE(r.heldAtCall, "MQTT is closed before the download's TLS session opens");
    TEST_ASSERT_TRUE_MESSAGE(r.dev.held, "and stays closed while the download runs");
    JsonDocument e; JsonObject p = parse(e, statusOf(r));
    TEST_ASSERT_FALSE(p["update_queued"].as<bool>());
}
void test_second_update_while_one_is_queued_or_running_is_busy() {
    Rig r;
    r.svc.check();
    TEST_ASSERT_TRUE(r.svc.update("0.4.1").ok);
    TEST_ASSERT_EQUAL_STRING("busy", r.svc.update("0.4.1").code);
    r.svc.tick(100);
    TEST_ASSERT_EQUAL_STRING("busy", r.svc.update("0.4.1").code);
    TEST_ASSERT_EQUAL(1, r.eng.count("update"));
}
void test_download_failure_gives_mqtt_back_but_a_running_download_keeps_it_closed() {
    Rig r;
    r.svc.check();
    const int releasedByCheck = r.dev.count("mqtt_release");
    r.svc.update("0.4.1");
    r.svc.tick(100);
    for (fota::State s : {fota::State::downloading, fota::State::verifying, fota::State::rebooting}) {
        r.eng.state = s;
        r.svc.tick(200);
        TEST_ASSERT_TRUE(r.dev.held);
    }
    r.eng.state = fota::State::failed;
    r.svc.tick(300);
    TEST_ASSERT_FALSE(r.dev.held);
    TEST_ASSERT_EQUAL(releasedByCheck + 1, r.dev.count("mqtt_release"));
    r.svc.tick(400);
    TEST_ASSERT_EQUAL_MESSAGE(releasedByCheck + 1, r.dev.count("mqtt_release"), "released once");
}
void test_update_refusal_by_the_library_recheck_is_reported_in_the_status_and_releases_mqtt() {
    Rig r;
    r.svc.check();
    r.svc.update("0.4.1");
    r.eng.updateResult = fota::Reason::signature_invalid;                // the fresh manifest no longer verifies
    r.svc.tick(100);
    TEST_ASSERT_FALSE(r.dev.held);
    TEST_ASSERT_EQUAL_STRING("signature_invalid", r.svc.lastUpdateReason());
}

void test_auto_off_never_checks() {
    Rig r;
    for (uint64_t t = 0; t < 100 * H; t += H) r.svc.tick(t);
    TEST_ASSERT_EQUAL(0, r.eng.count("check"));
    TEST_ASSERT_EQUAL(0, r.dev.count("mqtt_hold"));
}
void test_auto_check_runs_one_interval_after_boot_then_every_interval_and_never_installs() {
    Rig r;
    r.svc.setAuto(OtaAutoMode::Check, 2);
    r.svc.begin(0);
    r.svc.tick(2 * H - 1);
    TEST_ASSERT_EQUAL(0, r.eng.count("check"));
    r.svc.tick(2 * H);
    TEST_ASSERT_EQUAL(1, r.eng.count("check"));
    TEST_ASSERT_TRUE(r.eng.state == fota::State::available);              // availability recorded
    r.svc.tick(3 * H);
    TEST_ASSERT_EQUAL(1, r.eng.count("check"));
    r.svc.tick(4 * H);
    TEST_ASSERT_EQUAL(2, r.eng.count("check"));
    TEST_ASSERT_EQUAL_MESSAGE(0, r.eng.count("update"), "'check' only records availability");
    TEST_ASSERT_FALSE(r.dev.held);
    TEST_ASSERT_TRUE_MESSAGE(r.heldAtCall, "the auto-check also closes MQTT first");
}
void test_auto_install_installs_when_allowed() {
    Rig r;
    r.svc.setAuto(OtaAutoMode::Install, 1);
    r.svc.begin(0);
    r.svc.tick(H);
    TEST_ASSERT_EQUAL(1, r.eng.count("check"));
    TEST_ASSERT_EQUAL(1, r.eng.count("update"));
    TEST_ASSERT_EQUAL_STRING("0.4.1", r.eng.lastUpdateVersion.c_str());
    TEST_ASSERT_TRUE(r.eng.state == fota::State::downloading);
    TEST_ASSERT_TRUE(r.dev.held);
}
void test_auto_install_waits_for_the_next_interval_when_the_device_says_no() {
    Rig r;
    r.svc.setAuto(OtaAutoMode::Install, 1);
    r.svc.begin(0);
    r.dev.out = true;
    r.svc.tick(H);
    TEST_ASSERT_EQUAL(1, r.eng.count("check"));
    TEST_ASSERT_EQUAL(0, r.eng.count("update"));
    TEST_ASSERT_EQUAL(0, r.dev.count("output_off"));
    TEST_ASSERT_TRUE(r.dev.out);
    r.svc.tick(H + 1000);
    TEST_ASSERT_EQUAL(1, r.eng.count("check"));
    r.dev.out = false;
    r.svc.tick(2 * H);
    TEST_ASSERT_EQUAL(2, r.eng.count("check"));
    TEST_ASSERT_EQUAL(1, r.eng.count("update"));
}
void test_auto_install_with_nothing_new_does_not_update() {
    Rig r;
    r.eng.checkResult = fota::Reason::not_newer;
    r.svc.setAuto(OtaAutoMode::Install, 1);
    r.svc.begin(0);
    r.svc.tick(H);
    TEST_ASSERT_EQUAL(1, r.eng.count("check"));
    TEST_ASSERT_EQUAL(0, r.eng.count("update"));
}
void test_auto_is_skipped_while_wifi_is_down_busy_or_pending_verify_without_closing_mqtt() {
    Rig r;
    r.svc.setAuto(OtaAutoMode::Check, 1);
    r.svc.begin(0);
    r.dev.wifi = false;
    r.svc.tick(H);
    TEST_ASSERT_EQUAL(0, r.eng.count("check"));
    TEST_ASSERT_EQUAL(0, r.dev.count("mqtt_hold"));
    r.dev.wifi = true;
    r.dev.tunnel = false;                                                // keeps the self-test pending: the image is not confirmed yet
    r.eng.state = fota::State::pending_verify;
    r.svc.tick(H + 10);
    TEST_ASSERT_EQUAL(0, r.eng.count("check"));
    TEST_ASSERT_EQUAL(0, r.dev.count("mqtt_hold"));
    r.eng.state = fota::State::idle;
    r.svc.tick(H + 20);
    TEST_ASSERT_EQUAL_MESSAGE(1, r.eng.count("check"), "runs as soon as the conditions hold (the timer was not consumed)");
}
void test_auto_interval_is_clamped_to_the_documented_range() {
    Rig r;
    r.svc.setAuto(OtaAutoMode::Check, 0);
    TEST_ASSERT_EQUAL(1, (int)r.svc.autoIntervalHours());
    r.svc.setAuto(OtaAutoMode::Check, 100000);
    TEST_ASSERT_EQUAL(OTA_INTERVAL_H_MAX, (int)r.svc.autoIntervalHours());
    r.svc.setAuto(OtaAutoMode::Check, 12);
    TEST_ASSERT_EQUAL(12, (int)r.svc.autoIntervalHours());
}
void test_a_long_interval_does_not_overflow_32_bit_milliseconds() {
    Rig r;
    r.svc.setAuto(OtaAutoMode::Check, OTA_INTERVAL_H_MAX);           // 8760 h = 31.5e9 ms > 2^32
    r.svc.begin(0);
    r.svc.tick(OTA_INTERVAL_H_MAX * H - 1);
    TEST_ASSERT_EQUAL(0, r.eng.count("check"));
    r.svc.tick(OTA_INTERVAL_H_MAX * H);
    TEST_ASSERT_EQUAL(1, r.eng.count("check"));
}

// ================================================================ dev channel: a known channel for the URL and the library config
void test_manifest_url_and_library_config_know_the_dev_channel() {
    static const char* const hosts[] = {"fw.example.org"};
    OtaProduct p; p.product = "lamp"; p.host = "fw.example.org";
    TEST_ASSERT_EQUAL_STRING("https://fw.example.org/lamp/esp32c3/dev/manifest.json", otaManifestUrl(p, "esp32c3", "dev").c_str());
    TEST_ASSERT_EQUAL_STRING("https://fw.example.org/lamp/esp32s3/beta/manifest.json", otaManifestUrl(p, "esp32s3", "beta").c_str());
    TEST_ASSERT_EQUAL_STRING("", otaManifestUrl(p, "esp32c3", "nightly").c_str());
    TEST_ASSERT_EQUAL_STRING("", otaManifestUrl(p, "esp32c3", "Dev").c_str());
    char url[128];
    fota::OtaConfig c = otaBuildConfig(p, hosts, "esp32c3", "dev", url, sizeof url);
    TEST_ASSERT_EQUAL_STRING("dev", c.channel);
    TEST_ASSERT_EQUAL_STRING("https://fw.example.org/lamp/esp32c3/dev/manifest.json", c.manifest_url);
    c = otaBuildConfig(p, hosts, "esp32c3", "nightly", url, sizeof url);
    TEST_ASSERT_EQUAL_STRING("stable", c.channel);
    TEST_ASSERT_EQUAL_STRING("", c.manifest_url);
    Rig r(false, "dev");
    JsonDocument d; JsonObject o = parse(d, statusOf(r));
    TEST_ASSERT_EQUAL_STRING("dev", o["channel"].as<const char*>());
}

// ================================================================ rejected versions and the force flag
static void reject(Rig& r, const char* v) { TEST_ASSERT_TRUE(r.eng.rejected.add(v)); }

void test_status_json_lists_the_rejected_versions_only_when_there_are_some() {
    Rig r;
    TEST_ASSERT_FALSE(has(statusOf(r), "rejected"));
    reject(r, "0.4.1"); reject(r, "0.4.2-rc.1");
    JsonDocument d; JsonObject o = parse(d, statusOf(r));
    TEST_ASSERT_EQUAL(2, (int)o["rejected"].size());
    TEST_ASSERT_EQUAL_STRING("0.4.1", o["rejected"][0].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("0.4.2-rc.1", o["rejected"][1].as<const char*>());
}
void test_status_json_at_its_worst_case_fits_OTA_STATUS_JSON_MAX() {
    // every field at its longest: identity (MAC + a 32-char name), 32-char versions, 15-char slot, the longest state and reason names,
    // the largest counters, what the self-test waits for, and a full rejected list of 32-char versions
    Rig r(false, "stable");
    r.svc.setIdentity("a0:b1:c2:d3:e4:f5", std::string(32, 'n').c_str());
    r.svc.setAuto(OtaAutoMode::Install, OTA_INTERVAL_H_MAX);
    for (int i = 0; i < 8; i++) reject(r, ("1.0." + std::to_string(i) + "-rc.aaaaaaaaaaaaaaaaaaaaaaa").c_str());
    TEST_ASSERT_EQUAL(8, (int)r.eng.rejected.count);
    r.eng.current = "1.0.0-rc.bbbbbbbbbbbbbbbbbbbbbbb";               // 32 chars
    r.eng.shown = "1.0.9-rc.ccccccccccccccccccccccc";                 // 32 chars
    r.eng.slot = "ota_15_chars_xx";
    r.eng.last.kind = fota::ResultKind::rolled_back; r.eng.last.reason = fota::Reason::crypto_self_check_failed;
    strcpy(r.eng.last.version, "1.0.7-rc.aaaaaaaaaaaaaaaaaaaaaaa");
    r.eng.lastCheck = fota::Reason::crypto_self_check_failed;
    r.eng.state = fota::State::pending_verify;
    r.eng.progress = 4000000000u; r.eng.total = 4000000000u;
    r.dev.link = false;                                                // "supply_link", the longest waiting reason of the test product
    r.svc.tick(1);
    char b[OTA_STATUS_JSON_MAX];
    size_t n = r.svc.statusJson(b, sizeof b);
    TEST_ASSERT_TRUE_MESSAGE(n > 0, "the documented OTA_STATUS_JSON_MAX buffer always holds the status");
    printf("worst case status: %u B of %u: %s\n", (unsigned)n, (unsigned)OTA_STATUS_JSON_MAX, b);
    TEST_ASSERT_TRUE_MESSAGE(n + 128 <= OTA_STATUS_JSON_MAX, "keep a margin for the unbounded state/reason names");
    JsonDocument d; JsonObject o = parse(d, std::string(b, n));
    TEST_ASSERT_EQUAL(8, (int)o["rejected"].size());
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", o["device_id"].as<const char*>());
    TEST_ASSERT_EQUAL(32, (int)strlen(o["device_name"].as<const char*>()));
    TEST_ASSERT_EQUAL_STRING("supply_link", o["self_test_waiting"].as<const char*>());
}
void test_status_json_starts_with_the_device_identity_empty_until_set() {
    Rig r;
    const std::string s = statusOf(r);
    TEST_ASSERT_TRUE_MESSAGE(s.rfind("{\"device_id\":\"\",\"device_name\":\"\",\"current_version\":", 0) == 0, s.c_str());
}
void test_status_json_carries_the_device_id_and_name_first() {
    Rig r;
    r.svc.setIdentity("a0:b1:c2:d3:e4:f5", "lamp-e4f5");
    const std::string s = statusOf(r);
    printf("sample ota_status: %s\n", s.c_str());
    TEST_ASSERT_TRUE_MESSAGE(s.rfind("{\"device_id\":\"a0:b1:c2:d3:e4:f5\",\"device_name\":\"lamp-e4f5\",\"current_version\":", 0) == 0, s.c_str());
    JsonDocument d; JsonObject o = parse(d, s);
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", o["device_id"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("lamp-e4f5", o["device_name"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("idle", o["state"].as<const char*>());   // the rest is unchanged
    TEST_ASSERT_EQUAL_STRING("stable", o["channel"].as<const char*>());
}
void test_status_json_identity_is_bounded_and_always_valid_json() {
    Rig r;
    r.svc.setIdentity(nullptr, "bad\"na\\me\n\x01-and-a-name-that-is-far-too-long-for-it");
    const std::string s = statusOf(r);
    JsonDocument d; JsonObject o = parse(d, s);
    TEST_ASSERT_EQUAL_STRING("", o["device_id"].as<const char*>());
    const char* name = o["device_name"].as<const char*>();
    TEST_ASSERT_TRUE(strlen(name) <= 32);
    TEST_ASSERT_NULL(strpbrk(name, "\"\\\n\x01"));
    TEST_ASSERT_EQUAL_STRING("badname-and-a-name-that-is-far-t", name);
    r.svc.setIdentity("a0:b1:c2:d3:e4:f5:ff:ee", "x");                  // not a MAC: never longer than one
    JsonDocument e; JsonObject p = parse(e, statusOf(r));
    TEST_ASSERT_EQUAL_STRING("a0:b1:c2:d3:e4:f5", p["device_id"].as<const char*>());
}
void test_a_rejected_offer_is_never_available_and_never_auto_installed() {
    Rig r;
    reject(r, "0.4.1");
    OtaCallResult c = r.svc.check();
    TEST_ASSERT_FALSE(c.ok);
    TEST_ASSERT_FALSE(c.update_available);
    TEST_ASSERT_EQUAL_STRING("rejected", c.code);
    TEST_ASSERT_EQUAL_STRING("", c.available);
    TEST_ASSERT_TRUE(strlen(c.detail) > 0);                       // the user-facing text
    r.svc.setAuto(OtaAutoMode::Install, 1);
    r.svc.begin(0);
    r.svc.tick(H);
    r.svc.tick(2 * H);
    TEST_ASSERT_EQUAL(3, r.eng.count("check"));
    TEST_ASSERT_EQUAL_MESSAGE(0, r.eng.count("update"), "auto-install never forces");
}
void test_a_forced_check_names_the_rejected_version_the_server_offers_but_does_not_make_it_available() {
    Rig r;
    reject(r, "0.3.9");                                           // older than the running 0.4.0: cannot be what is offered
    reject(r, "0.4.1");
    OtaCallResult c = r.svc.check(true);
    TEST_ASSERT_FALSE(c.ok);
    TEST_ASSERT_FALSE(c.update_available);
    TEST_ASSERT_EQUAL_STRING("rejected", c.code);
    TEST_ASSERT_EQUAL_STRING("0.4.1", c.rejected_offer);
    TEST_ASSERT_EQUAL(0, r.eng.count("update"));
    reject(r, "0.4.2");                                           // two candidates: no guess
    c = r.svc.check(true);
    TEST_ASSERT_EQUAL_STRING("", c.rejected_offer);
    OtaCallResult plain = r.svc.check();
    TEST_ASSERT_EQUAL_STRING("", plain.rejected_offer);
}
void test_update_of_a_rejected_version_without_force_says_rejected() {
    Rig r;
    reject(r, "0.4.1");
    r.svc.check();
    OtaCallResult u = r.svc.update("0.4.1");
    TEST_ASSERT_FALSE(u.ok);
    TEST_ASSERT_EQUAL_STRING("rejected", u.code);
    TEST_ASSERT_TRUE(has(u.detail, "force"));
    r.svc.tick(10);
    TEST_ASSERT_EQUAL(0, r.eng.count("update"));
}
void test_forced_update_runs_a_forced_check_and_installs_only_the_offered_rejected_version() {
    Rig r;
    reject(r, "0.4.1");
    r.eng.calls.clear();
    OtaCallResult bad = r.svc.update("0.4.2", true);              // not what the server offers
    TEST_ASSERT_FALSE(bad.ok);
    TEST_ASSERT_EQUAL_STRING("version_mismatch", bad.code);
    TEST_ASSERT_EQUAL(1, r.eng.count("check"));
    OtaCallResult old = r.svc.update("0.3.9", true);
    TEST_ASSERT_EQUAL_STRING("version_mismatch", old.code);
    r.svc.tick(10);
    TEST_ASSERT_EQUAL(0, r.eng.count("update"));

    OtaCallResult u = r.svc.update("0.4.1", true);
    TEST_ASSERT_TRUE_MESSAGE(u.ok, u.code);
    TEST_ASSERT_EQUAL_STRING("started", u.code);
    TEST_ASSERT_TRUE(u.forced);
    TEST_ASSERT_EQUAL_MESSAGE(0, r.eng.count("update"), "still queued: the download starts in tick()");
    r.svc.tick(20);
    TEST_ASSERT_EQUAL(1, r.eng.count("update"));
    TEST_ASSERT_EQUAL_STRING("0.4.1", r.eng.lastUpdateVersion.c_str());
    TEST_ASSERT_TRUE_MESSAGE(r.eng.lastUpdateForce, "the library is asked to skip only the rejected refusal");
    TEST_ASSERT_TRUE(r.eng.state == fota::State::downloading);
}
void test_forced_update_still_obeys_the_check_the_device_and_busy() {
    {
        Rig r;
        r.eng.checkResult = fota::Reason::signature_invalid;      // force never bypasses another check
        OtaCallResult u = r.svc.update("0.4.1", true);
        TEST_ASSERT_FALSE(u.ok);
        TEST_ASSERT_EQUAL_STRING("signature_invalid", u.code);
        r.svc.tick(10);
        TEST_ASSERT_EQUAL(0, r.eng.count("update"));
    }
    {
        Rig r;
        reject(r, "0.4.1");
        r.dev.out = true;
        OtaCallResult u = r.svc.update("0.4.1", true);
        TEST_ASSERT_EQUAL_STRING("device_refused", u.code);
        TEST_ASSERT_EQUAL_STRING("output_on", u.detail);
    }
    {
        Rig r;                                                    // a normal offer: force is harmless and installs it
        OtaCallResult u = r.svc.update("0.4.1", true);
        TEST_ASSERT_TRUE(u.ok);
        r.svc.tick(10);
        TEST_ASSERT_EQUAL(1, r.eng.count("update"));
    }
    {
        Rig r;
        r.eng.state = fota::State::downloading;
        TEST_ASSERT_EQUAL_STRING("busy", r.svc.update("0.4.1", true).code);
        TEST_ASSERT_EQUAL(0, r.eng.count("check"));
    }
    {
        Rig r;
        TEST_ASSERT_EQUAL_STRING("version_required", r.svc.update("", true).code);
        TEST_ASSERT_EQUAL(0, r.eng.count("check"));
    }
}
void test_a_normal_update_after_a_forced_one_is_not_forced() {
    Rig r;
    r.svc.check();
    TEST_ASSERT_TRUE(r.svc.update("0.4.1").ok);
    r.svc.tick(10);
    TEST_ASSERT_FALSE(r.eng.lastUpdateForce);
}
void test_reason_text_for_rejected() {
    TEST_ASSERT_TRUE(has(otaReasonText("rejected"), "self-test"));
    TEST_ASSERT_TRUE(has(otaReasonText("rejected"), "force"));
    TEST_ASSERT_EQUAL_STRING("", otaReasonText("not_newer"));
    TEST_ASSERT_EQUAL_STRING("", otaReasonText(nullptr));
}
void test_console_check_force_and_update_force() {
    Rig r;
    reject(r, "0.4.1");
    char out[768];
    otaConsoleCommand(&r.svc, "check", "", out, sizeof out);
    TEST_ASSERT_TRUE_MESSAGE(has(out, "\"code\":\"rejected\""), out);
    TEST_ASSERT_TRUE_MESSAGE(has(out, "\"hint\":"), out);
    TEST_ASSERT_FALSE(has(out, "rejected_offer"));
    otaConsoleCommand(&r.svc, "check", "", out, sizeof out, true);
    TEST_ASSERT_TRUE_MESSAGE(has(out, "\"rejected_offer\":\"0.4.1\""), out);
    JsonDocument d; parse(d, out);
    otaConsoleCommand(&r.svc, "update", "0.4.1", out, sizeof out);
    TEST_ASSERT_TRUE_MESSAGE(has(out, "\"code\":\"rejected\""), out);
    otaConsoleCommand(&r.svc, "update", "0.4.1", out, sizeof out, true);
    TEST_ASSERT_TRUE_MESSAGE(has(out, "started"), out);
    TEST_ASSERT_TRUE_MESSAGE(has(out, "\"forced\":true"), out);
    JsonDocument e; parse(e, out);
    otaConsoleCommand(&r.svc, "status", "", out, sizeof out);
    TEST_ASSERT_TRUE_MESSAGE(has(out, "\"rejected\":[\"0.4.1\"]"), out);
}
void test_console_ota_commands() {
    Rig r;
    char out[400];
    otaConsoleCommand(&r.svc, "status", "", out, sizeof out);
    TEST_ASSERT_TRUE(has(out, "\"state\":\"idle\""));
    otaConsoleCommand(&r.svc, "check", "", out, sizeof out);
    TEST_ASSERT_TRUE(has(out, "none"));
    TEST_ASSERT_TRUE(has(out, "0.4.1"));
    otaConsoleCommand(&r.svc, "update", "", out, sizeof out);
    TEST_ASSERT_TRUE(has(out, "error"));
    TEST_ASSERT_TRUE(has(out, "exact"));
    otaConsoleCommand(&r.svc, "update", "latest", out, sizeof out);
    TEST_ASSERT_TRUE(has(out, "version_mismatch"));
    TEST_ASSERT_EQUAL(0, r.eng.count("update"));
    otaConsoleCommand(&r.svc, "update", "0.4.1", out, sizeof out);
    TEST_ASSERT_TRUE(has(out, "started"));
    otaConsoleCommand(&r.svc, "bogus", "", out, sizeof out);
    TEST_ASSERT_TRUE(has(out, "error"));
    otaConsoleCommand(nullptr, "status", "", out, sizeof out);
    TEST_ASSERT_TRUE(has(out, "not available"));
}
void test_status_line_suffix_is_brief_and_empty_when_idle() {
    fota::OtaStatus s{TEST_FW_VERSION, "app0", fota::State::idle, fota::LastResult(), "", fota::Reason::none, 0, 0, false, 0, nullptr};
    char b[64];
    TEST_ASSERT_EQUAL(0, (int)otaStatusSuffix(s, b, sizeof b));
    TEST_ASSERT_EQUAL_STRING("", b);
    s.state = fota::State::ok;
    TEST_ASSERT_EQUAL(0, (int)otaStatusSuffix(s, b, sizeof b));
    s.state = fota::State::downloading; s.progress_bytes = 450; s.total_bytes = 1000;
    otaStatusSuffix(s, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING(" ota=downloading 45%", b);
    s.state = fota::State::available; s.available_version = "0.4.1";
    otaStatusSuffix(s, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING(" ota=available 0.4.1", b);
    s.state = fota::State::pending_verify;
    otaStatusSuffix(s, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING(" ota=pending_verify", b);
    s.state = fota::State::downloading; s.total_bytes = 0;
    otaStatusSuffix(s, b, sizeof b);
    TEST_ASSERT_EQUAL_STRING(" ota=downloading", b);
}


// config_set (D25) refuses while a download / verify / reboot / self-test is in progress or an update is queued
void test_busy_is_true_while_an_update_is_queued_or_running() {
    Rig r;
    TEST_ASSERT_FALSE(r.svc.busy());
    TEST_ASSERT_TRUE(r.svc.check().ok);
    TEST_ASSERT_FALSE_MESSAGE(r.svc.busy(), "an available update is not busy");
    TEST_ASSERT_TRUE(r.svc.update("0.4.1").ok);
    TEST_ASSERT_TRUE_MESSAGE(r.svc.busy(), "queued");
    r.svc.tick(1000);
    TEST_ASSERT_TRUE(r.eng.state == fota::State::downloading);
    TEST_ASSERT_TRUE(r.svc.busy());
    for (fota::State s : {fota::State::verifying, fota::State::rebooting, fota::State::pending_verify}) {
        r.eng.state = s;
        TEST_ASSERT_TRUE(r.svc.busy());
    }
    for (fota::State s : {fota::State::idle, fota::State::ok, fota::State::failed, fota::State::available}) {
        Rig q;
        q.eng.state = s;
        TEST_ASSERT_FALSE(q.svc.busy());
    }
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_auto_mode_parse_and_names);
    RUN_TEST(test_channel_validation_only_stable_and_beta);
    RUN_TEST(test_manifest_url_and_library_config_know_the_dev_channel);
    RUN_TEST(test_status_json_lists_the_rejected_versions_only_when_there_are_some);
    RUN_TEST(test_status_json_at_its_worst_case_fits_OTA_STATUS_JSON_MAX);
    RUN_TEST(test_status_json_starts_with_the_device_identity_empty_until_set);
    RUN_TEST(test_status_json_carries_the_device_id_and_name_first);
    RUN_TEST(test_status_json_identity_is_bounded_and_always_valid_json);
    RUN_TEST(test_a_rejected_offer_is_never_available_and_never_auto_installed);
    RUN_TEST(test_a_forced_check_names_the_rejected_version_the_server_offers_but_does_not_make_it_available);
    RUN_TEST(test_update_of_a_rejected_version_without_force_says_rejected);
    RUN_TEST(test_forced_update_runs_a_forced_check_and_installs_only_the_offered_rejected_version);
    RUN_TEST(test_forced_update_still_obeys_the_check_the_device_and_busy);
    RUN_TEST(test_a_normal_update_after_a_forced_one_is_not_forced);
    RUN_TEST(test_reason_text_for_rejected);
    RUN_TEST(test_console_check_force_and_update_force);
    RUN_TEST(test_interval_hours_range);
    RUN_TEST(test_status_json_has_the_documented_keys);
    RUN_TEST(test_status_json_after_a_check_and_during_a_download);
    RUN_TEST(test_status_json_shows_the_channel_the_auto_mode_and_what_the_self_test_waits_for);
    RUN_TEST(test_status_json_too_small_buffer_returns_zero);
    RUN_TEST(test_overview_for_the_device_info_tool);
    RUN_TEST(test_check_closes_mqtt_for_the_duration_and_reopens_it_afterwards);
    RUN_TEST(test_check_without_news_reports_the_reason);
    RUN_TEST(test_check_never_installs_and_never_touches_the_output);
    RUN_TEST(test_check_while_downloading_or_pending_verify_is_busy_and_does_nothing);
    RUN_TEST(test_update_requires_an_exact_version);
    RUN_TEST(test_update_without_a_verified_available_version_is_refused);
    RUN_TEST(test_update_returns_started_immediately_and_downloads_in_the_loop);
    RUN_TEST(test_second_update_while_one_is_queued_or_running_is_busy);
    RUN_TEST(test_download_failure_gives_mqtt_back_but_a_running_download_keeps_it_closed);
    RUN_TEST(test_update_refusal_by_the_library_recheck_is_reported_in_the_status_and_releases_mqtt);
    RUN_TEST(test_auto_off_never_checks);
    RUN_TEST(test_auto_check_runs_one_interval_after_boot_then_every_interval_and_never_installs);
    RUN_TEST(test_auto_install_installs_when_allowed);
    RUN_TEST(test_auto_install_waits_for_the_next_interval_when_the_device_says_no);
    RUN_TEST(test_auto_install_with_nothing_new_does_not_update);
    RUN_TEST(test_auto_is_skipped_while_wifi_is_down_busy_or_pending_verify_without_closing_mqtt);
    RUN_TEST(test_auto_interval_is_clamped_to_the_documented_range);
    RUN_TEST(test_a_long_interval_does_not_overflow_32_bit_milliseconds);
    RUN_TEST(test_console_ota_commands);
    RUN_TEST(test_status_line_suffix_is_brief_and_empty_when_idle);
    RUN_TEST(test_busy_is_true_while_an_update_is_queued_or_running);
    return UNITY_END();
}
