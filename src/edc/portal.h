// Setup-portal logic. Pure: the firmware only moves bytes
// between a TCP socket and HttpRequestParser / PortalLogic / serializeResponse.
// Routes: GET /, POST /save, GET /status. Everything else is 404. No device control endpoints.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>
#include "edc/config_registry.h"
#include "edc/device_config.h"

constexpr size_t PORTAL_MAX_BODY = 2048;
constexpr size_t PORTAL_MAX_HEAD = 4096;
constexpr uint32_t PORTAL_SAVE_MIN_INTERVAL_MS = 2000;
constexpr uint32_t PORTAL_REBOOT_DELAY_MS = 3000;

struct HttpRequest {
    std::string method;        // upper-case
    std::string path;          // without query/fragment
    std::string contentType;   // lower-cased value of Content-Type, "" if absent
    std::string body;
};

struct HttpResponse {
    int status = 200;
    std::string contentType = "text/html; charset=utf-8";
    std::string body;
    std::vector<std::pair<std::string, std::string>> extraHeaders;
    uint32_t rebootAfterMs = 0;    // >0: the firmware reboots this long after sending
};

// Minimal plain error response (used when the request could not even be parsed).
HttpResponse errorResponse(int status);

// Full HTTP/1.1 response bytes (status line, security headers incl. Cache-Control: no-store, body).
std::string serializeResponse(const HttpResponse& r);

// Incremental request reader for one connection (Connection: close, one request).
class HttpRequestParser {
public:
    enum class State { NeedMore, Complete, Error };
    State feed(const char* data, size_t len);
    const HttpRequest& request() const { return req_; }
    int errorStatus() const { return errStatus_; }     // valid in State::Error
private:
    State fail(int status) { errStatus_ = status; state_ = State::Error; return state_; }
    std::string buf_;
    HttpRequest req_;
    State state_ = State::NeedMore;
    bool headDone_ = false;
    size_t bodyStart_ = 0, contentLength_ = 0;
    int errStatus_ = 400;
};

std::string htmlEscape(const std::string& s);
bool urlDecode(const std::string& in, std::string& out);   // '+' -> space, %XX; false on bad escape
bool parseForm(const std::string& body, std::map<std::string, std::string>& out);   // false if malformed
// Building blocks for a product's portal extension (IPortalExtension::renderFields).
std::string portalTextInput(const std::string& label, const char* name, const std::string& value, const char* extra = "");
std::string portalTrimmedNumber(double v);

class PortalLogic {
public:
    // `live` is the running config; on a successful save it is replaced by the new one.
    PortalLogic(CoreConfig& live, IConfigStore& store, const char* fwVersion);
    HttpResponse handle(const HttpRequest& req, uint64_t nowMs);
    void setScanResults(const std::vector<std::string>& ssids) { scan_ = ssids; }
    bool saved() const { return saved_; }
private:
    HttpResponse handleSave(const HttpRequest& req, uint64_t nowMs);
    std::string renderIndex() const;
    CoreConfig& live_;
    IConfigStore& store_;
    std::string fw_;
    std::vector<std::string> scan_;
    bool saved_ = false;
    bool haveAttempt_ = false;
    uint64_t lastAttemptMs_ = 0;
};
