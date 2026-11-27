// The console log ring: the recent console lines of a device, kept in a STATIC buffer so they can be read without a cable (the device_logs
// MCP tool, edc/log_tools.h). Pure logic, host-tested, no Arduino headers.
//
//   LogRing        a byte ring of whole lines, each with a sequence number (1, 2, 3, ... per boot) and the uptime it was logged at.
//                  The oldest lines are evicted WHOLE to make room; a line longer than LOG_LINE_MAX_BYTES is cut and ends in LOG_TRUNC_MARKER.
//                  Text is stored as printable ASCII only (control and non-ASCII bytes become '?', a tab a space), so it is always valid JSON
//                  text once quote and backslash are escaped.
//   SecretScrubber masks the current value of every setting the registry declares `secret` (in the configurations it watches) before a line
//                  is stored: no secret ever enters the ring, whatever a caller printed.
//   ConsoleLog     what the console output goes through: bytes in (any split), lines out (scrubbed) into the ring. Optional lock hooks make
//                  it safe to use from more than one task (the device glue installs a mutex).
#pragma once
#include <cstddef>
#include <cstdint>
#include "edc/config_registry.h"
#include "edc/edc_config.h"

constexpr size_t LOG_RING_BYTES = EDC_LOG_RING_BYTES;
constexpr size_t LOG_LINE_MAX_BYTES = EDC_LOG_LINE_BYTES;   // stored text of one line, marker included
constexpr const char* LOG_TRUNC_MARKER = " [...]";          // the end of a line that was cut
constexpr size_t LOG_ENTRY_HEADER_BYTES = 10;               // seq (4) + ms (4) + length (2) per stored line
constexpr size_t SECRET_SCRUB_MIN_LEN = 4;                  // shorter secret values are not searched for (they would mask ordinary text)
constexpr const char* SECRET_MASK = "***";
constexpr const char* LOG_SCRUB_FAILED_TEXT = "[log line dropped: a secret could not be read to mask it]";

class LogRing {
public:
    // `storage` must outlive the ring (the device uses a static array of LOG_RING_BYTES).
    LogRing(uint8_t* storage, size_t bytes);
    // Stores one line (without its newline). Lines longer than LOG_LINE_MAX_BYTES, or with `cut` set, end in LOG_TRUNC_MARKER. Returns its seq.
    uint32_t append(const char* text, size_t len, uint32_t ms, bool cut = false);
    uint32_t firstSeq() const { return count_ ? firstSeq_ : 0; }       // oldest line still stored; 0 while empty
    uint32_t latestSeq() const { return nextSeq_ - 1; }                // newest line ever stored; 0 while empty
    size_t count() const { return count_; }
    uint32_t evicted() const { return evicted_; }                       // lines dropped to make room since boot
    size_t usedBytes() const { return used_; }
    size_t capacity() const { return cap_; }
    // Copies line `seq` (NUL terminated, cut to cap-1). False when it is not stored (evicted or not yet written).
    bool read(uint32_t seq, char* out, size_t cap, size_t* len, uint32_t* ms) const;
    void clear();

private:
    void put(size_t at, const void* p, size_t n);
    void get(size_t at, void* p, size_t n) const;
    void evictOldest();
    uint8_t* buf_;
    size_t cap_;
    size_t head_ = 0, used_ = 0;                // oldest entry at head_, used_ bytes from there (wrapping)
    size_t count_ = 0;
    uint32_t firstSeq_ = 1, nextSeq_ = 1, evicted_ = 0;
};

class SecretScrubber {
public:
    static constexpr size_t kMaxConfigs = 4;
    explicit SecretScrubber(const ConfigRegistry* registry = nullptr) : reg_(registry) {}
    // Watches a configuration (the device: the boot, console and portal copies). False when all slots are taken.
    bool watch(const CoreConfig* c);
    void unwatchAll() { n_ = 0; }
    // Masks every occurrence of a secret value (>= SECRET_SCRUB_MIN_LEN characters) in line[0..len) with SECRET_MASK, in place. With `cut`
    // (the line was truncated), a tail that is the start of a secret value is masked too. Returns the new length (<= cap, never longer than
    // len + the mask). The line need not be NUL terminated.
    size_t scrub(char* line, size_t len, size_t cap, bool cut) const;

private:
    static size_t failed(char* line, size_t cap);
    const ConfigRegistry& reg() const { return reg_ ? *reg_ : deviceRegistry(); }
    const ConfigRegistry* reg_;
    const CoreConfig* cfg_[kMaxConfigs] = {nullptr, nullptr, nullptr, nullptr};
    size_t n_ = 0;
};

class ConsoleLog {
public:
    ConsoleLog(LogRing& ring, const SecretScrubber* scrubber) : ring_(ring), scrub_(scrubber) {}
    // Console bytes, in any pieces. A line ends at '\n' ('\r' is dropped); empty lines are not stored.
    void write(const char* data, size_t len, uint32_t ms);
    void flush(uint32_t ms);                                      // stores a pending partial line, if any
    // Snapshot of the ring's counters and a copy of one line, both under the lock.
    struct Stats { uint32_t first_seq, latest_seq, evicted; size_t count; };
    Stats stats() const;
    bool read(uint32_t seq, char* out, size_t cap, size_t* len, uint32_t* ms) const;
    void setLock(void (*lock)(void*), void (*unlock)(void*), void* arg) { lock_ = lock; unlock_ = unlock; lockArg_ = arg; }
    LogRing& ring() { return ring_; }

private:
    void commit(uint32_t ms);
    void lock() const { if (lock_) lock_(lockArg_); }
    void unlock() const { if (unlock_) unlock_(lockArg_); }
    LogRing& ring_;
    const SecretScrubber* scrub_;
    char pending_[LOG_LINE_MAX_BYTES + 1];
    size_t pendingLen_ = 0;
    bool pendingCut_ = false;
    void (*lock_)(void*) = nullptr;
    void (*unlock_)(void*) = nullptr;
    void* lockArg_ = nullptr;
};
