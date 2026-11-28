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
    for (const char* f : {"esp_glue.cpp", "esp_glue.h", "tunnel_client.h", "mqtt_runtime.cpp", "setup_portal.cpp", "ota_runtime.cpp", "device_runtime.cpp",
                          "crash_glue.cpp"})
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
// A production build never fetches the dev channel, whatever is stored: the boot falls back (with a warning) and the runtime builds
// the manifest URL from the channel the build allows.
void test_the_boot_and_the_ota_runtime_apply_the_dev_channel_opt_in() {
    const std::string g = glue("esp_glue.cpp");
    const size_t load = g.find("store.load(c)");
    const size_t fb = g.find("otaChannelBootFallback(c)", load);
    TEST_ASSERT_TRUE_MESSAGE(load != std::string::npos && fb != std::string::npos, "the loaded config goes through the fallback");
    TEST_ASSERT_TRUE_MESSAGE(g.find("edcLog()", fb) != std::string::npos, "the fallback is reported on the console");
    const std::string o = glue("ota_runtime.cpp");
    TEST_ASSERT_TRUE(has(o, "otaEffectiveChannel(in.cfg->ota_channel.c_str(), deviceRegistry().profile().allow_dev_channel)"));
    TEST_ASSERT_FALSE_MESSAGE(has(o, "in.cfg->ota_channel.c_str(), manifestUrl_"), "never the raw stored channel");
}
void test_the_console_rx_buffer_holds_a_whole_provision_line() {
    // The USB Serial/JTAG driver (HWCDC) keeps 256 RX bytes by default: a 900-character `provision` line sent in one write lost bytes,
    // incl. its newline, while the loop was busy (found on hardware 2026-11-28). The runtime enlarges the RX buffer BEFORE Serial.begin.
    const std::string m = glue("device_runtime.cpp");
    const size_t rx = m.find("Serial.setRxBufferSize(CONSOLE_MAX_PROVISION_LINE + 256)");
    const size_t begin = m.find("Serial.begin(");
    TEST_ASSERT_TRUE_MESSAGE(rx != std::string::npos, "the RX buffer is sized from CONSOLE_MAX_PROVISION_LINE");
    TEST_ASSERT_TRUE_MESSAGE(begin != std::string::npos && rx < begin, "and set before Serial.begin");
}

