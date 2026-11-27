// The crash record on the device: RTC no-init memory, the panic hook and the boot-time read (the logic is edc/crash_record.h, host-tested).
//
// The hook is Arduino-ESP32 3.x's set_arduino_panic_handler(): the core calls it from inside the ESP-IDF panic handler (every CPU exception,
// abort(), assert, stack overflow, and the task / interrupt watchdogs, which this runtime configures to panic) with the exception text, the
// PC and a backtrace. The core only reaches it when the firmware is linked with -Wl,--wrap=esp_panic_handler (a product build flag, see
// docs/integration.md); without it nothing is written and the next boot still reports the crash from the reset reason. A shutdown handler
// (esp_register_shutdown_handler) is NOT used: ESP-IDF does not run shutdown handlers on a panic, only on esp_restart().
// Whether the flag is set cannot be detected at run time without breaking the link of a firmware that lacks it (any reference to
// __wrap_esp_panic_handler keeps the core's wrapper, which needs __real_esp_panic_handler), so it is checked by reading the build instead:
// test_glue_lints pins it in the example, and the firmware ELF of a product can be checked with `nm firmware.elf | grep __wrap_esp_panic_handler`
// (present only when the flag is active: without it the wrapper is garbage-collected).
// ESP targets only.
#include "edc/esp/esp_glue.h"
#if defined(ARDUINO)
#include <esp_attr.h>
#include <esp_timer.h>
#include "esp32-hal.h"

namespace {
RTC_NOINIT_ATTR CrashRecord gRtcCrash;      // survives every reset that keeps power; garbage after power-on (magic + CRC reject it)
CrashReport gLast;
const char* gFw = "";

void panicHook(arduino_panic_info_t* info, void*) {
    // runs inside the panic handler: no allocation, no locks, no logging
    CrashCapture c;
    c.exc = info->reason;
    c.pc = (uint32_t)(uintptr_t)info->pc;
    c.has_pc = info->pc != nullptr;
    c.core = (uint8_t)info->core;
    const unsigned int* bt = info->backtrace;
    size_t n = info->backtrace_len;
#if CONFIG_IDF_TARGET_ARCH_RISCV
    c.arch = CrashArch::RiscV;
    uint32_t mcause = 0, mtval = 0;
    __asm__ __volatile__("csrr %0, mcause" : "=r"(mcause));
    __asm__ __volatile__("csrr %0, mtval" : "=r"(mtval));
    c.cause = mcause; c.addr = mtval; c.has_regs = true;
    if (n) { bt++; n--; }                   // the core puts the SP first on RISC-V; the rest is a scan of the stack for code addresses
#elif CONFIG_IDF_TARGET_ARCH_XTENSA
    c.arch = CrashArch::Xtensa;
    uint32_t exccause = 0, excvaddr = 0;
    __asm__ __volatile__("rsr.exccause %0" : "=a"(exccause));
    __asm__ __volatile__("rsr.excvaddr %0" : "=a"(excvaddr));
    c.cause = exccause; c.addr = excvaddr; c.has_regs = true;
#endif
    c.bt = (const uint32_t*)bt;
    c.bt_len = n;
    c.bt_more = info->backtrace_continues || info->backtrace_corrupt;
    c.uptime_s = (uint32_t)(esp_timer_get_time() / 1000000);
    c.fw = gFw;
    crashRecordWrite(gRtcCrash, c);
}
} // namespace

void edcCrashBegin(const char* fwVersion) {
    gLast = crashReportFromBoot(gRtcCrash, edcResetReasonName());   // read once, cleared: the next boot reports nothing again
    gFw = fwVersion ? fwVersion : "";
    set_arduino_panic_handler(panicHook, nullptr);
}

const CrashReport& edcLastCrash() { return gLast; }
#endif
