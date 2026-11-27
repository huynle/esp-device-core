#include <unity.h>
#include <ArduinoJson.h>
#include <string>
#include "edc/portal.h"

using MemConfigStore = MemConfigStoreT<CoreConfig>;
static const char* SECRET_WIFI = "wifiSECRET-xyz123";
static const char* SECRET_TOKEN = "mgt_TOKENSECRET_abcdef";
static const char* SECRET_MQTT = "mqttSECRET-pw";
static const char* SECRET_OTA = "otaSECRET-pw";
static const char* SECRET_PIN = "73190284";

static CoreConfig live;
static MemConfigStore store;
static PortalLogic* portal;

static CoreConfig configured() {
    CoreConfig c; initCoreDefaults(c, "1a2b", SECRET_PIN);
    c.wifi_ssid = "HomeNet"; c.wifi_pass = SECRET_WIFI; c.gateway_host = "gw.example.org"; c.tunnel_token = SECRET_TOKEN;
    c.mqtt_enabled = true; c.mqtt_host = "10.0.0.2"; c.mqtt_user = "mu"; c.mqtt_pass = SECRET_MQTT; c.ota_password = SECRET_OTA;
    return c;
}
static void fresh(const CoreConfig& c) {
    live.assignFrom(c); store = MemConfigStore(); delete portal;
    portal = new PortalLogic(live, store, "1.2.3");
}
void setUp() { deviceRegistry().resetProduct(); deviceRegistry().profile().slug = "dev"; deviceRegistry().profile().portal_title = "Lamp setup"; fresh(configured()); }
void tearDown() {}

static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }
static bool leaks(const std::string& t) {
    for (const char* s : {SECRET_WIFI, SECRET_TOKEN, SECRET_MQTT, SECRET_OTA, SECRET_PIN}) if (has(t, s)) return true;
    return false;
}
static HttpRequest get(const char* path) { HttpRequest r; r.method = "GET"; r.path = path; return r; }
static HttpRequest post(const char* path, const std::string& body, const char* ct = "application/x-www-form-urlencoded") {
    HttpRequest r; r.method = "POST"; r.path = path; r.body = body; r.contentType = ct; return r;
}
static uint64_t T = 10000;
static HttpResponse send(const HttpRequest& r) { T += 5000; return portal->handle(r, T); }   // well spaced in time
static const char* FULL_FORM =
    "device_name=bench-7&ssid_choice=&ssid_manual=NewNet&wifi_pass=newpass1234&gateway_host=gw2.example.org&gateway_port=8443"
    "&tunnel_token=mgt_NEWTOKEN12345&mqtt_enabled=on&mqtt_host=10.9.9.9&mqtt_port=1884&mqtt_user=bob&mqtt_pass=bobpass99"
    "&mqtt_tls_form=1&mqtt_tls=on&mqtt_prefix=lab/lamp"
    "&max_vset=15&max_iset=3.5&max_power=800&max_lease_s=600&default_lease_s=30";

