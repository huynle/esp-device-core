// Console output through a small TX ring (USB-CDC on the ESP32-C3 has 256 bytes). The old code printed long strings with a TX
// timeout of 0, which drops everything that does not fit the ring at that instant (`show` stopped after ~250 characters).
// consoleWriteAll writes in small chunks and waits for space, bounded when the terminal is attached but not reading.
// Pure logic, no Arduino headers; the Arduino side implements IConsoleSink on top of Serial.
#pragma once
#include <cstddef>
#include <cstdint>

constexpr size_t CDC_TX_RING_BYTES = 256;     // HWCDC default TX ring (Arduino-ESP32 3.x)
constexpr size_t CONSOLE_CHUNK_BYTES = 64;    // never ask for more than a quarter of the ring at once
constexpr uint32_t CONSOLE_STALL_MS = 50;     // give up after this long WITHOUT progress (host attached but not reading)

class IConsoleSink {
public:
    virtual ~IConsoleSink() = default;
    virtual size_t space() = 0;                          // free bytes in the TX ring right now
    virtual size_t write(const uint8_t* p, size_t n) = 0;// writes at most `n`, returns how many were taken
    virtual void wait() = 0;                             // yield ~1 ms (feeds the watchdog) so the host can drain the ring
    virtual uint64_t nowMs() = 0;
    virtual bool connected() = 0;                        // a terminal is attached; if not the driver never blocks and drops by itself
};

// Returns the number of bytes handed over (== len unless a stalled terminal made it give up).
size_t consoleWriteAll(IConsoleSink& sink, const char* data, size_t len);
