#include "edc/portal.h"
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include "edc/config_registry.h"

namespace {

const char* reason(int s) {
    switch (s) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 404: return "Not Found";
        case 411: return "Length Required";
        case 413: return "Payload Too Large";
        case 415: return "Unsupported Media Type";
        case 429: return "Too Many Requests";
        case 431: return "Request Header Fields Too Large";
        case 500: return "Internal Server Error";
        default: return "Error";
    }
}

std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}
int hexv(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

const char* PAGE_HEAD_1 =
    "<!doctype html><html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>";
const char* PAGE_HEAD_2 =
    "</title><style>body{font-family:sans-serif;max-width:34em;margin:1em auto;padding:0 1em}"
    "label{display:block;margin-top:.8em;font-weight:600}input,select{width:100%;padding:.4em;box-sizing:border-box}"
    "input[type=checkbox]{width:auto}small{color:#555;font-weight:400}fieldset{margin-top:1.2em}button{margin-top:1.2em;padding:.6em 1.4em}"
    ".err{color:#a00}</style></head><body>";
const char* PAGE_TAIL = "</body></html>";

std::string secretInput(const char* label, const char* name, const std::string& current) {
    return std::string("<label>") + label + " <small>(" + (current.empty() ? "not set" : "currently set - leave empty to keep") +
           ")</small><input type=\"password\" name=\"" + name + "\" autocomplete=\"off\"></label>";
}

HttpResponse page(int status, const std::string& body) {
    HttpResponse r;
    r.status = status;
    r.body = std::string(PAGE_HEAD_1) + htmlEscape(deviceRegistry().profile().portal_title) + PAGE_HEAD_2 + body + PAGE_TAIL;
    return r;
}

} // namespace

std::string portalTrimmedNumber(double v) {
    char b[32];
    snprintf(b, sizeof b, "%.2f", v);
    std::string s = b;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

std::string portalTextInput(const std::string& label, const char* name, const std::string& value, const char* extra) {
    return std::string("<label>") + label + "<input type=\"text\" name=\"" + name + "\" value=\"" + htmlEscape(value) + "\" " + extra + "></label>";
}

HttpResponse errorResponse(int status) {
    HttpResponse r;
    r.status = status;
    r.contentType = "text/plain; charset=utf-8";
    r.body = std::string(reason(status)) + "\n";
    return r;
}

std::string serializeResponse(const HttpResponse& r) {
    std::string o = "HTTP/1.1 " + std::to_string(r.status) + " " + reason(r.status) + "\r\n";
    o += "Content-Type: " + r.contentType + "\r\n";
    o += "Content-Length: " + std::to_string(r.body.size()) + "\r\n";
    o += "Cache-Control: no-store\r\nPragma: no-cache\r\nX-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n";
    o += "Referrer-Policy: no-referrer\r\n";
    o += "Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; form-action 'self'; base-uri 'none'\r\n";
    o += "Connection: close\r\n";
    for (auto& h : r.extraHeaders) o += h.first + ": " + h.second + "\r\n";
    o += "\r\n";
    return o + r.body;
}

std::string htmlEscape(const std::string& s) {
    std::string o;
    o.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': o += "&amp;"; break;
            case '<': o += "&lt;"; break;
            case '>': o += "&gt;"; break;
            case '"': o += "&quot;"; break;
            case '\'': o += "&#39;"; break;
            default: o.push_back(c);
        }
    }
    return o;
}

bool urlDecode(const std::string& in, std::string& out) {
    out.clear();
    for (size_t i = 0; i < in.size(); i++) {
        char c = in[i];
        if (c == '+') out.push_back(' ');
        else if (c == '%') {
            if (i + 2 >= in.size()) return false;           // need two hex digits after '%'
            int h = hexv(in[i + 1]), l = hexv(in[i + 2]);
            if (h < 0 || l < 0) return false;
            out.push_back((char)(h * 16 + l));
            i += 2;
        } else out.push_back(c);
    }
    return true;
}

