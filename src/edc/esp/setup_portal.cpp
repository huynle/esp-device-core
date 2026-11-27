#include "edc/esp/setup_portal.h"
#if defined(ARDUINO)

bool SetupPortal::pinValid(const std::string& p) {
    if (p.size() != 8) return false;
    for (char c : p) if (c < '0' || c > '9') return false;
    return true;
}

void SetupPortal::start() {
    if (running_) return;
    WiFi.mode(WIFI_AP_STA);
    if (!pinValid(cfg_.setup_pin)) { edcLog().println("[portal] invalid setup pin; AP not started"); return; }
    WiFi.softAP(ssid_.c_str(), cfg_.setup_pin.c_str(), 1, 0, 2);          // WPA2, password = setup pin, max 2 stations
    dns_.start(53, "*", WiFi.softAPIP());                                  // captive DNS
    server_.begin();
    running_ = true;
    nextScanMs_ = 0;
    edcLog().printf("[portal] setup AP '%s' open on %s\n", ssid_.c_str(), WiFi.softAPIP().toString().c_str());
}

void SetupPortal::stop() {
    if (!running_) return;
    for (auto& c : conns_) { if (c.active) c.client.stop(); c.active = false; }
    server_.end();
    dns_.stop();
    WiFi.softAPdisconnect(true);
    WiFi.mode(WIFI_STA);
    running_ = false;
    edcLog().println("[portal] setup AP closed");
}

uint32_t SetupPortal::service(uint64_t now) {
    if (!running_ || !logic_) return 0;
    uint32_t rebootAfter = 0;
    dns_.processNextRequest();
    WiFiClient nc = server_.accept();
    if (nc) {
        bool placed = false;
        for (auto& c : conns_) if (!c.active) { c.client = nc; c.parser = HttpRequestParser(); c.startMs = now; c.active = true; placed = true; break; }
        if (!placed) nc.stop();
    }
    for (auto& c : conns_) {
        if (!c.active) continue;
        if (now - c.startMs > 5000 || !c.client.connected()) { c.client.stop(); c.active = false; continue; }
        HttpRequestParser::State st = HttpRequestParser::State::NeedMore;
        uint8_t buf[256];
        int avail;
        while (st == HttpRequestParser::State::NeedMore && (avail = c.client.available()) > 0) {
            int n = c.client.read(buf, avail > (int)sizeof buf ? (int)sizeof buf : avail);
            if (n <= 0) break;
            st = c.parser.feed((const char*)buf, (size_t)n);
        }
        if (st == HttpRequestParser::State::NeedMore) continue;
        HttpResponse r = st == HttpRequestParser::State::Complete ? logic_->handle(c.parser.request(), now) : errorResponse(c.parser.errorStatus());
        std::string out = serializeResponse(r);
        c.client.write((const uint8_t*)out.data(), out.size());
        c.client.stop();
        c.active = false;
        if (r.rebootAfterMs) rebootAfter = r.rebootAfterMs;
    }
    scan(now);
    return rebootAfter;
}

void SetupPortal::scan(uint64_t now) {
    int n = WiFi.scanComplete();
    if (n >= 0) {
        std::vector<std::string> ssids;
        for (int i = 0; i < n && ssids.size() < 20; i++) {
            std::string s = WiFi.SSID(i).c_str();
            if (s.empty() || s.size() > 32) continue;
            bool dup = false;
            for (auto& x : ssids) dup |= x == s;
            if (!dup) ssids.push_back(s);
        }
        if (logic_) logic_->setScanResults(ssids);
        WiFi.scanDelete();
        nextScanMs_ = now + 60000;
    } else if (n == WIFI_SCAN_FAILED && now >= nextScanMs_) {
        WiFi.scanNetworks(true);
        nextScanMs_ = now + 60000;
    }
}
#endif
