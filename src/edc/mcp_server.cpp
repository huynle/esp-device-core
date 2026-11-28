#include "edc/mcp_server.h"
#include <cstring>

// ---------------------------------------------------------------- property builders
Prop propNum(const char* n, bool req, const char* d, double mn, double mx) { return {n, Kind::Num, req, d, true, mn, true, mx, false, 0, {}}; }
Prop propInt(const char* n, bool req, const char* d, double mn, double mx) { return {n, Kind::Int, req, d, true, mn, true, mx, false, 0, {}}; }
Prop propIntDef(const char* n, bool req, const char* d, double mn, double mx, double def) { return {n, Kind::Int, req, d, true, mn, true, mx, true, def, {}}; }
Prop propIntMin(const char* n, bool req, const char* d, double mn) { return {n, Kind::Int, req, d, true, mn, false, 0, false, 0, {}}; }
Prop propBoolDef(const char* n, const char* d, bool def) { return {n, Kind::Bool, false, d, false, 0, false, 0, true, def ? 1.0 : 0.0, {}}; }
Prop propObject(const char* n, const char* d, std::vector<Prop> sub) { return {n, Kind::Obj, false, d, false, 0, false, 0, false, 0, std::move(sub)}; }
Prop propStr(const char* n, bool req, const char* d, size_t maxLength) { return {n, Kind::Str, req, d, false, 0, true, (double)maxLength, false, 0, {}}; }
Prop propMap(const char* n, bool req, const char* d) { return {n, Kind::Obj, req, d, false, 0, false, 0, false, 0, {}, true}; }

void ByteOut::raw(const char* z) { write((const uint8_t*)z, strlen(z)); }

