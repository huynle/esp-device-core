#include "edc/console_out.h"

size_t consoleWriteAll(IConsoleSink& sink, const char* data, size_t len) {
    if (!data || len == 0) return 0;
    const uint8_t* p = (const uint8_t*)data;
    if (!sink.connected()) {                       // nobody is listening: the driver replaces old data itself, never block
        sink.write(p, len);
        return len;
    }
    size_t done = 0;
    uint64_t lastProgress = sink.nowMs();
    while (done < len) {
        size_t room = sink.space();
        size_t n = len - done;
        if (n > CONSOLE_CHUNK_BYTES) n = CONSOLE_CHUNK_BYTES;
        if (n > room) n = room;
        if (n > 0) {
            size_t w = sink.write(p + done, n);
            if (w > 0) { done += w; lastProgress = sink.nowMs(); continue; }
        }
        if (sink.nowMs() - lastProgress >= CONSOLE_STALL_MS) break;   // attached but not reading: do not hold up the main loop
        sink.wait();
    }
    return done;
}
