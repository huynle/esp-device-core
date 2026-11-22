// The three OTA tools of an MCP device: ota_status (read), ota_check (fetches and verifies, installs nothing) and
// ota_update {version} (exact version only; returns at once, the download runs in the device loop). They sit on top of IOtaApi, so
// this header does not depend on the OTA library. No Arduino headers.
#pragma once
#include "edc/mcp_server.h"
#include "edc/ota_api.h"

// Tool descriptions. A product replaces them to say what ITS device refuses (e.g. "while the output is on"); null keeps the default.
struct OtaToolText {
    const char* status = nullptr;
    const char* check = nullptr;
    const char* update = nullptr;
};

class OtaMcpTools {
public:
    // `currentVersion` is reported by ota_check; the pointer must stay valid (a string literal).
    explicit OtaMcpTools(const char* currentVersion, OtaToolText text = OtaToolText()) : version_(currentVersion), text_(text) {}
    // The OTA service behind the tools. Optional: without it every tool answers ota_unavailable (the tools are still listed).
    void setApi(IOtaApi* a) { api_ = a; }
    IOtaApi* api() const { return api_; }
    // Registers ota_status, ota_check, ota_update, in this order. False if any of them was refused (name taken).
    bool registerWith(McpServer& server);

private:
    static void runStatus(void* self, ToolCall& call);
    static void runCheck(void* self, ToolCall& call);
    static void runUpdate(void* self, ToolCall& call);
    static std::vector<Prop> updateProps(void*);
    const char* version_;
    OtaToolText text_;
    IOtaApi* api_ = nullptr;
};
