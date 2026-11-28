#include "edc/esp/device_runtime.h"
#if defined(ARDUINO)
#include <ESPmDNS.h>
#include "edc/log_tools.h"

DeviceRuntime::DeviceRuntime(const char* fwVersion, const DeviceBoard& board, IConfigStore& store, CoreConfig& boot, CoreConfig& work,
                             CoreConfig& portal, const DeviceHooks& hooks)
    : fwVersion_(fwVersion), board_(board), store_(store), boot_(boot), work_(work), portalCfg_(portal), hooks_(hooks),
      identify_([this]() { return nowMs(); }, [](const char* line) { edcLog().println(line); }), led_(board.ledPin, board.ledKind), ledWriter_(led_),
      tunnel_(boot), mqtt_(boot, heap_), configTools_(store, boot) {}

void DeviceRuntime::BoardLed::write(LedColor c) {
    if (pin_ < 0) return;
    if (kind_ == LedKind::Ws2812) rgbLedWrite(pin_, c.r, c.g, c.b);
    else digitalWrite(pin_, ledPinHigh(kind_, c) ? HIGH : LOW);
}

void DeviceRuntime::attachMcp(McpServer& mcp, IPlatformInfo* platform, size_t minFreeBlock) {
    mcp.setInstanceName(boot_.device_name);
    if (platform) mcp.setPlatform(platform);
    mcp.setHeapGuard([]() { return (size_t)ESP.getMaxAllocHeap(); }, minFreeBlock);       // 503 instead of an out-of-memory abort
    addDeviceLogsTool(mcp, edcConsoleLog());                                              // every product gets device_logs
    if (!addIdentifyTool(mcp, identify_))                                                 // and identify (read-only: the LED only)
        edcLog().println("[identify] warning: the product already has a tool named identify; the runtime's is not registered");
    attachConfigTools(mcp);                                                               // and config_get / config_set (D25)
    session_.reset(new TunnelSession(mcp, [this](const std::string& f) { tunnel_.sendText(f); }));
    tunnel_.setSession(session_.get());
}

void DeviceRuntime::attachConfigTools(McpServer& mcp) {
    configTools_.setDeviceId(deviceId());
    ConfigToolsHooks h;
    h.busy = [this]() -> const char* {                         // never change settings under a running firmware update
        OtaService* s = ota_.service();
        return s && s->busy() ? "ota_in_progress" : "";
    };
    h.appliedLive = [this](const std::vector<const SettingDef*>&) {
        OtaService* s = ota_.service();                        // the only core settings applied live are the OTA schedule
        if (!s) return;
        OtaAutoMode m = OtaAutoMode::Off;
        if (!parseOtaAuto(boot_.ota_auto.c_str(), m)) m = OtaAutoMode::Off;
        s->setAuto(m, boot_.ota_interval_h);
    };
    h.saved = [this](const CoreConfig& saved, const std::vector<const SettingDef*>& changed) {
        if (console_) console_->adoptSaved(saved, changed);    // a later console `save` keeps the remote change
        std::string keys, restart;
        for (const SettingDef* d : changed) {
            d->set(portalCfg_, d->get(saved));                 // and so does a later portal save
            keys += keys.empty() ? d->key : std::string(",") + d->key;
            if (d->requires_reboot) restart += restart.empty() ? d->key : std::string(",") + d->key;
        }
        edcLog().printf("[config] config_set saved: %s; restart needed for: %s\n", keys.c_str(), restart.empty() ? "none" : restart.c_str());  // names only
    };
    configTools_.setHooks(h);
    if (!configTools_.registerWith(mcp))
        edcLog().println("[config] warning: the product already has a tool named config_get or config_set; the runtime's are not (all) registered");
}

void DeviceRuntime::beginOta(const OtaRuntimeInit& init) {
    OtaRuntimeInit i = init;
    if (!i.cfg) i.cfg = &boot_;
    ota_.begin(i, nowMs());
    if (OtaService* s = ota_.service()) {                      // ota_status names the device it runs on (the fleet's identity check)
        PlatformInfo p;
        edcFillPlatform(p);
        s->setIdentity(p.wifi_mac_valid ? formatMac(p.wifi_mac).c_str() : "", boot_.device_name.c_str());
    }
}