void test_mqtt_hold_never_touches_a_client_that_was_never_set() {
    // PubSubClient::disconnect() dereferences its network client, which is attached only in connect(). With MQTT disabled
    // (or before the first connect) an OTA check called hold(true) -> stopClients() -> disconnect() on a NULL client and
    // the device crashed (load access fault, found on hardware 2026-11-28). stopClients must guard the disconnect.
    const std::string m = glue("mqtt_runtime.cpp");
    const size_t at = m.find("void MqttRuntime::stopClients()");
    TEST_ASSERT_TRUE(at != std::string::npos);
    const std::string body = m.substr(at, m.find("\n}", at) == std::string::npos ? 200 : m.find("}", at) - at + 1);
    TEST_ASSERT_TRUE_MESSAGE(has(body, "if (clientSet_) client_.disconnect()"), "disconnect only a client that was set");
    TEST_ASSERT_TRUE_MESSAGE(has(m, "clientSet_ = true"), "connect() records that the client was set");
}
void test_the_ota_runtime_lowers_the_tx_power_for_the_download() {
    const std::string o = glue("ota_runtime.cpp");
    const size_t svc = o.find("service_ = new (serviceMem_) OtaService(");
    const size_t guard = o.find("OtaTxPowerGuard(radio_, deviceRegistry().profile().ota_tx_power_dbm", svc);
    TEST_ASSERT_TRUE_MESSAGE(svc != std::string::npos && guard != std::string::npos, "the guard takes the product's ota_tx_power_dbm");
    const size_t watch = o.find("service_->setDownloadWatcher(guard)", guard);
    TEST_ASSERT_TRUE_MESSAGE(watch != std::string::npos && watch < o.find("service_->begin(nowMs)"), "wired before the service can start a download");
    TEST_ASSERT_TRUE_MESSAGE(has(o, "esp_wifi_get_max_tx_power(&q) == ESP_OK"), "a failed read must be visible (WiFi.getTxPower() hides it)");
    TEST_ASSERT_TRUE(has(o, "esp_wifi_set_max_tx_power(q) == ESP_OK"));
    TEST_ASSERT_TRUE_MESSAGE(has(o, "edcLog().println(line)"), "the change and the restore are console lines (device_logs)");
    TEST_ASSERT_TRUE(has(glue("ota_runtime.h"), "uint8_t guardMem_[sizeof(OtaTxPowerGuard)]"));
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
    TEST_ASSERT_TRUE_MESSAGE(has(r, "edcConsoleWrite(sink_, line, strlen(line))"), "the 5 s line: chunked, and kept in the log ring");
    TEST_ASSERT_TRUE(has(r, "consolePrintln(sink_, out)"));
    const std::string g = glue("esp_glue.cpp");
    const size_t w = g.find("void edcConsoleWrite(");
    TEST_ASSERT_TRUE(w != std::string::npos && g.find("consoleWriteAll(sink, p, n)", w) != std::string::npos);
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
// Every call that prints or formats text, in the glue and in the pure code: a secret field may be handed to the network code, never to one of these.
void test_no_source_file_prints_logs_or_formats_a_secret() {
    std::vector<std::string> files = filesIn("src/edc/esp");
    TEST_ASSERT_TRUE(files.size() >= 9);
    for (const auto& f : filesIn("src/edc")) if (f.size() > 4 && f.compare(f.size() - 4, 4, ".cpp") == 0) files.push_back(f);
    TEST_ASSERT_TRUE(files.size() >= 30);
    size_t calls = 0;
    for (const auto& f : files) {
        const std::string s = readFile(f);
        for (const char* call : {"Serial.print", "edcLog()", "printf(", "consolePrintln(", "edcConsoleWrite(", "consoleWriteAll(", "say("}) {
            size_t at = 0;
            while ((at = s.find(call, at)) != std::string::npos) {
                const size_t end = s.find(';', at);
                const std::string stmt = s.substr(at, end - at);
                for (const char* secret : {"tunnel_token", "wifi_pass", "mqtt_pass", "ota_password", "setup_pin", "SECRET"})
                    TEST_ASSERT_FALSE_MESSAGE(has(stmt, secret), (f + ": " + stmt).c_str());
                calls++;
                at = end;
            }
        }
    }
    TEST_ASSERT_TRUE_MESSAGE(calls > 60, "the lint really sees the print calls");
    const std::string t = glue("tunnel_client.h");
    TEST_ASSERT_TRUE_MESSAGE(has(t, "req.assign(req.size(), '\\0')"), "the handshake request (it carries the token) is wiped after sending");
}

// ---------------------------------------------------------------- the console log ring and device_logs
void test_every_glue_line_goes_through_the_log_ring() {
    for (const auto& f : filesIn("src/edc/esp")) {
        const std::string s = readFile(f);
        TEST_ASSERT_FALSE_MESSAGE(has(s, "Serial.print"), (f + ": print with edcLog(), so the line reaches the ring (device_logs)").c_str());
        TEST_ASSERT_FALSE_MESSAGE(has(s, "log_e(") || has(s, "log_i(") || has(s, "ESP_LOG"), (f + ": the core log bypasses the ring").c_str());
    }
    const std::string r = glue("device_runtime.cpp");
    TEST_ASSERT_EQUAL_MESSAGE(2, countOf(r, "edcConsoleWriteUnlogged("), "only the \"> \" prompt bypasses the ring");
    TEST_ASSERT_EQUAL(2, countOf(r, "edcConsoleWriteUnlogged(sink_, \"> \", 2)"));
    const std::string g = glue("esp_glue.cpp");
    TEST_ASSERT_TRUE_MESSAGE(has(g, "uint8_t gRingMem[LOG_RING_BYTES]"), "the ring is a static array, never the heap");
    TEST_ASSERT_FALSE(has(g, "new LogRing"));
    TEST_ASSERT_TRUE_MESSAGE(has(g, "log.setLock(logLock, logUnlock"), "a mutex around the ring: the loop and other tasks may print");
    TEST_ASSERT_TRUE_MESSAGE(has(g, "xSemaphoreCreateRecursiveMutexStatic"), "a static mutex (no heap)");
    TEST_ASSERT_TRUE_MESSAGE(has(g, "static ConsoleLog log(ring, &edcSecretScrubber())"), "the ring is always behind the secret scrubber");
    TEST_ASSERT_TRUE_MESSAGE(has(g, "edcConsoleWrite(sink, s.data(), s.size())"), "console replies are logged (masked)");
}
void test_the_runtime_masks_all_three_configs_and_registers_device_logs_for_every_product() {
    const std::string r = glue("device_runtime.cpp");
    const size_t setup = r.find("void DeviceRuntime::setup(const std::function");
    const size_t build = r.find("hooks_.build()", setup);
    for (const char* w : {"edcSecretScrubber().watch(&boot_)", "edcSecretScrubber().watch(&work_)", "edcSecretScrubber().watch(&portalCfg_)"}) {
        const size_t at = r.find(w, setup);
        TEST_ASSERT_TRUE_MESSAGE(at != std::string::npos && at < build, w);
    }
    const size_t attach = r.find("void DeviceRuntime::attachMcp(");
    const size_t logs = r.find("addDeviceLogsTool(mcp, edcConsoleLog())", attach);
    TEST_ASSERT_TRUE_MESSAGE(logs != std::string::npos && logs < r.find("tunnel_.setSession(", attach), "device_logs is the runtime's, for every product");
}

void test_the_runtime_registers_identify_for_every_product_and_drives_the_led_through_it() {
    const std::string r = glue("device_runtime.cpp");
    const size_t attach = r.find("void DeviceRuntime::attachMcp(");
    const size_t id = r.find("addIdentifyTool(mcp, identify_)", attach);
    TEST_ASSERT_TRUE_MESSAGE(id != std::string::npos && id < r.find("tunnel_.setSession(", attach), "identify is the runtime's, for every product");
    const size_t setup = r.find("void DeviceRuntime::setup(const std::function");
    const size_t conf = r.find("identify_.configure(board_.ledPin >= 0, board_.ledKind,", setup);
    TEST_ASSERT_TRUE_MESSAGE(conf != std::string::npos && conf < r.find("hooks_.build()", setup), "configured (id, name, LED) before the product builds");
    TEST_ASSERT_TRUE_MESSAGE(has(r, "ledWriter_.show(identify_.frame(ledLevel(ls, now)))"), "the loop's LED goes through identify (non-blocking, then back)");
    TEST_ASSERT_FALSE_MESSAGE(has(r, "digitalWrite(board_.ledPin"), "no LED write around the writer");
    TEST_ASSERT_TRUE_MESSAGE(has(r, "rgbLedWrite(pin_, c.r, c.g, c.b)"), "a WS2812 is written with the core's RGB LED driver");
    TEST_ASSERT_TRUE_MESSAGE(has(r, "board_.ledKind != LedKind::Ws2812) pinMode("), "never pinMode a WS2812 pin (the RMT owns it)");
    TEST_ASSERT_TRUE(has(glue("device_runtime.h"), "return identifyConsoleCommand(identify_, hasSeconds, seconds)"));
    TEST_ASSERT_TRUE_MESSAGE(has(glue("device_runtime.h"), "LedKind ledKind = LedKind::ActiveHigh;"), "appended with a default: DeviceBoard{button, led, wdt} still compiles");
}

// ---------------------------------------------------------------- the crash record
void test_the_crash_record_lives_in_rtc_noinit_and_the_hook_is_armed_first_in_setup() {
    const std::string c = glue("crash_glue.cpp");
    TEST_ASSERT_TRUE(has(c, "RTC_NOINIT_ATTR CrashRecord gRtcCrash"));
    TEST_ASSERT_TRUE(has(c, "set_arduino_panic_handler(panicHook, nullptr)"));
    TEST_ASSERT_TRUE_MESSAGE(has(c, "crashReportFromBoot(gRtcCrash, edcResetReasonName())"), "read once at boot, then cleared (pure, tested)");
    const size_t hook = c.find("void panicHook(");
    const size_t end = c.find("\n}\n", hook);
    TEST_ASSERT_TRUE(hook != std::string::npos && end != std::string::npos);
    const std::string body = c.substr(hook, end - hook);
    for (const char* banned : {"new ", "malloc", "std::string", "edcLog", "Serial", "printf", "Semaphore"})
        TEST_ASSERT_FALSE_MESSAGE(has(body, banned), (std::string("the panic hook must not use ") + banned).c_str());
    TEST_ASSERT_TRUE(has(body, "crashRecordWrite(gRtcCrash, c)"));
    const std::string r = glue("device_runtime.cpp");
    const size_t setup = r.find("void DeviceRuntime::setup(const std::function");
    const size_t begin = r.find("edcCrashBegin(fwVersion_)", setup);
    TEST_ASSERT_TRUE_MESSAGE(begin != std::string::npos && begin < r.find("Serial.begin(", setup) && begin < r.find("hooks_.boardInit()", setup),
                             "armed before anything the product does");
    TEST_ASSERT_TRUE(has(r, "p.last_crash = crashReportJson(edcLastCrash()"));
    TEST_ASSERT_TRUE(has(r, "p.last_crash_summary = crashReportSummaryJson(edcLastCrash()"));
    TEST_ASSERT_TRUE_MESSAGE(has(r, "\"\\nlast_crash=\" + crashReportLine(edcLastCrash())"), "console status");
    TEST_ASSERT_TRUE_MESSAGE(has(r, "[crash] the previous boot ended in a crash: %s"), "a boot line, so device_logs has it too");
}
void test_the_example_links_the_panic_hook() {
    TEST_ASSERT_TRUE_MESSAGE(has(readFile("examples/minimal/platformio.ini"), "-Wl,--wrap=esp_panic_handler"),
                             "without it the Arduino core never calls the hook (crashes are then reported from the reset reason only)");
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
void test_mqtt_probes_room_for_both_tls_record_buffers_before_it_connects() {
    // D24: the largest block says nothing about the SECOND 16.7 KB buffer; a malloc/free probe does, before DNS, TCP and the handshake
    const std::string m = glue("mqtt_runtime.cpp");
    const size_t connect = m.find("void MqttRuntime::connect(");
    const size_t probe = m.find("tlsRecordBuffersFit()", connect);
    const size_t dns = m.find("WiFi.hostByName(", connect);
    TEST_ASSERT_TRUE_MESSAGE(connect != std::string::npos && probe != std::string::npos && probe < dns, "probe first, then DNS/TCP/TLS");
    TEST_ASSERT_TRUE_MESSAGE(has(m.substr(probe, dns - probe), "session_.memoryShort("), "no room: wait and recheck, not a failure");
    TEST_ASSERT_TRUE(has(m, "MQTT_TLS_RECORD_BUFFER_BYTES"));
    TEST_ASSERT_TRUE_MESSAGE(has(m, "static_assert(MQTT_TLS_RECORD_BUFFER_BYTES >= MBEDTLS_SSL_IN_CONTENT_LEN + MQTT_TLS_RECORD_OVERHEAD"),
                             "the size is checked against the framework's mbedTLS at compile time");
    TEST_ASSERT_TRUE(has(m, "MBEDTLS_SSL_OUT_CONTENT_LEN + MQTT_TLS_RECORD_OVERHEAD"));
}

// D25: config_get / config_set are the runtime's, for every product, on the store and the BOOT config (whose hash the status publishes),
// refused while an OTA update runs, the OTA schedule applied live, and the console's and portal's copies told about the saved change.
void test_the_runtime_registers_the_config_tools_on_the_boot_config_and_refuses_them_during_an_ota() {
    const std::string r = glue("device_runtime.cpp");
    TEST_ASSERT_TRUE(has(r, "configTools_(store, boot)"));
    const size_t attach = r.find("void DeviceRuntime::attachMcp(");
    const size_t reg = r.find("attachConfigTools(mcp);", attach);
    TEST_ASSERT_TRUE_MESSAGE(reg != std::string::npos && reg < r.find("tunnel_.setSession(", attach), "registered before the tunnel serves the server");
    TEST_ASSERT_TRUE(has(r, "return s && s->busy() ? \"ota_in_progress\" : \"\";"));
    TEST_ASSERT_TRUE(has(r, "s->setAuto(m, boot_.ota_interval_h);"));
    TEST_ASSERT_TRUE(has(r, "console_->adoptSaved(saved, changed);"));
    TEST_ASSERT_TRUE(has(r, "d->set(portalCfg_, d->get(saved));"));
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
    RUN_TEST(test_the_ota_runtime_lowers_the_tx_power_for_the_download);
    RUN_TEST(test_mqtt_hold_never_touches_a_client_that_was_never_set);
    RUN_TEST(test_the_console_rx_buffer_holds_a_whole_provision_line);
    RUN_TEST(test_console_output_uses_the_chunked_writer_and_the_tx_timeout_is_never_zero);
    RUN_TEST(test_the_status_lines_show_min_block_and_sheds);
    RUN_TEST(test_the_heap_watermark_is_sampled_every_loop_before_the_product_and_right_after_the_mqtt_handshake);
    RUN_TEST(test_the_watchdog_is_fed_around_blocking_handshakes);
    RUN_TEST(test_mqtt_probes_room_for_both_tls_record_buffers_before_it_connects);
    RUN_TEST(test_no_source_file_prints_logs_or_formats_a_secret);
    RUN_TEST(test_every_glue_line_goes_through_the_log_ring);
    RUN_TEST(test_the_runtime_masks_all_three_configs_and_registers_device_logs_for_every_product);
    RUN_TEST(test_the_runtime_registers_identify_for_every_product_and_drives_the_led_through_it);
    RUN_TEST(test_the_runtime_registers_the_config_tools_on_the_boot_config_and_refuses_them_during_an_ota);
    RUN_TEST(test_the_crash_record_lives_in_rtc_noinit_and_the_hook_is_armed_first_in_setup);
    RUN_TEST(test_the_example_links_the_panic_hook);
    RUN_TEST(test_no_private_or_product_specific_names_in_the_library);
    RUN_TEST(test_the_boot_and_the_ota_runtime_apply_the_dev_channel_opt_in);
    RUN_TEST(test_the_status_publish_adds_the_identity_inside_one_packet);
    RUN_TEST(test_the_runtime_gives_mqtt_the_identity_before_the_product_builds);
    RUN_TEST(test_the_platform_reads_the_station_mac_and_the_chip);
    RUN_TEST(test_the_example_names_its_product_and_board_and_publishes_the_contract_keys);
    return UNITY_END();
}
