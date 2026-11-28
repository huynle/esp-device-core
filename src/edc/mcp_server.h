// MCP server core: JSON-RPC 2.0 over single-response Streamable HTTP (stateless, no SSE), a tool registry, the low-memory guard and
// streamed responses. handlePost() is the whole transport contract: body in, (HTTP status, body) out. A product registers its tools
// with addTool(); the core owns the protocol, argument validation against the declared schema, tools/list streaming and the
// response framing. No Arduino headers.
//
// Memory: the registry keeps only a few pointers per tool. A tool's schema (its Prop list) is built on demand by the tool's props
// callback, for tools/list one tool at a time and for tools/call only for the tool being called, then freed.
#pragma once
#include <ArduinoJson.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>
#include "edc/body_sink.h"
#include "edc/platform_info.h"

struct McpHttpResponse {
    int status = 500;
    std::string body;   // empty for 202
};

// ---------------------------------------------------------------- tool schema
enum class Kind : uint8_t { Num, Int, Bool, Obj, Str };

struct Prop {
    const char* name;
    Kind kind;
    bool required;
    const char* desc;
    bool hasMin; double min;     // Num/Int bounds; for Str only max is used (maxLength)
    bool hasMax; double max;
    bool hasDef; double def;
    std::vector<Prop> sub;       // Kind::Obj: the object's own (strict) properties
    bool map = false;            // Kind::Obj (propMap): any key, each value a string, a whole number or a boolean; the tool checks them
};

// Property builders. Numbers always carry minimum/maximum unless the *Min form says otherwise.
Prop propNum(const char* n, bool req, const char* d, double mn, double mx);
Prop propInt(const char* n, bool req, const char* d, double mn, double mx);
Prop propIntDef(const char* n, bool req, const char* d, double mn, double mx, double def);
Prop propIntMin(const char* n, bool req, const char* d, double mn);
Prop propBoolDef(const char* n, const char* d, bool def);
Prop propObject(const char* n, const char* d, std::vector<Prop> sub);
Prop propStr(const char* n, bool req, const char* d, size_t maxLength);
// (since 0.7.0) A free-form object, e.g. config_set's {key: value}: schema "additionalProperties": {"type": ["string","integer","boolean"]},
// at least one property. The core checks that it is an object; the keys and values are the tool's to check (it can answer per key).
Prop propMap(const char* n, bool req, const char* d);

// ---------------------------------------------------------------- byte output (for streamed tool results)
class ByteOut {
public:
    virtual ~ByteOut() = default;
    virtual size_t write(uint8_t c) = 0;
    virtual size_t write(const uint8_t* p, size_t n) = 0;
    void raw(const char* z);
    void raw(const std::string& s) { write((const uint8_t*)s.data(), s.size()); }
};
using ToolGen = std::function<void(ByteOut&)>;   // emits ONE JSON value (the core calls it twice: escaped into `text`, then as-is)

// ---------------------------------------------------------------- tools
class McpServer;
class ToolCall;
using ToolPropsFn = std::vector<Prop> (*)(void* ctx);
using ToolRunFn = void (*)(void* ctx, ToolCall& call);

struct ToolDef {
    const char* name;            // string literals: the registry stores the pointers, never copies
    const char* title;
    const char* description;
    bool readOnly = false, destructive = false, idempotent = false;
    bool openWorld = false;      // reaches a server outside the device
    ToolPropsFn props = nullptr; // null = no arguments
    ToolRunFn run = nullptr;     // required
    void* ctx = nullptr;         // handed back to props() and run()
    bool heapExempt = false;     // still runs when the low-memory guard refuses everything else (e.g. the tool that switches an output OFF)
};

// One tools/call in flight. The handler fills doc() and calls reply(), or streams with replyStream(). A handler that returns
// without replying makes the core answer with a JSON-RPC internal error.
class ToolCall {
public:
    McpServer& server;
    JsonObjectConst args;                       // validated against the declared schema
    JsonDocument& doc() { return doc_; }        // scratch for the structured result
    void reply(bool isError = false);
    void replyStream(const ToolGen& gen, bool isError = false);
    bool replied() const { return replied_; }

private:
    friend class McpServer;
    ToolCall(McpServer& s, IBodySink& sink, JsonVariantConst id, JsonObjectConst a) : server(s), args(a), sink_(sink), id_(id) {}
    JsonDocument doc_;
    IBodySink& sink_;
    JsonVariantConst id_;
    bool replied_ = false;
};

// ---------------------------------------------------------------- server
class McpServer {
public:
    McpServer() = default;
    virtual ~McpServer() = default;
    McpServer(const McpServer&) = delete;
    McpServer& operator=(const McpServer&) = delete;

    // Registers a tool; false (nothing registered) for a null/empty name, a missing run function or a name already registered.
    bool addTool(const ToolDef& t);
    size_t toolCount() const { return tools_.size(); }

    // Buffered convenience (tests, stdio sim): the whole body in a string.
    McpHttpResponse handlePost(const std::string& body);
    // Streaming: the response is written to `sink` in small pieces; never holds a whole large body.
    void handle(const std::string& body, IBodySink& sink);

    // Low-memory guard: while largestFreeBlock() < minBlock every request is refused with HTTP 503 (nothing is executed), except
    // a tools/call of a tool registered with heapExempt. Optional; unset = never refuse.
    void setHeapGuard(std::function<size_t()> largestFreeBlock, size_t minBlock) {
        heapGuard_ = std::move(largestFreeBlock);
        heapGuardMin_ = minBlock;
    }
    // initialize: serverInfo.name = name, or "<name>-<instance>" once an instance name is set; `instructions` is optional text.
    void setServerInfo(const char* name, const char* version, const char* instructions = "") {
        serverName_ = name ? name : "";
        serverVersion_ = version ? version : "";
        instructions_ = instructions ? instructions : "";
    }
    void setInstanceName(const std::string& name) { instance_ = name; }
    const std::string& instanceName() const { return instance_; }
    // Source of platform values for a device-info tool (heap, reset reason, WiFi/tunnel). Optional.
    void setPlatform(IPlatformInfo* p) { platform_ = p; }
    IPlatformInfo* platform() const { return platform_; }

private:
    std::vector<ToolDef> tools_;
    std::string instance_, serverName_ = "device", serverVersion_ = "0", instructions_;
    IPlatformInfo* platform_ = nullptr;
    std::function<size_t()> heapGuard_;
    size_t heapGuardMin_ = 0;
};