bool parseForm(const std::string& body, std::map<std::string, std::string>& out) {
    out.clear();
    size_t i = 0;
    int fields = 0;
    while (i < body.size()) {
        size_t amp = body.find('&', i);
        if (amp == std::string::npos) amp = body.size();
        std::string pair = body.substr(i, amp - i);
        i = amp + 1;
        if (pair.empty()) continue;
        size_t eq = pair.find('=');
        if (eq == std::string::npos) return false;
        if (++fields > 32) return false;
        std::string k, v;
        if (!urlDecode(pair.substr(0, eq), k) || !urlDecode(pair.substr(eq + 1), v)) return false;
        out[k] = v;                                   // last one wins
    }
    return true;
}

// ---------------------------------------------------------------- request parser
HttpRequestParser::State HttpRequestParser::feed(const char* data, size_t len) {
    if (state_ != State::NeedMore) return state_;
    buf_.append(data, len);
    if (!headDone_) {
        size_t end = buf_.find("\r\n\r\n");
        if (end == std::string::npos) {
            if (buf_.size() > PORTAL_MAX_HEAD) return fail(431);
            return State::NeedMore;
        }
        if (end + 4 > PORTAL_MAX_HEAD) return fail(431);
        std::string head = buf_.substr(0, end);
        bodyStart_ = end + 4;

        size_t eol = head.find("\r\n");
        std::string line = head.substr(0, eol);
        std::vector<std::string> parts;
        size_t a = 0;
        while (a <= line.size()) {
            size_t sp = line.find(' ', a);
            if (sp == std::string::npos) sp = line.size();
            parts.push_back(line.substr(a, sp - a));
            a = sp + 1;
        }
        if (parts.size() != 3 || parts[0].empty() || parts[1].empty() || parts[1][0] != '/') return fail(400);
        if (parts[2] != "HTTP/1.1" && parts[2] != "HTTP/1.0") return fail(400);
        for (char c : parts[0]) if (!isupper((unsigned char)c)) return fail(400);
        req_.method = parts[0];
        std::string target = parts[1];
        size_t cut = target.find_first_of("?#");
        req_.path = cut == std::string::npos ? target : target.substr(0, cut);

        bool haveLen = false;
        size_t pos = eol == std::string::npos ? head.size() : eol + 2;
        while (pos < head.size()) {
            size_t e = head.find("\r\n", pos);
            if (e == std::string::npos) e = head.size();
            std::string h = head.substr(pos, e - pos);
            pos = e + 2;
            size_t colon = h.find(':');
            if (colon == std::string::npos) return fail(400);
            std::string name = lower(trim(h.substr(0, colon)));
            std::string val = trim(h.substr(colon + 1));
            if (name == "content-length") {
                if (val.empty() || val.size() > 9) return fail(400);
                size_t n = 0;
                for (char c : val) { if (c < '0' || c > '9') return fail(400); n = n * 10 + (size_t)(c - '0'); }
                contentLength_ = n;
                haveLen = true;
            } else if (name == "content-type") req_.contentType = lower(val);
            else if (name == "transfer-encoding") return fail(400);
        }
        bool hasBody = req_.method == "POST" || req_.method == "PUT" || req_.method == "PATCH";
        if (hasBody && !haveLen) return fail(411);
        if (contentLength_ > PORTAL_MAX_BODY) return fail(413);
        headDone_ = true;
    }
    if (buf_.size() - bodyStart_ >= contentLength_) {
        req_.body = buf_.substr(bodyStart_, contentLength_);
        state_ = State::Complete;
    }
    return state_;
}

// ---------------------------------------------------------------- portal
PortalLogic::PortalLogic(CoreConfig& live, IConfigStore& store, const char* fw) : live_(live), store_(store), fw_(fw) {}