void DeviceRuntime::fillPlatform(PlatformInfo& p) {
    edcFillPlatform(p);
    p.device_name = boot_.device_name;
    p.config_hash = configHash(boot_);                          // the configuration this boot runs with; secrets are not part of it
    p.heap_min_largest_block = heap_.minLargestBlock();
    p.tunnel_up = tunnel_.isOpen();
    p.tunnel_reconnects = tunnel_.reconnects();
    p.tunnel_last_close_code = tunnel_.lastCloseCode();
    p.gateway_host = boot_.gateway_host;
    p.mqtt_enabled = boot_.mqtt_enabled;
    p.mqtt = mqtt_.session().stats();
    char crash[CRASH_JSON_MAX_BYTES];
    p.last_crash = crashReportJson(edcLastCrash(), crash, sizeof crash) ? crash : "null";
    p.last_crash_summary = crashReportSummaryJson(edcLastCrash(), crash, sizeof crash) ? crash : "null";
}

void DeviceRuntime::setup() { setup(nullptr); }

void DeviceRuntime::setup(const std::function<void(CoreConfig&)>& seedFirstBoot) {
    slug_ = deviceRegistry().profile().slug;
    edcCrashBegin(fwVersion_);                                 // first: read (and clear) what the previous boot died of, arm the panic hook
    // A whole `provision` line must fit: the USB Serial/JTAG driver keeps only 256 RX bytes by default and dropped the rest of a long line
    // (newline included) while the loop was busy. ~1.3 KB of heap; must be set before begin().
    Serial.setRxBufferSize(CONSOLE_MAX_PROVISION_LINE + 256);
    Serial.begin(115200);
    Serial.setTxTimeoutMs(10);                                 // short, bounded waits per chunk; consoleWriteAll() handles long output
    edcSecretScrubber().watch(&boot_);                         // no value of a secret setting in any of the three copies reaches the log ring
    edcSecretScrubber().watch(&work_);
    edcSecretScrubber().watch(&portalCfg_);
    esp_task_wdt_config_t twdt = {.timeout_ms = board_.watchdogMs, .idle_core_mask = 0, .trigger_panic = true};
    if (esp_task_wdt_reconfigure(&twdt) != ESP_OK) esp_task_wdt_init(&twdt);
    esp_task_wdt_add(nullptr);
    if (hooks_.boardInit) hooks_.boardInit();
    if (board_.buttonPin >= 0) pinMode(board_.buttonPin, INPUT_PULLUP);
    if (board_.ledPin >= 0 && board_.ledKind != LedKind::Ws2812) pinMode(board_.ledPin, OUTPUT);   // a WS2812 is driven by the RMT
    if (board_.ledPin >= 0) ledWriter_.show(LED_OFF);

    edcLoadOrCreateConfig(boot_, store_, seedFirstBoot);
    work_.assignFrom(boot_);
    portalCfg_.assignFrom(boot_);
    portal_.reset(new SetupPortal(boot_, slug_, edcMacSuffix()));
    portalLogic_.reset(new PortalLogic(portalCfg_, store_, fwVersion_));
    portal_->attach(portalLogic_.get());
    console_.reset(new Console(work_, store_, *this));
    {
        PlatformInfo p;
        edcFillPlatform(p);
        identify_.configure(board_.ledPin >= 0, board_.ledKind, p.wifi_mac_valid ? formatMac(p.wifi_mac) : std::string(), boot_.device_name);
    }
    mqtt_.setIdentity([this]() {                              // device_id, device_name, product, chip, board, rssi, config_hash
        PlatformInfo p;
        fillPlatform(p);
        return statusIdentity(p, deviceRegistry().profile());
    });

    if (hooks_.build) hooks_.build();                          // the product: controller, MCP server, telemetry, OTA identity

    const CrashReport& crash = edcLastCrash();
    if (crash.present) edcLog().printf("[crash] the previous boot ended in a crash: %s\n", crashReportLine(crash).c_str());
    edcLog().printf("\n[boot] %s fw %s - type 'help' on this console\n", boot_.device_name.c_str(), fwVersion_);
    edcConsoleWriteUnlogged(sink_, "> ", 2);
}

