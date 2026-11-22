// Smallest free heap / largest free block seen since boot, for the day-long measurement of the heap headroom .
// ESP.getMinFreeHeap() already tracks the minimum of TOTAL free; the largest contiguous block (what actually decides whether a TLS
// session or an MCP reply can be allocated) has no such watermark in the platform, so the loop samples it. No Arduino headers.
#pragma once
#include <cstdint>

class HeapWatch {
public:
    void sample(uint32_t freeHeap, uint32_t largestBlock) {
        if (!has_ || freeHeap < minFree_) minFree_ = freeHeap;
        if (!has_ || largestBlock < minBlock_) minBlock_ = largestBlock;
        has_ = true;
    }
    bool hasSample() const { return has_; }
    uint32_t minFree() const { return has_ ? minFree_ : 0; }
    uint32_t minLargestBlock() const { return has_ ? minBlock_ : 0; }
private:
    bool has_ = false;
    uint32_t minFree_ = 0, minBlock_ = 0;
};
