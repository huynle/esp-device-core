// Memory-budget test harness: a tracking allocator and a collector for tunnel response frames. A device has ~96 KB of fragmented heap, and the
// host has no such limit, so a response path that builds a whole large body (or grows a std::string by doubling) is invisible to ordinary host tests.
// With this header a test suite (its own executable) replaces the global operator new/delete, counts every allocation, and measures the largest
// single allocation and the peak of extra live bytes while a request is handled; it can also fail the Nth allocation to prove that an out-of-memory
// never escapes. Test code only: never include it from firmware.
//
// Use:  #define EDC_MEM_TRACKER_REPLACE_NEW   (once, in the one translation unit of the suite)
//       #include "edc/testing/memory_budget.h"
#pragma once
#include <ArduinoJson.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include "edc/base64.h"

// ================================================================ tracking allocator
namespace mem {
inline bool paused = false;            // allocations made while paused (the test harness itself) are neither counted nor failed
inline size_t live = 0, peak = 0, maxSingle = 0, count = 0;
inline long failAt = -1;               // fail the Nth tracked allocation (1-based); -1 = never
inline bool failFromThere = false;     // keep failing every tracked allocation after the first failure
inline bool failed = false;

struct Pause {
    bool prev;
    Pause() : prev(paused) { paused = true; }
    ~Pause() { paused = prev; }
};
struct alignas(16) Hdr { size_t size; size_t tracked; };

inline void* alloc(size_t n) {
    const bool tr = !paused;
    if (tr) {
        count++;
        if (failAt >= 0 && ((long)count == failAt || (failFromThere && failed))) {
            failed = true;
            throw std::bad_alloc();
        }
    }
    Hdr* h = (Hdr*)malloc(n + sizeof(Hdr));
    if (!h) throw std::bad_alloc();
    h->size = n;
    h->tracked = tr ? 1 : 0;
    if (tr) {
        live += n;
        if (live > peak) peak = live;
        if (n > maxSingle) maxSingle = n;
    }
    return h + 1;
}
inline void release(void* p) {
    if (!p) return;
    Hdr* h = (Hdr*)p - 1;
    if (h->tracked) live -= h->size;
    free(h);
}
inline void resetWindow() { peak = live; maxSingle = 0; count = 0; failed = false; }
} // namespace mem


#ifdef EDC_MEM_TRACKER_REPLACE_NEW
void* operator new(size_t n) { return mem::alloc(n); }
void* operator new[](size_t n) { return mem::alloc(n); }
void operator delete(void* p) noexcept { mem::release(p); }
void operator delete[](void* p) noexcept { mem::release(p); }
void operator delete(void* p, size_t) noexcept { mem::release(p); }
void operator delete[](void* p, size_t) noexcept { mem::release(p); }

#endif

// ---- reassembles a tunnel response (head / data* / end frames) and checks the frame order; its own allocations are not counted
struct Collector {
    std::string body;               // decoded response body (reassembled)
    int status = 0;
    int dataFrames = 0;
    size_t maxFrame = 0;
    bool ended = false, endedWithError = false, sawHead = false;
    bool orderOk = true;
    void reset() {
        mem::Pause p;
        body.clear();
        body.reserve(64 * 1024);
        status = 0; dataFrames = 0; maxFrame = 0; ended = sawHead = endedWithError = false; orderOk = true;
    }
    void onFrame(const std::string& f) {
        mem::Pause p;
        if (f.size() > maxFrame) maxFrame = f.size();
        JsonDocument d;
        if (deserializeJson(d, f)) { orderOk = false; return; }
        const char* t = d["t"] | "";
        if (!strcmp(t, "head")) {
            if (sawHead || ended) orderOk = false;
            sawHead = true;
            status = d["s"] | 0;
        } else if (!strcmp(t, "data")) {
            if (!sawHead || ended) orderOk = false;
            dataFrames++;
            std::string chunk;
            const char* b = d["d"] | "";
            if (!base64Decode(b, strlen(b), chunk)) orderOk = false;
            body += chunk;
        } else if (!strcmp(t, "end")) {
            if (!sawHead || ended) orderOk = false;
            ended = true;
            endedWithError = d["e"].is<const char*>();
        } else {
            orderOk = false;
        }
    }
};