// ================================================================ helpers
void test_html_escape() {
    TEST_ASSERT_EQUAL_STRING("&lt;script&gt;alert(&quot;x&quot;)&lt;/script&gt; &amp; &#39;", htmlEscape("<script>alert(\"x\")</script> & '").c_str());
    TEST_ASSERT_EQUAL_STRING("plain", htmlEscape("plain").c_str());
}
void test_url_decode() {
    std::string o;
    TEST_ASSERT_TRUE(urlDecode("a+b%20c%2Fd%C3%A9", o));
    TEST_ASSERT_EQUAL_STRING("a b c/d\xC3\xA9", o.c_str());
    TEST_ASSERT_FALSE(urlDecode("bad%zz", o));
    TEST_ASSERT_FALSE(urlDecode("trunc%2", o));
    TEST_ASSERT_FALSE(urlDecode("trunc%", o));
}
void test_parse_form() {
    std::map<std::string, std::string> m;
    TEST_ASSERT_TRUE(parseForm("a=1&b=two+words&c=&d=%26%3D", m));
    TEST_ASSERT_EQUAL_STRING("1", m["a"].c_str());
    TEST_ASSERT_EQUAL_STRING("two words", m["b"].c_str());
    TEST_ASSERT_EQUAL_STRING("", m["c"].c_str());
    TEST_ASSERT_EQUAL_STRING("&=", m["d"].c_str());
    m.clear();
    TEST_ASSERT_TRUE(parseForm("", m));
    TEST_ASSERT_EQUAL(0, m.size());
    TEST_ASSERT_TRUE(parseForm("k=1&k=2", m));
    TEST_ASSERT_EQUAL_STRING("2", m["k"].c_str());                     // last wins
    TEST_ASSERT_FALSE(parseForm("a=%zz", m));
    std::string many;
    for (int i = 0; i < 40; i++) many += "k" + std::to_string(i) + "=1&";
    TEST_ASSERT_FALSE(parseForm(many, m));                              // too many fields
}

// ================================================================ HTTP parsing / serialisation
void test_parser_simple_get_with_query() {
    HttpRequestParser p;
    std::string r = "GET /status?x=1#frag HTTP/1.1\r\nHost: 192.168.4.1\r\nUser-Agent: t\r\n\r\n";
    TEST_ASSERT_TRUE(p.feed(r.data(), r.size()) == HttpRequestParser::State::Complete);
    TEST_ASSERT_EQUAL_STRING("GET", p.request().method.c_str());
    TEST_ASSERT_EQUAL_STRING("/status", p.request().path.c_str());
}
void test_parser_post_body_split_across_feeds() {
    HttpRequestParser p;
    std::string head = "POST /save HTTP/1.1\r\nhost: x\r\nCONTENT-TYPE: Application/X-WWW-Form-Urlencoded; charset=UTF-8\r\ncontent-length: 9\r\n\r\nab";
    TEST_ASSERT_TRUE(p.feed(head.data(), head.size()) == HttpRequestParser::State::NeedMore);
    std::string rest = "=1&c=";
    TEST_ASSERT_TRUE(p.feed(rest.data(), rest.size()) == HttpRequestParser::State::NeedMore);
    std::string last = "d2";
    TEST_ASSERT_TRUE(p.feed(last.data(), last.size()) == HttpRequestParser::State::Complete);
    TEST_ASSERT_EQUAL_STRING("ab=1&c=d2", p.request().body.c_str());
    TEST_ASSERT_TRUE(has(p.request().contentType, "application/x-www-form-urlencoded"));
}
void test_parser_byte_by_byte() {
    HttpRequestParser p;
    std::string r = "POST /save HTTP/1.1\r\nContent-Length: 3\r\nContent-Type: application/x-www-form-urlencoded\r\n\r\na=1";
    HttpRequestParser::State s = HttpRequestParser::State::NeedMore;
    for (char c : r) s = p.feed(&c, 1);
    TEST_ASSERT_TRUE(s == HttpRequestParser::State::Complete);
    TEST_ASSERT_EQUAL_STRING("a=1", p.request().body.c_str());
}
void test_parser_rejects_oversized_body_before_reading_it() {
    HttpRequestParser p;
    std::string r = "POST /save HTTP/1.1\r\nContent-Length: 2049\r\n\r\n";
    TEST_ASSERT_TRUE(p.feed(r.data(), r.size()) == HttpRequestParser::State::Error);
    TEST_ASSERT_EQUAL(413, p.errorStatus());
    HttpRequestParser ok;
    std::string r2 = "POST /save HTTP/1.1\r\nContent-Length: 2048\r\n\r\n";
    TEST_ASSERT_TRUE(ok.feed(r2.data(), r2.size()) == HttpRequestParser::State::NeedMore);
}
void test_parser_errors() {
    struct { const char* req; int status; } cases[] = {
        {"GARBAGE\r\n\r\n", 400},
        {"GET / HTTP/1.1 extra\r\n\r\n", 400},
        {"GET http://evil/ HTTP/1.1\r\n\r\n", 400},
        {"GET nopath HTTP/1.1\r\n\r\n", 400},
        {"GET / SPDY/3\r\n\r\n", 400},
        {"POST /save HTTP/1.1\r\n\r\n", 411},
        {"POST /save HTTP/1.1\r\nContent-Length: abc\r\n\r\n", 400},
        {"POST /save HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", 400},
    };
    for (auto& c : cases) {
        HttpRequestParser p;
        TEST_ASSERT_TRUE_MESSAGE(p.feed(c.req, strlen(c.req)) == HttpRequestParser::State::Error, c.req);
        TEST_ASSERT_EQUAL_MESSAGE(c.status, p.errorStatus(), c.req);
    }
    HttpRequestParser big;
    std::string junk(PORTAL_MAX_HEAD + 10, 'a');
    TEST_ASSERT_TRUE(big.feed(junk.data(), junk.size()) == HttpRequestParser::State::Error);
    TEST_ASSERT_EQUAL(431, big.errorStatus());
}
void test_serialize_response() {
    HttpResponse r; r.status = 200; r.body = "hello"; r.contentType = "text/plain";
    std::string s = serializeResponse(r);
    TEST_ASSERT_TRUE(s.compare(0, 15, "HTTP/1.1 200 OK") == 0);
    TEST_ASSERT_TRUE(has(s, "Content-Length: 5\r\n"));
    TEST_ASSERT_TRUE(has(s, "Content-Type: text/plain\r\n"));
    TEST_ASSERT_TRUE(has(s, "Cache-Control: no-store"));
    TEST_ASSERT_TRUE(has(s, "Connection: close\r\n"));
    TEST_ASSERT_TRUE(has(s, "X-Content-Type-Options: nosniff"));
    TEST_ASSERT_TRUE(has(s, "\r\n\r\nhello"));
    HttpResponse nf; nf.status = 404;
    TEST_ASSERT_TRUE(has(serializeResponse(nf), "404 Not Found"));
    HttpResponse rl; rl.status = 429; rl.extraHeaders.push_back({"Retry-After", "2"});
    std::string s2 = serializeResponse(rl);
    TEST_ASSERT_TRUE(has(s2, "429"));
    TEST_ASSERT_TRUE(has(s2, "Retry-After: 2\r\n"));
}