std::string DeviceRuntime::deviceId() {
    PlatformInfo p;
    edcFillPlatform(p);
    return p.wifi_mac_valid ? formatMac(p.wifi_mac) : std::string();
}

std::string DeviceRuntime::otaCommand(const std::string& sub, const std::string& arg, bool force) {
    char b[OTA_STATUS_JSON_MAX];
    otaConsoleCommand(ota_.service(), sub.c_str(), arg.c_str(), b, sizeof b, force);
    return b;
}

std::string DeviceRuntime::statusText() {
    char b[400];
    const unsigned up = (unsigned)(nowMs() / 1000);
    snprintf(b, sizeof b, "device=%s fw=%s mode=%s uptime=%us\nwifi=%s ip=%s rssi=%d ap=%s time=%s tunnel=%s\n", boot_.device_name.c_str(), fwVersion_,
             modeName_, up, WiFi.status() == WL_CONNECTED ? "connected" : "down", WiFi.status() == WL_CONNECTED ? WiFi.localIP().toString().c_str() : "-",
             WiFi.status() == WL_CONNECTED ? (int)WiFi.RSSI() : 0, apRunning() ? "open" : "closed", edcTimeValid() ? "ok" : "unset",
             tunnel_.isOpen() ? "up" : "down");
    std::string out = b;
    if (hooks_.consoleStatusLine) out += hooks_.consoleStatusLine();
    snprintf(b, sizeof b, " heap=%u maxblk=%u minblk=%u sheds=%u", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(), (unsigned)heap_.minLargestBlock(),
             (unsigned)mqtt_.session().stats().sheds);
    out += b;
    out += "\nmqtt=" + mqtt_.session().statusText(nowMs()) + " [" + mqttTransportLabel(mqttTransportPlan(boot_)) + "]";
    PlatformInfo p;
    fillPlatform(p);
    const std::string id = p.wifi_mac_valid ? formatMac(p.wifi_mac) : std::string("unknown");
    snprintf(b, sizeof b, "\nid=%s config=%s chip=%s", id.c_str(), p.config_hash.c_str(), p.chip.c_str());
    out += b;
    out += "\nlast_crash=" + crashReportLine(edcLastCrash());
    return out;
}

void DeviceRuntime::doFactoryReset() {
    edcLog().println("[factory-reset] output OFF, erasing configuration");
    if (hooks_.beforeFactoryReset) hooks_.beforeFactoryReset();     // verified OFF sequence, best effort
    store_.erase();
    delay(200);
    ESP.restart();
}

void DeviceRuntime::serviceConsole() {
    while (Serial.available()) {
        LineBuffer::Result r = line_.feed((char)Serial.read());
        if (r == LineBuffer::Result::None) continue;
        std::string out = r == LineBuffer::Result::Overflow ? "error: line too long (max 256 characters; 1024 for provision); ignored" : console_->handle(line_.line());
        if (!out.empty()) consolePrintln(sink_, out);
        edcConsoleWriteUnlogged(sink_, "> ", 2);
    }
}