std::string PortalLogic::renderIndex() const {
    const CoreConfig& c = live_;
    std::string b = "<h1>" + htmlEscape(deviceRegistry().profile().portal_title) + "</h1><p>Device <b>" + htmlEscape(c.device_name) + "</b> &middot; firmware " + htmlEscape(fw_) + "</p>";
    b += "<form action=\"/save\" method=\"post\" enctype=\"application/x-www-form-urlencoded\">";
    b += portalTextInput("Device name <small>(a-z 0-9 -)</small>", "device_name", c.device_name, "maxlength=\"32\"");

    b += "<fieldset><legend>WiFi</legend><label>Network <small>(current: " + (c.wifi_ssid.empty() ? std::string("none") : htmlEscape(c.wifi_ssid)) +
         ")</small><select name=\"ssid_choice\"><option value=\"\">(keep current / use the field below)</option>";
    for (auto& s : scan_) b += "<option value=\"" + htmlEscape(s) + "\">" + htmlEscape(s) + "</option>";
    b += "</select></label>";
    b += portalTextInput("...or type the network name", "ssid_manual", "", "maxlength=\"32\" autocomplete=\"off\"");
    b += secretInput("WiFi password", "wifi_pass", c.wifi_pass);
    b += "<label><input type=\"checkbox\" name=\"wifi_open\"> network has no password</label></fieldset>";

    b += "<fieldset><legend>Gateway</legend>";
    b += portalTextInput("Host", "gateway_host", c.gateway_host, "maxlength=\"253\" autocomplete=\"off\"");
    b += portalTextInput("Port", "gateway_port", std::to_string(c.gateway_port), "inputmode=\"numeric\"");
    b += secretInput("Tunnel token (mgt_...)", "tunnel_token", c.tunnel_token);
    b += "</fieldset>";

    b += "<fieldset><legend>MQTT telemetry (optional)</legend>";
    b += std::string("<label><input type=\"checkbox\" name=\"mqtt_enabled\"") + (c.mqtt_enabled ? " checked" : "") + "> publish telemetry</label>";
    b += "<input type=\"hidden\" name=\"mqtt_tls_form\" value=\"1\">";      // marks a real submit: an unchecked box then means off
    b += std::string("<label><input type=\"checkbox\" name=\"mqtt_tls\"") + (c.mqtt_tls ? " checked" : "") +
         "> use TLS (server certificate and host name are verified)</label>";
    if (!c.mqtt_tls) b += "<p class=\"warn\"><b>UNENCRYPTED:</b> plain MQTT sends the user name, password and all readings in clear text. Use port 8883 with TLS.</p>";
    b += portalTextInput("Host", "mqtt_host", c.mqtt_host, "maxlength=\"253\"");
    b += portalTextInput("Port", "mqtt_port", std::to_string(c.mqtt_port), "inputmode=\"numeric\"");
    b += portalTextInput("User", "mqtt_user", c.mqtt_user, "maxlength=\"64\" autocomplete=\"off\"");
    b += secretInput("Password", "mqtt_pass", c.mqtt_pass);
    b += portalTextInput("Topic prefix (empty = " + htmlEscape(deviceRegistry().profile().slug) + "/&lt;device name&gt;)", "mqtt_prefix", c.mqtt_prefix, "maxlength=\"64\" autocomplete=\"off\"");
    b += "</fieldset>";

    if (deviceRegistry().profile().portal) b += deviceRegistry().profile().portal->renderFields(c);
    b += "<button type=\"submit\">Save and reboot</button></form>";
    return std::string(PAGE_HEAD_1) + htmlEscape(deviceRegistry().profile().portal_title) + PAGE_HEAD_2 + b + PAGE_TAIL;
}

HttpResponse PortalLogic::handle(const HttpRequest& req, uint64_t nowMs) {
    if (req.method == "GET" && req.path == "/") {
        HttpResponse r;
        r.body = renderIndex();
        return r;
    }
    if (req.method == "GET" && req.path == "/status") {
        HttpResponse r;
        r.contentType = "application/json";
        r.body = configStatusJson(live_, fw_.c_str());
        return r;
    }
    if (req.method == "POST" && req.path == "/save") return handleSave(req, nowMs);
    return errorResponse(404);
}

