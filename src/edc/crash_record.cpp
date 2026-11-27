#include "edc/crash_record.h"
#include <cstddef>
#include <cstdio>
#include <cstring>

// ================================================================ the record
namespace {

// CRC-32 (IEEE 802.3, reflected), bitwise: no table, nothing that could be missing in the panic handler.
uint32_t crc32(const uint8_t* p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
    }
    return ~c;
}

// Printable ASCII without quote and backslash, cut to cap-1, NUL terminated: never needs JSON escaping.
void safeCopy(char* dst, size_t cap, const char* src) {
    size_t i = 0;
    if (src)
        for (; src[i] && i + 1 < cap; i++) {
            const unsigned char u = (unsigned char)src[i];
            dst[i] = (u < 0x20 || u >= 0x7F || u == '"' || u == '\\') ? '?' : (char)u;
        }
    for (size_t k = i; k < cap; k++) dst[k] = 0;
}

constexpr size_t kCrcFrom = offsetof(CrashRecord, crc) + sizeof(uint32_t);

} // namespace

uint32_t crashRecordCrc(const CrashRecord& r) { return crc32((const uint8_t*)&r + kCrcFrom, sizeof(CrashRecord) - kCrcFrom); }

void crashRecordWrite(CrashRecord& r, const CrashCapture& c) {
    r.magic = 0;                                            // invalid while it is being written
    r.version = CRASH_VERSION;
    r.size = (uint16_t)sizeof(CrashRecord);
    r.pc = c.has_pc ? c.pc : 0;
    r.addr = c.has_regs ? c.addr : 0;
    r.cause = c.has_regs ? c.cause : 0;
    r.uptime_s = c.uptime_s;
    r.core = c.core;
    r.arch = (uint8_t)c.arch;
    const size_t n = c.bt ? (c.bt_len < CRASH_BT_MAX ? c.bt_len : CRASH_BT_MAX) : 0;
    for (size_t i = 0; i < CRASH_BT_MAX; i++) r.bt[i] = i < n ? c.bt[i] : 0;
    r.bt_len = (uint8_t)n;
    r.flags = (uint8_t)((c.has_pc ? CRASH_HAS_PC : 0) | (c.has_regs ? CRASH_HAS_REGS : 0) |
                        ((c.bt && (c.bt_more || c.bt_len > CRASH_BT_MAX)) ? CRASH_BT_MORE : 0));
    safeCopy(r.exc, sizeof r.exc, c.exc);
    safeCopy(r.fw, sizeof r.fw, c.fw);
    r.crc = crashRecordCrc(r);
    r.magic = CRASH_MAGIC;
}

bool crashRecordValid(const CrashRecord& r) {
    return r.magic == CRASH_MAGIC && r.version == CRASH_VERSION && r.size == sizeof(CrashRecord) && r.crc == crashRecordCrc(r) &&
           r.bt_len <= CRASH_BT_MAX;
}

void crashRecordClear(CrashRecord& r) {
    r.magic = 0;
    r.crc = ~r.crc;
}

bool crashResetIsCrash(const char* why) {
    if (!why) return false;
    for (const char* k : {"panic", "task-watchdog", "interrupt-watchdog", "other-watchdog"})
        if (strcmp(why, k) == 0) return true;
    return false;
}

// ================================================================ the next boot
CrashReport crashReportFromBoot(CrashRecord& rtc, const char* resetReason) {
    CrashReport out;
    const bool valid = crashRecordValid(rtc);
    if (!valid && !crashResetIsCrash(resetReason)) { crashRecordClear(rtc); return out; }
    out.present = true;
    char reason[CRASH_REASON_MAX];
    safeCopy(reason, sizeof reason, resetReason ? resetReason : "");
    out.reason = reason;
    if (valid) {
        out.has_record = true;
        out.exc = rtc.exc;
        out.fw = rtc.fw;
        out.has_pc = (rtc.flags & CRASH_HAS_PC) != 0;
        out.has_regs = (rtc.flags & CRASH_HAS_REGS) != 0;
        out.bt_more = (rtc.flags & CRASH_BT_MORE) != 0;
        out.pc = rtc.pc; out.addr = rtc.addr; out.cause = rtc.cause; out.uptime_s = rtc.uptime_s;
        out.core = rtc.core;
        out.arch = rtc.arch == (uint8_t)CrashArch::RiscV ? CrashArch::RiscV : rtc.arch == (uint8_t)CrashArch::Xtensa ? CrashArch::Xtensa : CrashArch::Unknown;
        out.bt_len = rtc.bt_len;
        for (size_t i = 0; i < out.bt_len; i++) out.bt[i] = rtc.bt[i];
    }
    crashRecordClear(rtc);                                  // reported once: the boot after this one sees nothing
    return out;
}

