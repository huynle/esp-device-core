// Source lints of the ESP-only glue (src/edc/esp/): it cannot run on the host, so the properties that must never regress are pinned by
// reading the source. Every lint here guards a decision with a reason; see docs/decisions.md.
#include <unity.h>
#include <dirent.h>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

void setUp() {}
void tearDown() {}

static bool has(const std::string& s, const char* sub) { return s.find(sub) != std::string::npos; }
static std::string readFile(const std::string& path) {
    std::ifstream f(path);
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
static std::string glue(const char* name) { return readFile(std::string("src/edc/esp/") + name); }
static std::vector<std::string> filesIn(const std::string& dir) {
    std::vector<std::string> out;
    if (DIR* d = opendir(dir.c_str())) {
        while (dirent* e = readdir(d)) {
            std::string n = e->d_name;
            if (n.size() > 2 && n[0] != '.') out.push_back(dir + "/" + n);
        }
        closedir(d);
    }
    return out;
}
static size_t countOf(const std::string& s, const std::string& sub) {
    size_t n = 0, at = 0;
    while ((at = s.find(sub, at)) != std::string::npos) { n++; at += sub.size(); }
    return n;
}

// ---------------------------------------------------------------- the glue exists and is readable from the project dir
void test_the_glue_sources_are_found() {
    for (const char* f : {"esp_glue.cpp", "esp_glue.h", "tunnel_client.h", "mqtt_runtime.cpp", "setup_portal.cpp", "ota_runtime.cpp", "device_runtime.cpp"})
        TEST_ASSERT_TRUE_MESSAGE(!glue(f).empty(), f);
}

// ---------------------------------------------------------------- TLS: always verified, except the explicit debug switch on the tunnel
void test_tls_is_verified_against_the_ca_bundle_and_only_the_tunnel_has_a_debug_switch() {
    const std::string g = glue("esp_glue.cpp");
    TEST_ASSERT_TRUE(has(g, "c.setCACertBundle(b.data, b.len)"));
    const size_t verified = g.find("void edcTlsVerified");
    const size_t tunnel = g.find("void edcTlsForTunnel");
    TEST_ASSERT_TRUE(verified != std::string::npos && tunnel != std::string::npos);
    TEST_ASSERT_EQUAL_MESSAGE(std::string::npos, g.substr(verified, tunnel - verified).find("setInsecure"), "edcTlsVerified can never be insecure");
    TEST_ASSERT_EQUAL_MESSAGE(1, countOf(g, "setInsecure"), "exactly one place can switch certificate checking off");
    const size_t ins = g.find("setInsecure");
    TEST_ASSERT_TRUE_MESSAGE(g.rfind("#if EDC_TLS_INSECURE", ins) > tunnel, "...and only behind the EDC_TLS_INSECURE build flag, inside the tunnel helper");
    TEST_ASSERT_TRUE(has(readFile("src/edc/edc_config.h"), "#define EDC_TLS_INSECURE 0"));
    TEST_ASSERT_TRUE(has(glue("tunnel_client.h"), "edcTlsForTunnel(tls_, 8)"));
}
void test_mqtt_never_disables_certificate_checks_connects_by_host_name_and_has_no_command_path() {
    const std::string m = glue("mqtt_runtime.cpp");
    TEST_ASSERT_FALSE_MESSAGE(has(m, "setInsecure"), "MQTT TLS must never be insecure");
    TEST_ASSERT_FALSE(has(m, "EDC_TLS_INSECURE"));
    TEST_ASSERT_FALSE(has(m, "setPreSharedKey"));
    TEST_ASSERT_TRUE_MESSAGE(has(m, "edcTlsVerified(tls_"), "same CA bundle as the tunnel");
    TEST_ASSERT_TRUE_MESSAGE(has(m, "mqttTransportPlan"), "the transport comes from the tested pure plan");
    TEST_ASSERT_TRUE_MESSAGE(has(m, "plan.server_name"), "connect by host name: SNI + hostname check");
    TEST_ASSERT_TRUE(has(m, "MQTT_BUFFER_BYTES"));
    TEST_ASSERT_FALSE_MESSAGE(has(m, "setBufferSize(768)"), "the old 768 B buffer silently dropped status");
    TEST_ASSERT_FALSE(has(m, ".subscribe("));
    TEST_ASSERT_FALSE(has(m, "setCallback"));
}
void test_the_firmware_download_uses_the_ca_bundle() {
    const std::string o = glue("ota_runtime.cpp");
    TEST_ASSERT_TRUE(has(o, "edcCaBundle()"));
    TEST_ASSERT_TRUE(has(o, "ca.data, ca.len"));
    TEST_ASSERT_FALSE(has(o, "setInsecure"));
}

// ---------------------------------------------------------------- signed OTA
void test_the_librarys_installing_auto_check_is_never_enabled() {
    for (const char* f : {"ota_runtime.cpp", "device_runtime.cpp"}) TEST_ASSERT_FALSE_MESSAGE(has(glue(f), "setAutoCheck(true"), f);
    const std::string svc = readFile("src/edc/ota_service.cpp");
    TEST_ASSERT_FALSE_MESSAGE(has(svc, "setAutoCheck(true"), "the library's auto-check installs on its own and cannot close MQTT first");
    TEST_ASSERT_TRUE(has(svc, "setAutoCheck(false"));
}
void test_ota_checks_and_updates_go_only_through_the_service() {
    for (const char* f : {"ota_runtime.cpp", "device_runtime.cpp"}) {
        const std::string s = glue(f);
        TEST_ASSERT_FALSE_MESSAGE(has(s, "ota().check("), f);
        TEST_ASSERT_FALSE_MESSAGE(has(s, "ota().update("), f);
    }
    TEST_ASSERT_TRUE(has(glue("device_runtime.cpp"), "ota_.tick(now)"));
}
void test_the_rollback_override_of_the_ota_library_is_not_redefined_here() {
    for (const auto& f : filesIn("src/edc")) TEST_ASSERT_FALSE_MESSAGE(has(readFile(f), "verifyRollbackLater"), f.c_str());
    for (const auto& f : filesIn("src/edc/esp")) TEST_ASSERT_FALSE_MESSAGE(has(readFile(f), "verifyRollbackLater"), f.c_str());
}

// ---------------------------------------------------------------- console and the loop
void test_console_output_uses_the_chunked_writer_and_the_tx_timeout_is_never_zero() {
    const std::string r = glue("device_runtime.cpp");
    TEST_ASSERT_FALSE_MESSAGE(has(r, "setTxTimeoutMs(0)"), "a 0 ms TX timeout drops everything past the 256 B CDC ring");
    TEST_ASSERT_TRUE(has(r, "setTxTimeoutMs(10)"));
    TEST_ASSERT_TRUE(has(r, "consoleWriteAll("));
    TEST_ASSERT_TRUE(has(r, "consolePrintln(sink_, out)"));
    TEST_ASSERT_FALSE_MESSAGE(has(r, "Serial.println(out.c_str())"), "console command output must use the chunked writer");
}
void test_the_status_lines_show_min_block_and_sheds() {
    const std::string r = glue("device_runtime.cpp");
    TEST_ASSERT_TRUE_MESSAGE(has(r, "heap=%u maxblk=%u minblk=%u sheds=%u"), "console status text: minblk + sheds");
    TEST_ASSERT_TRUE_MESSAGE(has(r, "heap=%u maxblk=%u minblk=%u minfree=%u sheds=%u mqtt=%s"), "5 s status line: minblk + minfree + sheds");
    TEST_ASSERT_TRUE(has(r, "p.heap_min_largest_block = heap_.minLargestBlock()"));
}
void test_the_heap_watermark_is_sampled_every_loop_before_the_product_and_right_after_the_mqtt_handshake() {
    const std::string r = glue("device_runtime.cpp");
    const size_t loop = r.find("void DeviceRuntime::loop()");
    TEST_ASSERT_TRUE(loop != std::string::npos);
    const size_t sample = r.find("heap_.sample(", loop);
    const size_t tick = r.find("hooks_.tick(now)", loop);
    TEST_ASSERT_TRUE_MESSAGE(sample != std::string::npos && sample < tick, "sampled at the top of loop(), before the product's tick");
    const std::string m = glue("mqtt_runtime.cpp");
    const size_t handshake = m.find("client_.connect(");
    const size_t after = m.find("heap_.sample(", handshake);
    const size_t end = m.find("if (ok) {", handshake);
    TEST_ASSERT_TRUE_MESSAGE(handshake != std::string::npos && after != std::string::npos && after < end, "sampled right after the blocking TLS handshake");
}
void test_the_watchdog_is_fed_around_blocking_handshakes() {
    for (const char* f : {"mqtt_runtime.cpp"}) {
        const std::string s = glue(f);
        TEST_ASSERT_TRUE_MESSAGE(has(s, "esp_task_wdt_delete(nullptr)"), f);
        TEST_ASSERT_TRUE_MESSAGE(has(s, "esp_task_wdt_add(nullptr)"), f);
    }
    const std::string t = glue("tunnel_client.h");
    TEST_ASSERT_TRUE(has(t, "esp_task_wdt_delete(nullptr)"));
    TEST_ASSERT_TRUE(has(t, "esp_task_wdt_add(nullptr)"));
}

// ---------------------------------------------------------------- secrets
void test_no_glue_file_prints_or_logs_a_secret() {
    std::vector<std::string> files = filesIn("src/edc/esp");
    TEST_ASSERT_TRUE(files.size() >= 8);
    for (const auto& f : files) {
        const std::string s = readFile(f);
        // a secret may be handed to the network code, never to a log call
        for (const char* call : {"Serial.print", "Serial.printf", "Serial.println"}) {
            size_t at = 0;
            while ((at = s.find(call, at)) != std::string::npos) {
                const size_t end = s.find(';', at);
                const std::string stmt = s.substr(at, end - at);
                for (const char* secret : {"tunnel_token", "wifi_pass", "mqtt_pass", "ota_password", "setup_pin"})
                    TEST_ASSERT_FALSE_MESSAGE(has(stmt, secret), (f + ": " + stmt).c_str());
                at = end;
            }
        }
    }
    const std::string t = glue("tunnel_client.h");
    TEST_ASSERT_TRUE_MESSAGE(has(t, "req.assign(req.size(), '\\0')"), "the handshake request (it carries the token) is wiped after sending");
}

// ---------------------------------------------------------------- the library is generic: nothing of any product or private deployment in it
void test_no_private_or_product_specific_names_in_the_library() {
    const char* const banned[] = {"huynle.com", "zk10022", "psu_", "PSU_", "Brain", "brain", "ADR", "infra", "k3s", "homelab", "\".local\""};
    std::vector<std::string> files;
    for (const char* d : {"src/edc", "src/edc/esp", "examples/minimal/src", "examples/minimal/include", "docs"})
        for (const auto& f : filesIn(d)) files.push_back(f);
    for (const char* f : {"README.md", "library.json", "platformio.ini"}) files.push_back(f);
    TEST_ASSERT_TRUE(files.size() > 30);
    for (const auto& f : files) {
        std::string s = readFile(f);
        if (f == "test/test_glue_lints/test_glue_lints.cpp") continue;       // this file lists the banned words
        for (const char* b : banned) TEST_ASSERT_FALSE_MESSAGE(has(s, b), (f + " mentions '" + b + "'").c_str());
    }
}

// ---------------------------------------------------------------- the retained MQTT status carries the identity (keys are only ever added)
void test_the_status_publish_adds_the_identity_inside_one_packet() {
    const std::string m = glue("mqtt_runtime.cpp");
    const size_t pub = m.find("hooks_.statusPayload(buf_, sizeof buf_)");
    TEST_ASSERT_TRUE_MESSAGE(pub != std::string::npos, "the product writes its document into the scratch buffer first");
    const size_t add = m.find("mqttStatusWithIdentity(buf_, n, sizeof buf_, topicStatus_.size(), &id)", pub);
    TEST_ASSERT_TRUE_MESSAGE(add != std::string::npos, "then the tested pure splice adds the identity, limited to one packet on the status topic");
    TEST_ASSERT_TRUE(m.find("publish(topicStatus_, n, true)", add) != std::string::npos);
    TEST_ASSERT_TRUE(has(glue("mqtt_runtime.h"), "void setIdentity("));
}
void test_the_runtime_gives_mqtt_the_identity_before_the_product_builds() {
    const std::string r = glue("device_runtime.cpp");
    const size_t ident = r.find("mqtt_.setIdentity(");
    const size_t build = r.find("hooks_.build()");
    TEST_ASSERT_TRUE_MESSAGE(ident != std::string::npos && ident < build, "set before build: the product's setHooks() must not be able to drop it");
    TEST_ASSERT_TRUE(r.find("statusIdentity(p, deviceRegistry().profile())", ident) != std::string::npos);
    TEST_ASSERT_TRUE_MESSAGE(has(r, "p.config_hash = configHash(boot_)"), "the hash of the configuration the device runs with");
    TEST_ASSERT_TRUE_MESSAGE(has(r, "id=%s config=%s"), "console status shows the device id and the config hash");
}
void test_the_platform_reads_the_station_mac_and_the_chip() {
    const std::string g = glue("esp_glue.cpp");
    TEST_ASSERT_TRUE(has(g, "esp_read_mac(p.wifi_mac, ESP_MAC_WIFI_STA)"));
    TEST_ASSERT_TRUE(has(g, "p.wifi_mac_valid ="));
    TEST_ASSERT_TRUE(has(g, "p.chip = CONFIG_IDF_TARGET"));
}
void test_the_example_names_its_product_and_board_and_publishes_the_contract_keys() {
    const std::string e = readFile("examples/minimal/src/main.cpp");
    TEST_ASSERT_TRUE(has(e, "p.product = "));
    TEST_ASSERT_TRUE(has(e, "p.board = FOTA_BOARD"));
    for (const char* k : {"\\\"fw\\\"", "\\\"level\\\"", "\\\"fw_version\\\"", "\\\"uptime_s\\\"", "\\\"wifi_rssi\\\"", "\\\"ota\\\""})
        TEST_ASSERT_TRUE_MESSAGE(has(e, k), k);
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_the_glue_sources_are_found);
    RUN_TEST(test_tls_is_verified_against_the_ca_bundle_and_only_the_tunnel_has_a_debug_switch);
    RUN_TEST(test_mqtt_never_disables_certificate_checks_connects_by_host_name_and_has_no_command_path);
    RUN_TEST(test_the_firmware_download_uses_the_ca_bundle);
    RUN_TEST(test_the_librarys_installing_auto_check_is_never_enabled);
    RUN_TEST(test_ota_checks_and_updates_go_only_through_the_service);
    RUN_TEST(test_the_rollback_override_of_the_ota_library_is_not_redefined_here);
    RUN_TEST(test_console_output_uses_the_chunked_writer_and_the_tx_timeout_is_never_zero);
    RUN_TEST(test_the_status_lines_show_min_block_and_sheds);
    RUN_TEST(test_the_heap_watermark_is_sampled_every_loop_before_the_product_and_right_after_the_mqtt_handshake);
    RUN_TEST(test_the_watchdog_is_fed_around_blocking_handshakes);
    RUN_TEST(test_no_glue_file_prints_or_logs_a_secret);
    RUN_TEST(test_no_private_or_product_specific_names_in_the_library);
    RUN_TEST(test_the_status_publish_adds_the_identity_inside_one_packet);
    RUN_TEST(test_the_runtime_gives_mqtt_the_identity_before_the_product_builds);
    RUN_TEST(test_the_platform_reads_the_station_mac_and_the_chip);
    RUN_TEST(test_the_example_names_its_product_and_board_and_publishes_the_contract_keys);
    return UNITY_END();
}
