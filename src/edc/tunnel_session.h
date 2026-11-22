// Gateway tunnel wire v1 (legacy): pure frame logic.
// The WebSocket/TLS transport lives in the device glue and just calls onFrame() and provides send().
// No Arduino headers.
#pragma once
#include <cstddef>
#include <functional>
#include <string>
#include "edc/mcp_server.h"

class TunnelSession {
public:
    using SendFn = std::function<void(const std::string& frame)>;
    // Raw bytes per data frame. Small on purpose (tools-list-oom): a 12-20 KB reply is streamed as ~8-14 frames of
// <= 2 KB base64 each, so no allocation larger than a few KB is needed on the ~96 KB heap of the ESP32-C3. The wire
// protocol allows up to 32 KiB per frame; many small frames are valid. A multiple of 3 keeps base64 padding to the last frame.
static constexpr size_t kDefaultChunkBytes = 1536;
    static constexpr size_t kMaxBodyBytes = 16 * 1024;        // decoded request body limit

    TunnelSession(McpServer& mcp, SendFn send, size_t chunkBytes = kDefaultChunkBytes,
                  size_t maxBodyBytes = kMaxBodyBytes);

    // One WebSocket text frame from the gateway.
    void onFrame(const char* text, size_t len);

private:
    class ResponseStream;                                       // IBodySink -> head / data* / end frames
    void respond(uint64_t id, int status, const std::string& body, const char* contentType,
                 const char* allow = nullptr);
    void failRequest(uint64_t id, bool headSent);              // out of memory before the response started: 500 or drop
    void handleReq(uint64_t id, const char* method, const char* path, const char* b64, size_t b64len);

    McpServer& mcp_;
    SendFn send_;
    size_t chunk_;
    size_t maxBody_;
};
