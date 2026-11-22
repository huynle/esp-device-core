#include "edc/tunnel_session.h"
#include <ArduinoJson.h>
#include <cstdio>
#include <cstring>
#include <new>
#include "edc/base64.h"

TunnelSession::TunnelSession(McpServer& mcp, SendFn send, size_t chunkBytes, size_t maxBodyBytes)
    : mcp_(mcp), send_(std::move(send)), chunk_(chunkBytes ? chunkBytes : kDefaultChunkBytes), maxBody_(maxBodyBytes) {}

namespace {
bool isMcpPath(const char* p) {
    if (strncmp(p, "/mcp", 4) != 0) return false;
    char c = p[4];
    return c == '\0' || c == '?' || c == '/';
}
const char* const JSON_TYPE = "application/json";
const char* const ERROR_BODY = "{\"error\":\"internal error: out of memory\"}";
} // namespace

// Turns a streamed body into wire frames: head when begin() is called, a data frame every `chunk` raw bytes, end on
// finish(). The raw chunk buffer and the frame string are allocated once per response (both bounded by chunk), and the
// frame is built in place with base64Append: no whole-body copy anywhere.
class TunnelSession::ResponseStream : public IBodySink {
public:
    ResponseStream(TunnelSession& t, uint64_t id) : t_(t), id_(id) {}

    void begin(int status, bool hasBody) override {
        const char* allow = nullptr;
        if (status == 405) allow = "POST";
        char head[160];
        const char* hdrs = hasBody ? "{\"Content-Type\":[\"application/json\"]}" : allow ? "{\"Allow\":[\"POST\"]}" : "{}";
        snprintf(head, sizeof head, "{\"t\":\"head\",\"id\":%llu,\"s\":%d,\"h\":%s}", (unsigned long long)id_, status, hdrs);
        // The error `end` is prepared BEFORE the head goes out: once a response has started, terminating it must not
        // need an allocation (it is what we fall back to when memory runs out half way).
        char end[96];
        snprintf(end, sizeof end, "{\"t\":\"end\",\"id\":%llu,\"e\":\"internal\"}", (unsigned long long)id_);
        errorEnd_ = end;
        t_.send_(std::string(head));
        headSent_ = true;
    }
    void write(const char* d, size_t n) override {
        if (raw_.capacity() < t_.chunk_) raw_.reserve(t_.chunk_);
        while (n) {
            size_t room = t_.chunk_ - raw_.size();
            size_t take = n < room ? n : room;
            raw_.append(d, take);
            d += take;
            n -= take;
            if (raw_.size() >= t_.chunk_) flush();
        }
    }
    void finish() {
        flush();
        sendEnd(nullptr);
    }
    void sendEnd(const char* errorClass) {
        char end[96];
        if (errorClass) snprintf(end, sizeof end, "{\"t\":\"end\",\"id\":%llu,\"e\":\"%s\"}", (unsigned long long)id_, errorClass);
        else snprintf(end, sizeof end, "{\"t\":\"end\",\"id\":%llu}", (unsigned long long)id_);
        t_.send_(std::string(end));
        ended_ = true;
    }
    // Terminates a started response with an error class. Allocation-free by construction.
    void abortWithError() {
        if (!headSent_ || ended_) return;
        ended_ = true;
        t_.send_(errorEnd_);
    }
    bool headSent() const { return headSent_; }
    bool ended() const { return ended_; }

private:
    void flush() {
        if (raw_.empty()) return;
        frame_.clear();
        frame_.reserve(raw_.size() / 3 * 4 + 64);
        char pre[64];
        snprintf(pre, sizeof pre, "{\"t\":\"data\",\"id\":%llu,\"d\":\"", (unsigned long long)id_);
        frame_ += pre;
        base64Append(frame_, (const uint8_t*)raw_.data(), raw_.size());
        frame_ += "\"}";
        raw_.clear();
        t_.send_(frame_);
    }
    TunnelSession& t_;
    uint64_t id_;
    std::string raw_, frame_, errorEnd_;
    bool headSent_ = false, ended_ = false;
};

// Small fixed replies (404, 405, ...).
void TunnelSession::respond(uint64_t id, int status, const std::string& body, const char* contentType, const char*) {
    ResponseStream rs(*this, id);
    rs.begin(status, contentType != nullptr);
    if (!body.empty()) rs.write(body.data(), body.size());
    rs.finish();
}

// Out of memory (or another allocation failure) before the response started: a tiny 500, or drop the request if even
// that does not fit. Never lets std::bad_alloc reach the firmware's terminate handler.
void TunnelSession::failRequest(uint64_t id, bool) {
#if defined(__cpp_exceptions)
    try {
        respond(id, 500, ERROR_BODY, JSON_TYPE);
    } catch (...) {
        // memory is still exhausted: drop the request (the gateway times it out); the firmware keeps running
    }
#else
    (void)id;
#endif
}

void TunnelSession::handleReq(uint64_t id, const char* method, const char* path, const char* b64, size_t b64len) {
    if (!isMcpPath(path)) return respond(id, 404, "{\"error\":\"not found\"}", JSON_TYPE);
    if (strcmp(method, "GET") == 0) return respond(id, 405, "", nullptr, "POST");
    if (strcmp(method, "DELETE") == 0) return respond(id, 200, "", nullptr);   // stateless: session end is a no-op
    if (strcmp(method, "POST") != 0) return respond(id, 404, "{\"error\":\"not found\"}", JSON_TYPE);

    size_t decoded = base64DecodedSize(b64, b64len);
    if (decoded == (size_t)-1) return respond(id, 400, "{\"error\":\"invalid base64 body\"}", JSON_TYPE);
    if (decoded > maxBody_) return respond(id, 413, "{\"error\":\"request body too large\"}", JSON_TYPE);
    std::string body;
    if (!base64Decode(b64, b64len, body)) return respond(id, 400, "{\"error\":\"invalid base64 body\"}", JSON_TYPE);

    ResponseStream rs(*this, id);
#if defined(__cpp_exceptions)
    try {
        mcp_.handle(body, rs);
        rs.finish();
    } catch (const std::bad_alloc&) {
        if (rs.ended()) return;
        if (rs.headSent()) {
            rs.abortWithError();                   // started: end it with an error class (no allocation)
        } else {
            body = std::string();                  // release before answering
            failRequest(id, false);
        }
    }
#else
    mcp_.handle(body, rs);
    rs.finish();
#endif
}

void TunnelSession::onFrame(const char* text, size_t len) {
#if defined(__cpp_exceptions)
    try {
#endif
        JsonDocument f;
        if (deserializeJson(f, text, len)) return;                  // not JSON: nothing to answer
        if (!f.is<JsonObject>()) return;
        const char* t = f["t"] | "";
        if (strcmp(t, "req") != 0) return;                          // cancel + unknown frame types are ignored
        if (!f["id"].is<uint64_t>()) return;                        // cannot answer a request without an id
        uint64_t id = f["id"].as<uint64_t>();
        const char* m = f["m"] | "";
        const char* p = f["p"] | "";
        const char* d = f["d"] | "";
        handleReq(id, m, p, d, strlen(d));
#if defined(__cpp_exceptions)
    } catch (const std::bad_alloc&) {
        // Could not even parse or decode the request (memory exhausted): nothing more can be done for it. The caller
        // (the firmware main loop) keeps running; the gateway times the request out.
    }
#endif
}
