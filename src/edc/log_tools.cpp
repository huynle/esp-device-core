#include "edc/log_tools.h"
#include <cstdio>
#include <string>

DeviceLogsWindow deviceLogsWindow(const ConsoleLog::Stats& s, bool hasSince, uint32_t since, uint32_t lines) {
    DeviceLogsWindow w;
    w.first_seq = s.first_seq;
    w.latest_seq = s.latest_seq;
    w.from = 1;
    w.to = 0;
    if (lines == 0) lines = 1;
    if (hasSince && since > s.latest_seq) {                    // sequence numbers restart at 1 every boot
        w.restarted = true;
        since = 0;
    }
    if (s.count == 0) return w;
    if (!hasSince) {
        w.to = s.latest_seq;
        w.from = s.latest_seq - s.first_seq + 1 > lines ? s.latest_seq - lines + 1 : s.first_seq;
        return w;
    }
    uint32_t start = since + 1;
    if (start < s.first_seq) {
        w.dropped = s.first_seq - start;
        start = s.first_seq;
    }
    w.from = start;
    if (start > s.latest_seq) { w.to = start - 1; return w; }
    w.to = s.latest_seq - start + 1 > lines ? start + lines - 1 : s.latest_seq;
    w.more = w.to < s.latest_seq;
    return w;
}

namespace {

const char* const kDesc =
    "Read the device's recent console log (what it printed on its USB console: boot, WiFi, tunnel, MQTT, OTA and product messages), oldest first. "
    "Every line has a sequence number `seq` (starts at 1 each boot) and `ms` (uptime when logged). To follow the log, call again with since=<the "
    "last seq you got>: you get the next lines without gaps; `more` says there are further lines, `dropped` counts lines that were evicted "
    "before you read them, and `restarted` means the device rebooted since your last call. Secrets are never logged. Read-only.";

std::vector<Prop> props(void*) {
    return {propIntDef("lines", false, "How many lines at most.", 1, DEVICE_LOGS_MAX_LINES, DEVICE_LOGS_DEFAULT_LINES),
            propIntMin("since", false, "Return only lines with a seq greater than this (the last seq of your previous call). Omit for the newest lines.", 0)};
}

void num(ByteOut& o, uint32_t v) {
    char b[12];
    snprintf(b, sizeof b, "%u", (unsigned)v);
    o.raw(b);
}

void run(void* ctx, ToolCall& call) {
    ConsoleLog& log = *(ConsoleLog*)ctx;
    const int64_t l64 = call.args["lines"] | (int64_t)DEVICE_LOGS_DEFAULT_LINES;
    const bool hasSince = call.args["since"].is<int64_t>();
    const int64_t s64 = hasSince ? call.args["since"].as<int64_t>() : 0;
    if (l64 < 1 || l64 > DEVICE_LOGS_MAX_LINES || s64 < 0) {     // the core checks types only; the ranges are checked here
        call.doc()["error"] = "lines must be 1.." + std::to_string(DEVICE_LOGS_MAX_LINES) + " and since >= 0";
        call.doc()["code"] = "bad_argument";
        return call.reply(true);
    }
    const uint32_t lines = (uint32_t)l64;
    const uint32_t since = s64 > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)s64;
    const DeviceLogsWindow w = deviceLogsWindow(log.stats(), hasSince, since, lines);
    call.replyStream([&log, &w](ByteOut& o) {
        o.raw("{\"first_seq\":"); num(o, w.first_seq);
        o.raw(",\"latest_seq\":"); num(o, w.latest_seq);
        o.raw(",\"dropped\":"); num(o, w.dropped);
        o.raw(w.more ? ",\"more\":true" : ",\"more\":false");
        o.raw(w.restarted ? ",\"restarted\":true" : ",\"restarted\":false");
        o.raw(",\"lines\":[");
        for (uint32_t q = w.from; q <= w.to && q >= w.from; q++) {
            char text[LOG_LINE_MAX_BYTES + 1];                      // one line at a time, on the stack
            size_t n = 0;
            uint32_t ms = 0;
            const bool ok = log.read(q, text, sizeof text, &n, &ms);
            if (q != w.from) o.raw(",");
            o.raw("{\"seq\":"); num(o, q);
            o.raw(",\"ms\":"); num(o, ok ? ms : 0);
            if (!ok) { o.raw(",\"text\":null}"); continue; }     // evicted while this reply was being streamed
            o.raw(",\"text\":\"");
            for (size_t i = 0; i < n; i++) {                        // printable ASCII only (LogRing): quote and backslash are all to escape
                if (text[i] == '"' || text[i] == '\\') o.write((uint8_t)'\\');
                o.write((uint8_t)text[i]);
            }
            o.raw("\"}");
        }
        o.raw("]}");
    });
}

} // namespace

bool addDeviceLogsTool(McpServer& server, ConsoleLog& log) {
    return server.addTool({"device_logs", "Device console log", kDesc, true, false, true, false, props, run, &log});
}