// ================================================================ routes
void test_index_has_no_external_assets_or_scripts() {
    std::string b = send(get("/")).body;
    TEST_ASSERT_FALSE(has(b, "http://"));
    TEST_ASSERT_FALSE(has(b, "https://"));
    TEST_ASSERT_FALSE(has(b, "<script"));
    TEST_ASSERT_FALSE(has(b, "<link"));
    TEST_ASSERT_FALSE(has(b, "src="));
    TEST_ASSERT_FALSE(has(b, "@import"));
}
void test_index_never_renders_secrets_and_shows_set_unset() {
    std::string b = send(get("/")).body;
    TEST_ASSERT_FALSE_MESSAGE(leaks(b), "secret in index page");
    TEST_ASSERT_TRUE(has(b, "currently set"));
    { CoreConfig e; initCoreDefaults(e, "1a2b", SECRET_PIN); fresh(e); }
    std::string e = send(get("/")).body;
    TEST_ASSERT_FALSE(leaks(e));
    TEST_ASSERT_TRUE(has(e, "not set"));
    TEST_ASSERT_FALSE(has(e, "type=\"password\" name=\"tunnel_token\" value"));
}
void test_all_rendered_values_are_html_escaped() {
    const char* EVIL = "\"><script>alert(1)</script>";
    CoreConfig c = configured();
    c.device_name = EVIL; c.wifi_ssid = EVIL; c.gateway_host = EVIL; c.mqtt_host = EVIL; c.mqtt_user = EVIL; c.mqtt_prefix = EVIL;
    fresh(c);
    portal->setScanResults({EVIL, "<b>x</b>"});
    std::string b = send(get("/")).body;
    TEST_ASSERT_FALSE(has(b, "<script>alert(1)"));
    TEST_ASSERT_FALSE(has(b, "<b>x</b>"));
    TEST_ASSERT_TRUE(has(b, "&lt;script&gt;alert(1)&lt;/script&gt;"));
    TEST_ASSERT_TRUE(has(b, "&quot;&gt;&lt;script"));
}
void test_status_is_json_masked_with_version() {
    HttpResponse r = send(get("/status"));
    TEST_ASSERT_EQUAL(200, r.status);
    TEST_ASSERT_TRUE(has(r.contentType, "application/json"));
    TEST_ASSERT_FALSE(leaks(r.body));
    JsonDocument d;
    TEST_ASSERT_FALSE(deserializeJson(d, r.body));
    TEST_ASSERT_EQUAL_STRING("1.2.3", d["fw_version"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("set", d["tunnel_token"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("set", d["setup_pin"].as<const char*>());
}
void test_every_other_route_is_404_and_there_is_no_device_control() {
    struct { const char* m; const char* p; } cases[] = {
        {"GET", "/save"}, {"POST", "/"}, {"POST", "/status"}, {"DELETE", "/"}, {"PUT", "/save"}, {"HEAD", "/"}, {"GET", "/generate_204"},
        {"GET", "/hotspot-detect.html"}, {"GET", "/mcp"}, {"POST", "/mcp"}, {"GET", "/output_on"}, {"POST", "/api/output"}, {"GET", "/index.html"},
        {"GET", "/status/"}, {"GET", ""}, {"OPTIONS", "/"},
    };
    for (auto& c : cases) {
        HttpRequest r; r.method = c.m; r.path = c.p; r.body = "x=1"; r.contentType = "application/x-www-form-urlencoded";
        HttpResponse resp = send(r);
        TEST_ASSERT_EQUAL_MESSAGE(404, resp.status, c.p);
        TEST_ASSERT_FALSE(has(resp.body, c.p[0] ? c.p : "\x01"));          // does not reflect the path
    }
    TEST_ASSERT_EQUAL(0, store.saves);
}
void test_no_store_headers_on_every_status_code() {
    std::vector<HttpResponse> rs;
    rs.push_back(send(get("/")));
    rs.push_back(send(get("/status")));
    rs.push_back(send(get("/nope")));
    rs.push_back(send(post("/save", "device_name=BAD NAME")));
    for (auto& r : rs) TEST_ASSERT_TRUE(has(serializeResponse(r), "Cache-Control: no-store"));
}

// ================================================================ /save
void test_form_shows_tls_checked_and_warns_loudly_when_plain() {
    std::string on = send(get("/")).body;
    TEST_ASSERT_TRUE(has(on, "name=\"mqtt_tls\" checked"));
    TEST_ASSERT_TRUE(has(on, "value=\"1\""));                                              // the form marker
    TEST_ASSERT_FALSE(has(on, "UNENCRYPTED"));
    CoreConfig c = configured();
    c.mqtt_tls = false; c.mqtt_port = 1883;
    fresh(c);
    std::string off = send(get("/")).body;
    TEST_ASSERT_FALSE(has(off, "name=\"mqtt_tls\" checked"));
    TEST_ASSERT_TRUE_MESSAGE(has(off, "UNENCRYPTED"), "plain MQTT must be flagged on the page");
    TEST_ASSERT_FALSE(leaks(off));
}
void test_ssid_manual_overrides_dropdown_and_dropdown_used_otherwise() {
    send(post("/save", "ssid_choice=Listed&ssid_manual=Typed"));
    TEST_ASSERT_EQUAL_STRING("Typed", store.data.wifi_ssid.c_str());
    send(post("/save", "ssid_choice=Listed&ssid_manual="));
    TEST_ASSERT_EQUAL_STRING("Listed", store.data.wifi_ssid.c_str());
    send(post("/save", "ssid_choice=&ssid_manual="));
    TEST_ASSERT_EQUAL_STRING("Listed", store.data.wifi_ssid.c_str());     // neither => keep
    send(post("/save", "ssid_manual=My+Cafe+%C3%A9"));
    TEST_ASSERT_EQUAL_STRING("My Cafe \xC3\xA9", store.data.wifi_ssid.c_str());
}
void test_wifi_open_checkbox_clears_password() {
    send(post("/save", "ssid_manual=OpenNet&wifi_open=on&wifi_pass=ignored123"));
    TEST_ASSERT_EQUAL_STRING("OpenNet", store.data.wifi_ssid.c_str());
    TEST_ASSERT_EQUAL(0, store.data.wifi_pass.size());
}
void test_save_request_checks() {
    HttpResponse a = send(post("/save", "device_name=x", "text/plain"));
    TEST_ASSERT_EQUAL(415, a.status);
    HttpResponse b = send(post("/save", std::string(PORTAL_MAX_BODY + 1, 'a')));
    TEST_ASSERT_EQUAL(413, b.status);
    HttpResponse c = send(post("/save", std::string(PORTAL_MAX_BODY, 'a')));
    TEST_ASSERT_EQUAL(400, c.status);                                        // size ok, malformed form (no '=') / validation
    HttpResponse d = send(post("/save", "device_name=%zz"));
    TEST_ASSERT_EQUAL(400, d.status);
    TEST_ASSERT_EQUAL(0, store.saves);
}
void test_store_failure_is_500_and_does_not_change_live_config() {
    store.failSave = true;
    CoreConfig before = live;
    HttpResponse r = send(post("/save", FULL_FORM));
    TEST_ASSERT_EQUAL(500, r.status);
    TEST_ASSERT_TRUE(live == before);
    TEST_ASSERT_FALSE(portal->saved());
    TEST_ASSERT_EQUAL(0, r.rebootAfterMs);
}
void test_error_page_escapes_html() {
    HttpResponse r = send(post("/save", "device_name=%3Cscript%3E"));
    TEST_ASSERT_EQUAL(400, r.status);
    TEST_ASSERT_FALSE(has(r.body, "<script>"));
}


// ================================================================ the full flows, with a fake product extension
struct LampExt : IPortalExtension {
    std::string renderFields(const CoreConfig&) const override {
        return "<fieldset><legend>Lamp</legend>" + portalTextInput("Brightness", "brightness", "50", "inputmode=\"numeric\"") + "</fieldset>";
    }
    void applyForm(const std::map<std::string, std::string>& f, CoreConfig& c, std::vector<std::string>& errors) const override {
        auto it = f.find("brightness");
        if (it == f.end() || it->second.empty()) return;
        if (it->second == "999") { errors.push_back("brightness: too bright"); return; }
        c.device_name = "lit-" + it->second;      // observable effect of the extension on the config
    }
};
static LampExt lampExt;
static const std::string FULL = "device_name=bench-9&ssid_manual=Net&wifi_pass=newpassw0rd&gateway_host=gw2.example.org&gateway_port=8443&tunnel_token=mgt_newtoken1"
                                "&mqtt_enabled=on&mqtt_tls_form=1&mqtt_tls=on&mqtt_host=mq.example.org&mqtt_port=8883&mqtt_user=u2&mqtt_pass=mqttnew123&mqtt_prefix=lab/x";

void test_the_index_has_every_core_field_the_title_and_the_extension_fields() {
    deviceRegistry().profile().portal = &lampExt;
    HttpResponse r = portal->handle(get("/"), 0);
    TEST_ASSERT_EQUAL(200, r.status);
    for (const char* f : {"name=\"device_name\"", "name=\"ssid_choice\"", "name=\"ssid_manual\"", "name=\"wifi_pass\"", "name=\"gateway_host\"", "name=\"gateway_port\"", "name=\"tunnel_token\"",
                          "name=\"mqtt_enabled\"", "name=\"mqtt_tls\"", "name=\"mqtt_host\"", "name=\"mqtt_port\"", "name=\"mqtt_user\"", "name=\"mqtt_pass\"", "name=\"mqtt_prefix\"",
                          "name=\"brightness\"", "<title>Lamp setup</title>", "<h1>Lamp setup</h1>", "dev/&lt;device name&gt;"})
        TEST_ASSERT_TRUE_MESSAGE(has(r.body, f), f);
    TEST_ASSERT_FALSE_MESSAGE(leaks(r.body), "no secret value is ever rendered");
    TEST_ASSERT_TRUE(has(r.body, "currently set - leave empty to keep"));
    TEST_ASSERT_FALSE(has(r.body, "name=\"setup_pin\""));
    TEST_ASSERT_FALSE(has(r.body, "name=\"ota_password\""));
}
void test_without_an_extension_the_form_still_works() {
    HttpResponse g = portal->handle(get("/"), 0);
    TEST_ASSERT_TRUE(has(g.body, "Save and reboot"));
    HttpResponse r = portal->handle(post("/save", FULL), 0);
    TEST_ASSERT_EQUAL(200, r.status);
    TEST_ASSERT_EQUAL_STRING("bench-9", live.device_name.c_str());
}
void test_a_full_save_validates_persists_replaces_the_live_config_and_reboots() {
    deviceRegistry().profile().portal = &lampExt;
    HttpResponse r = portal->handle(post("/save", FULL + "&brightness=70"), 0);
    TEST_ASSERT_EQUAL(200, r.status);
    TEST_ASSERT_EQUAL(PORTAL_REBOOT_DELAY_MS, (int)r.rebootAfterMs);
    TEST_ASSERT_EQUAL(1, store.saves);
    TEST_ASSERT_TRUE(portal->saved());
    TEST_ASSERT_EQUAL_STRING_MESSAGE("lit-70", live.device_name.c_str(), "the extension's change reached the live config");
    TEST_ASSERT_EQUAL_STRING("gw2.example.org", live.gateway_host.c_str());
    TEST_ASSERT_EQUAL(8443, live.gateway_port);
    TEST_ASSERT_EQUAL_STRING("lab/x", live.mqtt_prefix.c_str());
    TEST_ASSERT_EQUAL_STRING("newpassw0rd", live.wifi_pass.c_str());
    TEST_ASSERT_FALSE(leaks(r.body));
}
void test_empty_secret_fields_keep_the_existing_values_and_the_form_cannot_touch_pin_ota_or_auth() {
    HttpResponse r = portal->handle(post("/save", "gateway_host=gw3.example.org&wifi_pass=&tunnel_token=&mqtt_pass=&setup_pin=00000000&ota_password=hijacked1&gateway_auth=1&ota_auto=install&ota_channel=beta"), 0);
    TEST_ASSERT_EQUAL(200, r.status);
    TEST_ASSERT_EQUAL_STRING(SECRET_WIFI, live.wifi_pass.c_str());
    TEST_ASSERT_EQUAL_STRING(SECRET_TOKEN, live.tunnel_token.c_str());
    TEST_ASSERT_EQUAL_STRING(SECRET_MQTT, live.mqtt_pass.c_str());
    TEST_ASSERT_EQUAL_STRING(SECRET_PIN, live.setup_pin.c_str());
    TEST_ASSERT_EQUAL_STRING(SECRET_OTA, live.ota_password.c_str());
    TEST_ASSERT_TRUE(live.gateway_auth == GatewayAuth::TunnelToken);
    TEST_ASSERT_EQUAL_STRING("off", live.ota_auto.c_str());
    TEST_ASSERT_EQUAL_STRING("stable", live.ota_channel.c_str());
}
// The portal never sets the channel (it is a console setting); a save keeps what the build allows.
void test_the_portal_cannot_select_dev_and_a_dev_build_keeps_its_dev_channel() {
    HttpResponse r = portal->handle(post("/save", "gateway_host=gw3.example.org&ota_channel=dev"), 0);
    TEST_ASSERT_EQUAL(200, r.status);
    TEST_ASSERT_EQUAL_STRING("stable", live.ota_channel.c_str());

    CoreConfig c = configured();                    // production build, a "dev" somehow in the live config: refused, nothing saved
    c.ota_channel = "dev";
    fresh(c);
    int saves = store.saves;
    r = portal->handle(post("/save", "gateway_host=gw4.example.org"), 0);
    TEST_ASSERT_EQUAL(400, r.status);
    TEST_ASSERT_TRUE(has(r.body, "ota_channel"));
    TEST_ASSERT_EQUAL(saves, store.saves);

    deviceRegistry().profile().allow_dev_channel = true;   // a bench build: the same save goes through and keeps dev
    fresh(c);
    r = portal->handle(post("/save", "gateway_host=gw4.example.org"), 0);
    TEST_ASSERT_EQUAL(200, r.status);
    TEST_ASSERT_EQUAL_STRING("dev", live.ota_channel.c_str());
}
void test_a_failed_validation_is_400_lists_the_errors_and_saves_nothing() {
    CoreConfig before = live;
    HttpResponse r = portal->handle(post("/save", "gateway_host=http%3A%2F%2Fbad&gateway_port=99999&mqtt_port=x"), 0);
    TEST_ASSERT_EQUAL(400, r.status);
    TEST_ASSERT_TRUE(has(r.body, "gateway_host"));
    TEST_ASSERT_TRUE(has(r.body, "gateway_port"));
    TEST_ASSERT_TRUE(has(r.body, "mqtt_port"));
    TEST_ASSERT_EQUAL(0, store.saves);
    TEST_ASSERT_TRUE(before == live);
    TEST_ASSERT_FALSE(portal->saved());
    TEST_ASSERT_FALSE(leaks(r.body));
}
void test_the_extension_can_reject_and_its_errors_are_listed_with_the_core_ones() {
    deviceRegistry().profile().portal = &lampExt;
    CoreConfig before = live;
    HttpResponse r = portal->handle(post("/save", "gateway_port=70000&brightness=999"), 0);
    TEST_ASSERT_EQUAL(400, r.status);
    TEST_ASSERT_TRUE(has(r.body, "brightness: too bright"));
    TEST_ASSERT_TRUE(has(r.body, "gateway_port"));
    TEST_ASSERT_TRUE(before == live);
    TEST_ASSERT_EQUAL(0, store.saves);
}
void test_the_tls_and_mqtt_checkboxes_only_change_on_a_real_form_submit() {
    live.mqtt_tls = true; live.mqtt_enabled = true;
    portal->handle(post("/save", "gateway_host=gw.example.org"), 0);
    TEST_ASSERT_TRUE_MESSAGE(live.mqtt_tls, "no mqtt_tls_form marker: the TLS flag is left alone");
    TEST_ASSERT_FALSE_MESSAGE(live.mqtt_enabled, "an unchecked mqtt_enabled box means off");
    fresh(configured());
    portal->handle(post("/save", "mqtt_tls_form=1&mqtt_enabled=on"), 0);
    TEST_ASSERT_FALSE_MESSAGE(live.mqtt_tls, "the form was submitted with the TLS box unchecked");
}
void test_a_write_failure_is_a_500_and_leaves_the_live_config() {
    store.failSave = true;
    CoreConfig before = live;
    HttpResponse r = portal->handle(post("/save", "device_name=other-name"), 0);
    TEST_ASSERT_EQUAL(500, r.status);
    TEST_ASSERT_TRUE(before == live);
    TEST_ASSERT_FALSE(portal->saved());
}
void test_saves_are_rate_limited_to_one_per_two_seconds_and_failed_attempts_count() {
    HttpResponse bad = portal->handle(post("/save", "gateway_port=0"), 1000);
    TEST_ASSERT_EQUAL(400, bad.status);
    HttpResponse limited = portal->handle(post("/save", "gateway_host=gw.example.org"), 2500);
    TEST_ASSERT_EQUAL(429, limited.status);
    TEST_ASSERT_EQUAL(0, store.saves);
    HttpResponse ok = portal->handle(post("/save", "gateway_host=gw.example.org"), 3001);
    TEST_ASSERT_EQUAL(200, ok.status);
    TEST_ASSERT_EQUAL(200, portal->handle(get("/"), 3002).status);
    TEST_ASSERT_EQUAL(200, portal->handle(get("/status"), 3003).status);
}
void test_status_is_the_masked_registry_document() {
    HttpResponse r = portal->handle(get("/status"), 0);
    TEST_ASSERT_EQUAL_STRING("application/json", r.contentType.c_str());
    TEST_ASSERT_FALSE(leaks(r.body));
    JsonDocument d; TEST_ASSERT_FALSE(deserializeJson(d, r.body));
    TEST_ASSERT_EQUAL_STRING("1.2.3", d["fw_version"].as<const char*>());
    TEST_ASSERT_EQUAL_STRING("set", d["wifi_pass"].as<const char*>());
    TEST_ASSERT_EQUAL(404, portal->handle(get("/nope"), 0).status);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_html_escape);
    RUN_TEST(test_url_decode);
    RUN_TEST(test_parse_form);
    RUN_TEST(test_parser_simple_get_with_query);
    RUN_TEST(test_parser_post_body_split_across_feeds);
    RUN_TEST(test_parser_byte_by_byte);
    RUN_TEST(test_parser_rejects_oversized_body_before_reading_it);
    RUN_TEST(test_parser_errors);
    RUN_TEST(test_serialize_response);
    RUN_TEST(test_index_has_no_external_assets_or_scripts);
    RUN_TEST(test_index_never_renders_secrets_and_shows_set_unset);
    RUN_TEST(test_all_rendered_values_are_html_escaped);
    RUN_TEST(test_status_is_json_masked_with_version);
    RUN_TEST(test_every_other_route_is_404_and_there_is_no_device_control);
    RUN_TEST(test_no_store_headers_on_every_status_code);
    RUN_TEST(test_form_shows_tls_checked_and_warns_loudly_when_plain);
    RUN_TEST(test_ssid_manual_overrides_dropdown_and_dropdown_used_otherwise);
    RUN_TEST(test_wifi_open_checkbox_clears_password);
    RUN_TEST(test_save_request_checks);
    RUN_TEST(test_store_failure_is_500_and_does_not_change_live_config);
    RUN_TEST(test_error_page_escapes_html);
    RUN_TEST(test_the_index_has_every_core_field_the_title_and_the_extension_fields);
    RUN_TEST(test_without_an_extension_the_form_still_works);
    RUN_TEST(test_a_full_save_validates_persists_replaces_the_live_config_and_reboots);
    RUN_TEST(test_empty_secret_fields_keep_the_existing_values_and_the_form_cannot_touch_pin_ota_or_auth);
    RUN_TEST(test_a_failed_validation_is_400_lists_the_errors_and_saves_nothing);
    RUN_TEST(test_the_extension_can_reject_and_its_errors_are_listed_with_the_core_ones);
    RUN_TEST(test_the_tls_and_mqtt_checkboxes_only_change_on_a_real_form_submit);
    RUN_TEST(test_a_write_failure_is_a_500_and_leaves_the_live_config);
    RUN_TEST(test_saves_are_rate_limited_to_one_per_two_seconds_and_failed_attempts_count);
    RUN_TEST(test_status_is_the_masked_registry_document);
    RUN_TEST(test_the_portal_cannot_select_dev_and_a_dev_build_keeps_its_dev_channel);
    return UNITY_END();
}