namespace {

// ---------------------------------------------------------------- JSON-RPC envelope helpers
bool hasKey(JsonObjectConst o, const char* key) { return o[key].is<JsonVariantConst>(); }

// Everything a response consists of goes through one of these into the IBodySink, so no whole-body copy ever exists.
class SinkOut : public ByteOut {
public:
    explicit SinkOut(IBodySink& s) : s_(s) {}
    size_t write(uint8_t c) override { char ch = (char)c; s_.write(&ch, 1); return 1; }
    size_t write(const uint8_t* p, size_t n) override { s_.write((const char*)p, n); return n; }
private:
    IBodySink& s_;
};

// Writes bytes as the CONTENT of a JSON string: the same escaping ArduinoJson applies when it serializes a string value
// (quote, backslash, \b \f \n \r \t; everything else is passed through), so the text field of a tool result stays
// byte-identical to the compact structured object serialized on its own.
class EscapingOut : public ByteOut {
public:
    explicit EscapingOut(ByteOut& o) : o_(o) {}
    size_t write(uint8_t c) override {
        const char* esc = nullptr;
        switch (c) {
            case '"': esc = "\\\""; break;
            case '\\': esc = "\\\\"; break;
            case '\b': esc = "\\b"; break;
            case '\f': esc = "\\f"; break;
            case '\n': esc = "\\n"; break;
            case '\r': esc = "\\r"; break;
            case '\t': esc = "\\t"; break;
        }
        if (esc) o_.write((const uint8_t*)esc, 2);
        else o_.write(&c, 1);
        return 1;
    }
    size_t write(const uint8_t* p, size_t n) override { for (size_t i = 0; i < n; i++) write(p[i]); return n; }
private:
    ByteOut& o_;
};

std::string idJson(JsonVariantConst id) {
    std::string s;
    serializeJson(id, s);                        // string/number ids; an absent id serializes as null
    return s;
}

void rpcError(IBodySink& sink, int http, JsonVariantConst id, int code, const std::string& msg) {
    JsonDocument d;
    d["jsonrpc"] = "2.0";
    if (id.isNull()) d["id"] = nullptr; else d["id"] = id;
    d["error"]["code"] = code;
    d["error"]["message"] = msg;
    sink.begin(http, true);
    SinkOut out(sink);
    serializeJson(d, out);
}

void rpcResult(IBodySink& sink, JsonVariantConst id, JsonDocument& result) {
    JsonDocument d;
    d["jsonrpc"] = "2.0";
    d["id"] = id;
    d["result"] = result;
    sink.begin(200, true);
    SinkOut out(sink);
    serializeJson(d, out);
}

// tools/call result: {"jsonrpc":"2.0","id":..,"result":{"content":[{"type":"text","text":"<json>"}],"structuredContent":<json>,"isError":b}}
// The same structured value is emitted twice (escaped into `text`, then as-is); `gen` produces it on demand.
void toolResult(IBodySink& sink, JsonVariantConst id, const ToolGen& gen, bool isError) {
    const std::string idj = idJson(id);
    sink.begin(200, true);
    SinkOut out(sink);
    out.raw("{\"jsonrpc\":\"2.0\",\"id\":");
    out.raw(idj);
    out.raw(",\"result\":{\"content\":[{\"type\":\"text\",\"text\":\"");
    {
        EscapingOut esc(out);
        gen(esc);
    }
    out.raw("\"}],\"structuredContent\":");
    gen(out);
    out.raw(isError ? ",\"isError\":true}}" : ",\"isError\":false}}");
}

// ---------------------------------------------------------------- argument validation
std::string validateProps(const std::vector<Prop>& props, JsonObjectConst args, const std::string& where) {
    for (JsonPairConst kv : args) {
        bool known = false;
        for (const Prop& p : props) known |= strcmp(p.name, kv.key().c_str()) == 0;
        if (!known) return std::string("unexpected property '") + kv.key().c_str() + "' for " + where;
    }
    for (const Prop& p : props) {
        JsonVariantConst v = args[p.name];
        if (v.isNull()) {
            if (p.required && !hasKey(args, p.name)) return std::string("missing required argument '") + p.name + "'";
            if (hasKey(args, p.name)) return std::string("argument '") + p.name + "' must not be null";
            continue;
        }
        bool typeOk = false;
        const char* want = "";
        switch (p.kind) {
            case Kind::Int: typeOk = v.is<int64_t>(); want = "an integer"; break;
            case Kind::Num: typeOk = v.is<double>(); want = "a number"; break;
            case Kind::Bool: typeOk = v.is<bool>(); want = "a boolean"; break;
            case Kind::Obj: typeOk = v.is<JsonObjectConst>(); want = "an object"; break;
            case Kind::Str: typeOk = v.is<const char*>(); want = "a string"; break;
        }
        if (!typeOk) return std::string("argument '") + p.name + "' must be " + want;
        if (p.kind == Kind::Str && p.hasMax && strlen(v.as<const char*>()) > (size_t)p.max)
            return std::string("argument '") + p.name + "' must be at most " + std::to_string((int)p.max) + " characters";
        if (p.kind == Kind::Obj && !p.map) {
            std::string inner = validateProps(p.sub, v.as<JsonObjectConst>(), std::string(where) + "." + p.name);
            if (!inner.empty()) return inner;
        }
    }
    return "";
}

// ---------------------------------------------------------------- tools/list
void describeProps(JsonObject schema, const std::vector<Prop>& props) {
    schema["type"] = "object";
    JsonObject jp = schema["properties"].to<JsonObject>();
    JsonArray required;
    for (const Prop& p : props) {
        JsonObject o = jp[p.name].to<JsonObject>();
        const bool isInt = p.kind == Kind::Int;
        o["type"] = p.kind == Kind::Int ? "integer" : p.kind == Kind::Num ? "number" : p.kind == Kind::Bool ? "boolean" : p.kind == Kind::Str ? "string" : "object";
        o["description"] = p.desc;
        if (p.kind == Kind::Str && p.hasMax) o["maxLength"] = (int64_t)p.max;
        if (p.hasMin && p.kind != Kind::Str) { if (isInt) o["minimum"] = (int64_t)p.min; else o["minimum"] = p.min; }
        if (p.hasMax && p.kind != Kind::Str) { if (isInt) o["maximum"] = (int64_t)p.max; else o["maximum"] = p.max; }
        if (p.hasDef && p.kind != Kind::Str) {
            if (p.kind == Kind::Bool) o["default"] = p.def != 0;
            else if (isInt) o["default"] = (int64_t)p.def;
            else o["default"] = p.def;
        }
        if (p.kind == Kind::Obj && p.map) {
            JsonArray types = o["additionalProperties"]["type"].to<JsonArray>();
            types.add("string"); types.add("integer"); types.add("boolean");
            o["minProperties"] = 1;
        } else if (p.kind == Kind::Obj) {
            describeProps(o, p.sub);
        }
        if (p.required) {
            if (required.isNull()) required = schema["required"].to<JsonArray>();
            required.add(p.name);
        }
    }
    schema["additionalProperties"] = false;
}

void describeTool(JsonObject out, const ToolDef& t, const std::vector<Prop>& props) {
    out["name"] = t.name;
    out["title"] = t.title;
    out["description"] = t.description;
    describeProps(out["inputSchema"].to<JsonObject>(), props);
    JsonObject a = out["annotations"].to<JsonObject>();
    a["title"] = t.title;
    a["readOnlyHint"] = t.readOnly;
    if (!t.readOnly) {
        a["destructiveHint"] = t.destructive;
        a["idempotentHint"] = t.idempotent;
    }
    a["openWorldHint"] = t.openWorld;
}

std::vector<Prop> propsOf(const ToolDef& t) { return t.props ? t.props(t.ctx) : std::vector<Prop>(); }

const char* const SUPPORTED[] = {"2025-06-18", "2025-03-26", "2024-11-05"};

} // namespace