// ================================================================ JSON and the console line
namespace {

struct Out {
    char* p;
    size_t cap, n = 0;
    bool over = false;
    void raw(const char* s) {
        const size_t l = strlen(s);
        if (n + l >= cap) { over = true; return; }
        memcpy(p + n, s, l + 1);
        n += l;
    }
    void hex(uint32_t v) { char b[16]; snprintf(b, sizeof b, "\"0x%08x\"", (unsigned)v); raw(b); }
    void u(uint32_t v) { char b[16]; snprintf(b, sizeof b, "%u", (unsigned)v); raw(b); }
    void str(const std::string& s) { raw("\""); raw(s.c_str()); raw("\""); }   // stored values never need escaping (safeCopy)
    size_t done() {                                         // 0 (and an empty string) when it did not fit
        if (!over) return n;
        p[0] = 0;
        return 0;
    }
};

const char* archName(CrashArch a) { return a == CrashArch::RiscV ? "riscv" : a == CrashArch::Xtensa ? "xtensa" : nullptr; }

} // namespace

size_t crashReportJson(const CrashReport& r, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    Out o{out, cap};
    if (!r.present) { o.raw("null"); return o.done(); }
    const bool rec = r.has_record;
    o.raw("{\"reason\":"); o.str(r.reason);
    o.raw(",\"exc\":"); if (rec && !r.exc.empty()) o.str(r.exc); else o.raw("null");
    o.raw(",\"core\":"); if (rec) o.u(r.core); else o.raw("null");
    o.raw(",\"arch\":"); if (rec && archName(r.arch)) o.str(archName(r.arch)); else o.raw("null");
    o.raw(",\"pc\":"); if (rec && r.has_pc) o.hex(r.pc); else o.raw("null");
    o.raw(",\"addr\":"); if (rec && r.has_regs) o.hex(r.addr); else o.raw("null");
    o.raw(",\"cause\":"); if (rec && r.has_regs) o.u(r.cause); else o.raw("null");
    o.raw(",\"bt\":[");
    for (size_t i = 0; rec && i < r.bt_len; i++) { if (i) o.raw(","); o.hex(r.bt[i]); }
    o.raw(rec && r.bt_more ? "],\"bt_more\":true" : "],\"bt_more\":false");
    o.raw(",\"uptime_s\":"); if (rec) o.u(r.uptime_s); else o.raw("null");
    o.raw(",\"fw\":"); if (rec && !r.fw.empty()) o.str(r.fw); else o.raw("null");
    o.raw("}");
    return o.done();
}

size_t crashReportSummaryJson(const CrashReport& r, char* out, size_t cap) {
    if (!out || cap == 0) return 0;
    Out o{out, cap};
    if (!r.present) { o.raw("null"); return o.done(); }
    o.raw("{\"reason\":"); o.str(r.reason);
    o.raw(",\"exc\":"); if (r.has_record && !r.exc.empty()) o.str(r.exc); else o.raw("null");
    o.raw(",\"pc\":"); if (r.has_record && r.has_pc) o.hex(r.pc); else o.raw("null");
    o.raw("}");
    return o.done();
}

std::string crashReportLine(const CrashReport& r) {
    if (!r.present) return "none";
    std::string s = r.reason.empty() ? std::string("crash") : r.reason;
    if (!r.has_record) return s;
    char b[48];
    if (!r.exc.empty()) s += " exc=" + r.exc;
    snprintf(b, sizeof b, " core=%u", (unsigned)r.core); s += b;
    if (r.has_pc) { snprintf(b, sizeof b, " pc=0x%08x", (unsigned)r.pc); s += b; }
    if (r.has_regs) { snprintf(b, sizeof b, " addr=0x%08x cause=%u", (unsigned)r.addr, (unsigned)r.cause); s += b; }
    for (size_t i = 0; i < r.bt_len; i++) { snprintf(b, sizeof b, "%s0x%08x", i ? "," : " bt=", (unsigned)r.bt[i]); s += b; }
    if (r.bt_more) s += ",...";
    snprintf(b, sizeof b, " uptime=%us", (unsigned)r.uptime_s); s += b;
    if (!r.fw.empty()) s += " fw=" + r.fw;
    return s;
}