void DeviceRuntime::loop() {
    esp_task_wdt_reset();
    const uint64_t now = nowMs();
    heap_.sample(ESP.getFreeHeap(), ESP.getMaxAllocHeap());   // watermark of the largest block (the platform only keeps min total free)
    if (hooks_.tick) hooks_.tick(now);

    serviceConsole();

    // ---- button ----
    if (board_.buttonPin >= 0) {
        ButtonEvent be = button_.update(digitalRead(board_.buttonPin) == LOW, now);
        if (be == ButtonEvent::PortalRequest) { portalRequest_ = true; edcLog().println("[button] setup AP requested"); }
        if (be == ButtonEvent::FactoryReset) factoryReset_ = true;
    }

    if (factoryReset_) doFactoryReset();
    if (rebootAtMs_ && now >= rebootAtMs_) { edcLog().println("[boot] rebooting"); delay(100); ESP.restart(); }

    // ---- mode ----
    WifiState ws = WiFi.status() == WL_CONNECTED ? WifiState::Connected : (staStarted_ ? WifiState::Connecting : WifiState::Disconnected);
    ModeFlags flags;
    flags.portalRequest = portalRequest_;
    flags.portalClose = portalLogic_->saved();
    portalRequest_ = false;
    ModeDecision d = decideMode(boot_, now, ws, modeState_, flags);
    modeName_ = d.mode == Mode::Provisioning ? "provisioning" : "normal";

    if (d.apOpen && !portal_->running()) portal_->start();
    if (!d.apOpen && portal_->running()) portal_->stop();
    if (d.connectSta && !staStarted_) {
        WiFi.setHostname(boot_.device_name.c_str());
        WiFi.setAutoReconnect(true);
        WiFi.begin(boot_.wifi_ssid.c_str(), boot_.wifi_pass.empty() ? nullptr : boot_.wifi_pass.c_str());
        staStarted_ = true;
    }
    if (portal_->running()) {
        const uint32_t rebootAfter = portal_->service(now);
        if (rebootAfter) rebootAtMs_ = now + rebootAfter;
        if (portalLogic_->saved()) work_.assignFrom(portalCfg_);
    }

    // ---- network services (never in provisioning mode) ----
    const bool online = d.services && WiFi.status() == WL_CONNECTED;
    if (online && !timeStarted_) { configTime(0, 0, "pool.ntp.org", "time.cloudflare.com"); timeStarted_ = true; }
    if (online && !mdnsStarted_) { mdnsStarted_ = MDNS.begin(boot_.device_name.c_str()); }
    lanOta_.service(boot_, online, [this]() { if (hooks_.beforeLanOta) hooks_.beforeLanOta(); });
    tunnel_.loop(now, online && edcTimeValid());               // TLS needs valid time
#if EDC_MQTT
    mqtt_.loop(now, online, tunnel_.isOpen());
#endif
    ota_.tick(now);                                            // queued update, download steps, self-test after an update, auto-check

    // ---- LED + status line ----
    if (board_.ledPin >= 0) {
        const bool fault = hooks_.faulted ? hooks_.faulted() : false;
        LedState ls = chooseLedState(fault, portal_->running(), d.mode == Mode::Normal, tunnel_.isOpen());
        ledWriter_.show(identify_.frame(ledLevel(ls, now)));   // identify blinks over the normal LED for its time, then hands it back
    }
    if (now - lastStatusMs_ >= 5000) {
        lastStatusMs_ = now;
        char otaSuffix[64] = {0};
        if (ota_.service()) otaStatusSuffix(ota_.status(), otaSuffix, sizeof otaSuffix);   // "" while idle; " ota=downloading 45%" etc.
        const std::string middle = hooks_.statusLineMiddle ? hooks_.statusLineMiddle() : std::string();
        char line[520];
        snprintf(line, sizeof line, "\n[%s] mode=%s wifi=%d ap=%d tunnel=%d%s heap=%u maxblk=%u minblk=%u minfree=%u sheds=%u mqtt=%s%s\n", slug_.c_str(), modeName_,
                 WiFi.status() == WL_CONNECTED, portal_->running(), tunnel_.isOpen(), middle.c_str(), (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap(),
                 (unsigned)heap_.minLargestBlock(), (unsigned)ESP.getMinFreeHeap(), (unsigned)mqtt_.session().stats().sheds,
                 mqtt_.session().statusText(now).c_str(), otaSuffix);
        edcConsoleWrite(sink_, line, strlen(line));            // may exceed the 256 B CDC ring (long MQTT reason); kept in the log ring
    }
    delay(2);
}
#endif