// ---------------------------------------------------------------- ToolCall
void ToolCall::reply(bool isError) {
    replied_ = true;
    toolResult(sink_, id_, ToolGen([this](ByteOut& o) { serializeJson(doc_, o); }), isError);
}

void ToolCall::replyStream(const ToolGen& gen, bool isError) {
    replied_ = true;
    toolResult(sink_, id_, gen, isError);
}

// ---------------------------------------------------------------- McpServer
bool McpServer::addTool(const ToolDef& t) {
    if (!t.name || !*t.name || !t.run) return false;
    for (const ToolDef& e : tools_) if (strcmp(e.name, t.name) == 0) return false;
    tools_.push_back(t);
    return true;
}

McpHttpResponse McpServer::handlePost(const std::string& body) {
    StringSink sink;
    handle(body, sink);
    return {sink.status, std::move(sink.body)};
}

void McpServer::handle(const std::string& body, IBodySink& sink) {
    JsonDocument req;
    if (deserializeJson(req, body)) return rpcError(sink, 400, JsonVariantConst(), -32700, "Parse error");
    if (req.is<JsonArray>()) return rpcError(sink, 400, JsonVariantConst(), -32600, "Batch requests are not supported");
    if (!req.is<JsonObject>()) return rpcError(sink, 400, JsonVariantConst(), -32600, "Invalid Request");
    JsonObject o = req.as<JsonObject>();
    JsonVariantConst id = o["id"];
    bool hasId = hasKey(o, "id") && !id.isNull();

    if (!o["jsonrpc"].is<const char*>() || strcmp(o["jsonrpc"].as<const char*>(), "2.0") != 0)
        return rpcError(sink, 400, id, -32600, "Invalid Request: jsonrpc must be \"2.0\"");
    if (!o["method"].is<const char*>()) {
        if (hasKey(o, "result") || hasKey(o, "error")) return sink.begin(202, false);   // a client response: ignore
        return rpcError(sink, 400, id, -32600, "Invalid Request: missing method");
    }
    const char* method = o["method"].as<const char*>();
    if (!hasId) return sink.begin(202, false);                                                  // notification

    // Low-memory guard: refuse before doing anything (the exempt tool, e.g. the one that switches an output OFF, is never refused).
    if (heapGuard_) {
        const size_t largest = heapGuard_();
        bool isExempt = false;
        if (strcmp(method, "tools/call") == 0) {
            const char* name = o["params"]["name"] | "";
            for (const ToolDef& t : tools_) if (t.heapExempt && strcmp(t.name, name) == 0) isExempt = true;
        }
        if (largest < heapGuardMin_ && !isExempt)
            return rpcError(sink, 503, id, -32000,
                            "low memory: largest free heap block " + std::to_string(largest) + " bytes < " + std::to_string(heapGuardMin_) +
                                "; request refused, nothing was changed; retry shortly");
    }

    if (strcmp(method, "initialize") == 0) {
        const char* want = o["params"]["protocolVersion"] | "";
        const char* chosen = SUPPORTED[0];
        for (const char* v : SUPPORTED) if (strcmp(v, want) == 0) chosen = v;
        JsonDocument r;
        r["protocolVersion"] = chosen;
        r["capabilities"]["tools"]["listChanged"] = false;
        r["serverInfo"]["name"] = instance_.empty() ? serverName_ : serverName_ + "-" + instance_;
        r["serverInfo"]["version"] = serverVersion_;
        if (!instructions_.empty()) r["instructions"] = instructions_;
        return rpcResult(sink, id, r);
    }
    if (strcmp(method, "ping") == 0) {
        JsonDocument r;
        r.to<JsonObject>();
        return rpcResult(sink, id, r);
    }
    if (strcmp(method, "tools/list") == 0) {
        // Streamed tool by tool: one small document at a time instead of one big document plus its serialization.
        sink.begin(200, true);
        SinkOut out(sink);
        out.raw("{\"jsonrpc\":\"2.0\",\"id\":");
        out.raw(idJson(id));
        out.raw(",\"result\":{\"tools\":[");
        bool first = true;
        for (const ToolDef& t : tools_) {
            const std::vector<Prop> props = propsOf(t);
            JsonDocument d;
            describeTool(d.to<JsonObject>(), t, props);
            if (!first) out.raw(",");
            first = false;
            serializeJson(d, out);
        }
        out.raw("]}}");
        return;
    }
    if (strcmp(method, "tools/call") == 0) {
        JsonVariantConst params = o["params"];
        if (!params.is<JsonObjectConst>()) return rpcError(sink, 200, id, -32602, "Invalid params: expected an object");
        if (!params["name"].is<const char*>()) return rpcError(sink, 200, id, -32602, "Invalid params: missing tool name");
        const char* name = params["name"].as<const char*>();
        const ToolDef* tool = nullptr;
        for (const ToolDef& t : tools_) if (strcmp(t.name, name) == 0) tool = &t;
        if (!tool) return rpcError(sink, 200, id, -32602, std::string("Unknown tool: ") + name);

        JsonDocument empty;
        JsonObjectConst args = empty.to<JsonObject>();
        JsonVariantConst a = params["arguments"];
        if (!a.isNull()) {
            if (!a.is<JsonObjectConst>()) return rpcError(sink, 200, id, -32602, "Invalid params: arguments must be an object");
            args = a.as<JsonObjectConst>();
        }
        {
            const std::vector<Prop> props = propsOf(*tool);       // built for this tool only, freed before the handler runs
            std::string bad = validateProps(props, args, tool->name);
            if (!bad.empty()) return rpcError(sink, 200, id, -32602, "Invalid params: " + bad);
        }
        ToolCall call(*this, sink, id, args);
        tool->run(tool->ctx, call);
        if (!call.replied()) return rpcError(sink, 200, id, -32603, "internal error");
        return;
    }
    return rpcError(sink, 200, id, -32601, std::string("Method not found: ") + method);
}
