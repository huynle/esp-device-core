// The device_logs MCP tool: the recent console lines from the log ring (edc/log_ring.h), oldest first, each with its sequence number, so a
// client can poll with since=<the last seq it saw> and never miss a line without knowing it. Read-only; registered by the runtime for every
// product (DeviceRuntime::attachMcp). The reply is streamed line by line (one line on the stack at a time, no response buffer). No Arduino headers.
//
// Arguments: lines (1..200, default 50), since (seq, >= 0; optional).
// Result:    {"first_seq":F,"latest_seq":L,"dropped":D,"more":M,"restarted":R,"lines":[{"seq":S,"ms":T,"text":"..."}, ...]}
//   without since: the newest `lines` lines.
//   with since:    the OLDEST `lines` lines newer than since; more = true when newer lines are left for the next poll; dropped = how many lines
//                  newer than since were evicted before this call (the gap the client can no longer get). since > latest_seq means the device
//                  restarted (sequence numbers start at 1 every boot): restarted = true and the window starts at the oldest stored line.
//   ms: uptime in milliseconds when the line was logged. text: printable ASCII; a line evicted while this reply was streamed has text null.
#pragma once
#include <cstdint>
#include "edc/log_ring.h"
#include "edc/mcp_server.h"

constexpr int DEVICE_LOGS_DEFAULT_LINES = 50;
constexpr int DEVICE_LOGS_MAX_LINES = 200;

struct DeviceLogsWindow {
    uint32_t from = 0, to = 0;      // seq range to return, inclusive; from > to: none
    uint32_t first_seq = 0, latest_seq = 0, dropped = 0;
    bool more = false, restarted = false;
};
// The window for one call, from the ring's counters. `hasSince` false: the newest `lines`.
DeviceLogsWindow deviceLogsWindow(const ConsoleLog::Stats& s, bool hasSince, uint32_t since, uint32_t lines);

// Registers device_logs on `server`, reading `log`. False when the name is taken. `log` must outlive the server.
bool addDeviceLogsTool(McpServer& server, ConsoleLog& log);