HttpResponse PortalLogic::handleSave(const HttpRequest& req, uint64_t nowMs) {
    if (haveAttempt_ && nowMs - lastAttemptMs_ < PORTAL_SAVE_MIN_INTERVAL_MS) {
        HttpResponse r = errorResponse(429);
        r.extraHeaders.push_back({"Retry-After", "2"});
        return r;
    }
    haveAttempt_ = true;
    lastAttemptMs_ = nowMs;
    if (req.contentType.compare(0, 33, "application/x-www-form-urlencoded") != 0) return errorResponse(415);
    if (req.body.size() > PORTAL_MAX_BODY) return errorResponse(413);
    std::map<std::string, std::string> f;
    if (!parseForm(req.body, f)) return errorResponse(400);

    auto get = [&](const char* k) -> const std::string* { auto it = f.find(k); return it == f.end() ? nullptr : &it->second; };
    auto nonEmpty = [&](const char* k) -> const std::string* { const std::string* v = get(k); return (v && !v->empty()) ? v : nullptr; };

    std::unique_ptr<CoreConfig> cp = live_.clone();
    CoreConfig& c = *cp;
    std::vector<std::string> errors;
    auto bad = [&](const char* field, const char* msg) { errors.push_back(std::string(field) + ": " + msg); };

    if (auto v = nonEmpty("device_name")) c.device_name = *v;
    if (auto v = nonEmpty("ssid_manual")) c.wifi_ssid = *v;
    else if (auto v2 = nonEmpty("ssid_choice")) c.wifi_ssid = *v2;
    if (get("wifi_open") && *get("wifi_open") == "on") c.wifi_pass.clear();
    else if (auto v = nonEmpty("wifi_pass")) c.wifi_pass = *v;
    if (auto v = nonEmpty("gateway_host")) c.gateway_host = *v;
    if (auto v = nonEmpty("gateway_port")) {
        uint32_t n = 0; bool ok = v->size() <= 5;
        for (char ch : *v) if (ch < '0' || ch > '9') ok = false;
        if (ok) { n = (uint32_t)atoi(v->c_str()); ok = n <= 65535; }
        if (ok) c.gateway_port = (uint16_t)n; else bad("gateway_port", "must be a number 1..65535");
    }
    if (auto v = nonEmpty("tunnel_token")) c.tunnel_token = *v;
    c.mqtt_enabled = get("mqtt_enabled") && *get("mqtt_enabled") == "on";
    if (auto v = get("mqtt_host")) c.mqtt_host = *v;
    if (auto v = nonEmpty("mqtt_port")) {
        uint32_t n = 0; bool ok = v->size() <= 5;
        for (char ch : *v) if (ch < '0' || ch > '9') ok = false;
        if (ok) { n = (uint32_t)atoi(v->c_str()); ok = n <= 65535; }
        if (ok) c.mqtt_port = (uint16_t)n; else bad("mqtt_port", "must be a number 1..65535");
    }
    if (get("mqtt_tls_form")) c.mqtt_tls = get("mqtt_tls") && *get("mqtt_tls") == "on";   // only a real form submit can change it
    if (auto v = get("mqtt_prefix")) c.mqtt_prefix = *v;                                  // empty = back to <slug>/<device_name>
    if (auto v = get("mqtt_user")) c.mqtt_user = *v;
    if (auto v = nonEmpty("mqtt_pass")) c.mqtt_pass = *v;
    if (deviceRegistry().profile().portal) deviceRegistry().profile().portal->applyForm(f, c, errors);
    // setup_pin, ota_password, gateway_auth are deliberately NOT settable from the portal.

    std::vector<std::string> v = validate(c);
    errors.insert(errors.end(), v.begin(), v.end());
    for (auto& m : missingRequired(c)) errors.push_back(m + ": required");
    if (!errors.empty()) {
        std::string b = "<h1 class=\"err\">Not saved</h1><ul>";
        for (auto& e : errors) b += "<li>" + htmlEscape(e) + "</li>";
        b += "</ul><p><a href=\"/\">Back to the form</a></p>";
        return page(400, b);
    }
    if (!store_.save(c)) return page(500, "<h1 class=\"err\">Could not write the configuration to flash</h1><p>Nothing was changed.</p>");
    live_.assignFrom(c);
    saved_ = true;
    HttpResponse r = page(200, "<h1>Saved</h1><p>Device <b>" + htmlEscape(c.device_name) +
                                   "</b> reboots in 3 seconds and joins the configured WiFi. You can close this page.</p>");
    r.rebootAfterMs = PORTAL_REBOOT_DELAY_MS;
    return r;
}
