// The crash record: what the previous boot died of, kept across the reset in RTC memory that the startup code does not clear
// (RTC_NOINIT_ATTR on the device; a plain struct in the host tests). Pure logic, host-tested, no Arduino headers.
//
// Lifetime: the panic hook (device glue, edc/esp/crash_glue.cpp) writes it just before the chip resets. The next boot reads it ONCE at startup
// (crashReportFromBoot), clears it, and reports it for the whole of that boot: in PlatformInfo::last_crash, on the console `status`, in the
// retained MQTT status (last_crash, a summary) and as a console line (so device_logs has it). The boot after that reports nothing again.
// It survives every reset that keeps power (panic, watchdog, software restart, the reset button); a power loss erases it.
// A watchdog or panic reset with no valid record (the hook could not run) is still reported, from the reset reason, with no registers.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

constexpr uint32_t CRASH_MAGIC = 0xEDCC4A5Fu;
constexpr uint16_t CRASH_VERSION = 1;
constexpr size_t CRASH_BT_MAX = 8;          // backtrace PCs kept (best effort)
constexpr size_t CRASH_EXC_MAX = 32;        // exception text, NUL included ("LoadProhibited", "Task watchdog got triggered", ...)
constexpr size_t CRASH_FW_MAX = 24;         // firmware version of the image that crashed, NUL included
constexpr size_t CRASH_REASON_MAX = 20;     // reset reason name, as reported (edcResetReasonName)

enum class CrashArch : uint8_t { Unknown = 0, RiscV = 1, Xtensa = 2 };

// The layout in RTC memory. Plain data; `crc` is a CRC-32 over every byte after it.
struct CrashRecord {
    uint32_t magic;
    uint16_t version;
    uint16_t size;                 // sizeof(CrashRecord): a firmware with another layout never misreads it
    uint32_t crc;
    uint32_t pc;                   // faulting PC (Xtensa: EPC1; RISC-V: MEPC)
    uint32_t addr;                 // faulting address (Xtensa: EXCVADDR; RISC-V: MTVAL)
    uint32_t cause;                // Xtensa: EXCCAUSE; RISC-V: MCAUSE
    uint32_t uptime_s;
    uint32_t bt[CRASH_BT_MAX];
    uint8_t core, arch, bt_len, flags;
    char exc[CRASH_EXC_MAX];
    char fw[CRASH_FW_MAX];
};
constexpr uint8_t CRASH_HAS_PC = 1, CRASH_HAS_REGS = 2, CRASH_BT_MORE = 4;

// What the panic hook knows. Strings may be null; they are stored cut and as printable ASCII without quotes or backslashes.
struct CrashCapture {
    const char* exc = nullptr;
    uint32_t pc = 0;
    bool has_pc = false;
    uint32_t addr = 0, cause = 0;
    bool has_regs = false;         // addr and cause were read
    uint8_t core = 0;
    CrashArch arch = CrashArch::Unknown;
    const uint32_t* bt = nullptr;  // PCs, innermost first
    size_t bt_len = 0;
    bool bt_more = false;          // the stack went on past what was captured
    uint32_t uptime_s = 0;
    const char* fw = nullptr;
};

// Fills `r` from `c` and seals it (magic, version, size, CRC). No allocation: safe in the panic handler.
void crashRecordWrite(CrashRecord& r, const CrashCapture& c);
uint32_t crashRecordCrc(const CrashRecord& r);
bool crashRecordValid(const CrashRecord& r);
void crashRecordClear(CrashRecord& r);

// True for the reset reasons that mean the firmware died: "panic", "task-watchdog", "interrupt-watchdog", "other-watchdog".
bool crashResetIsCrash(const char* resetReason);

struct CrashReport {
    bool present = false;          // false: the previous boot did not crash (last_crash is null)
    std::string reason;            // reset reason name of this boot, e.g. "panic", "task-watchdog"
    bool has_record = false;       // the hook ran: the fields below are set
    std::string exc, fw;
    bool has_pc = false, has_regs = false, bt_more = false;
    uint32_t pc = 0, addr = 0, cause = 0, uptime_s = 0;
    uint8_t core = 0;
    CrashArch arch = CrashArch::Unknown;
    uint32_t bt[CRASH_BT_MAX] = {0};
    size_t bt_len = 0;
};

// Boot: reads the record (if valid) together with this boot's reset reason, and CLEARS the record so it is reported only once.
CrashReport crashReportFromBoot(CrashRecord& rtc, const char* resetReason);

// Full JSON (PlatformInfo::last_crash, a device-info tool). "null" when nothing to report. Every key is always present:
//   {"reason":"panic","exc":"LoadProhibited","core":0,"arch":"riscv","pc":"0x42001234","addr":"0x00000000","cause":5,
//    "bt":["0x42001234","0x42005678"],"bt_more":false,"uptime_s":1234,"fw":"0.4.0"}
// arch says how to read pc/addr/cause ("riscv": MEPC/MTVAL/MCAUSE, "xtensa": EPC1/EXCVADDR/EXCCAUSE).
// Unknown values are null (no record: everything but reason; no registers: addr and cause). Returns the length, 0 if it does not fit.
constexpr size_t CRASH_JSON_MAX_BYTES = 352;
size_t crashReportJson(const CrashReport& r, char* out, size_t cap);
// Summary for the retained MQTT status: {"reason":"panic","exc":"LoadProhibited","pc":"0x42001234"} (exc, pc null when unknown), or "null".
constexpr size_t CRASH_SUMMARY_MAX_BYTES = 96;
size_t crashReportSummaryJson(const CrashReport& r, char* out, size_t cap);
// One console line: "none", or "panic exc=LoadProhibited core=0 pc=0x42001234 addr=0x00000000 cause=5 bt=0x42001234,0x42005678 uptime=1234s fw=0.4.0".
std::string crashReportLine(const CrashReport& r);
