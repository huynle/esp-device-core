#include "edc/log_ring.h"
#include <cstring>
#include <string>

// ================================================================ LogRing
// Entries are stored back to back in the byte ring, oldest at head_: seq (4, little endian) | ms (4) | length (2) | text.

LogRing::LogRing(uint8_t* storage, size_t bytes) : buf_(storage), cap_(bytes) {}

void LogRing::clear() {
    head_ = used_ = count_ = 0;
    firstSeq_ = nextSeq_;
}

void LogRing::put(size_t at, const void* p, size_t n) {
    const uint8_t* s = (const uint8_t*)p;
    at %= cap_;
    const size_t first = n < cap_ - at ? n : cap_ - at;
    memcpy(buf_ + at, s, first);
    if (n > first) memcpy(buf_, s + first, n - first);
}

void LogRing::get(size_t at, void* p, size_t n) const {
    uint8_t* d = (uint8_t*)p;
    at %= cap_;
    const size_t first = n < cap_ - at ? n : cap_ - at;
    memcpy(d, buf_ + at, first);
    if (n > first) memcpy(d + first, buf_, n - first);
}

static uint16_t lenAt(const uint8_t* hdr) { return (uint16_t)(hdr[8] | (hdr[9] << 8)); }

void LogRing::evictOldest() {
    if (!count_) return;
    uint8_t h[LOG_ENTRY_HEADER_BYTES];
    get(head_, h, sizeof h);
    const size_t n = LOG_ENTRY_HEADER_BYTES + lenAt(h);
    head_ = (head_ + n) % cap_;
    used_ -= n;
    count_--;
    firstSeq_++;
    evicted_++;
    if (!count_) head_ = used_ = 0;
}

static char printable(char c) {
    const unsigned char u = (unsigned char)c;
    if (c == '\t') return ' ';
    return u < 0x20 || u >= 0x7F ? '?' : c;
}

uint32_t LogRing::append(const char* text, size_t len, uint32_t ms, bool cut) {
    const uint32_t seq = nextSeq_++;
    if (!count_) firstSeq_ = seq;
    if (!buf_ || cap_ <= LOG_ENTRY_HEADER_BYTES) { firstSeq_ = nextSeq_; evicted_++; return seq; }   // nothing can be stored
    size_t maxText = cap_ - LOG_ENTRY_HEADER_BYTES;
    if (maxText > LOG_LINE_MAX_BYTES) maxText = LOG_LINE_MAX_BYTES;
    const size_t markLen = strlen(LOG_TRUNC_MARKER);
    if (!text) len = 0;
    if (len > maxText) cut = true;
    size_t keep = len, mark = 0;
    if (cut) {
        mark = markLen < maxText ? markLen : maxText;
        keep = len < maxText - mark ? len : maxText - mark;
    }
    const size_t n = keep + mark;
    while (count_ && cap_ - used_ < LOG_ENTRY_HEADER_BYTES + n) evictOldest();

    uint8_t h[LOG_ENTRY_HEADER_BYTES];
    for (int i = 0; i < 4; i++) { h[i] = (uint8_t)(seq >> (8 * i)); h[4 + i] = (uint8_t)(ms >> (8 * i)); }
    h[8] = (uint8_t)(n & 0xFF);
    h[9] = (uint8_t)(n >> 8);
    size_t at = head_ + used_;
    put(at, h, sizeof h);
    at += sizeof h;
    for (size_t i = 0; i < keep; i++) { const char c = printable(text[i]); put(at + i, &c, 1); }
    put(at + keep, LOG_TRUNC_MARKER, mark);
    used_ += LOG_ENTRY_HEADER_BYTES + n;
    count_++;
    return seq;
}

bool LogRing::read(uint32_t seq, char* out, size_t cap, size_t* len, uint32_t* ms) const {
    if (!count_ || seq < firstSeq_ || seq >= firstSeq_ + count_ || !out || cap == 0) return false;
    size_t at = head_;
    uint8_t h[LOG_ENTRY_HEADER_BYTES];
    for (uint32_t q = firstSeq_; q < seq; q++) {
        get(at, h, sizeof h);
        at += LOG_ENTRY_HEADER_BYTES + lenAt(h);
    }
    get(at, h, sizeof h);
    size_t n = lenAt(h);
    if (n > cap - 1) n = cap - 1;
    get(at + LOG_ENTRY_HEADER_BYTES, out, n);
    out[n] = 0;
    if (len) *len = n;
    if (ms) *ms = (uint32_t)h[4] | ((uint32_t)h[5] << 8) | ((uint32_t)h[6] << 16) | ((uint32_t)h[7] << 24);
    return true;
}

// ================================================================ SecretScrubber
bool SecretScrubber::watch(const CoreConfig* c) {
    if (!c || n_ >= kMaxConfigs) return false;
    cfg_[n_++] = c;
    return true;
}

namespace {
size_t maskAll(char* line, size_t len, const std::string& v) {
    const size_t vl = v.size(), ml = strlen(SECRET_MASK);      // vl >= SECRET_SCRUB_MIN_LEN > ml: the line only shrinks
    size_t i = 0;
    while (i + vl <= len) {
        if (memcmp(line + i, v.data(), vl) != 0) { i++; continue; }
        memcpy(line + i, SECRET_MASK, ml);
        memmove(line + i + ml, line + i + vl, len - i - vl);
        len -= vl - ml;
        i += ml;
    }
    return len;
}
// The line was cut: a tail that is the start of the secret is replaced by the mask (or dropped when the mask does not fit).
size_t maskTail(char* line, size_t len, size_t cap, const std::string& v) {
    const size_t ml = strlen(SECRET_MASK);
    for (size_t k = v.size() - 1 < len ? v.size() - 1 : len; k >= 1; k--) {
        if (memcmp(line + len - k, v.data(), k) != 0) continue;
        len -= k;
        if (len + ml <= cap) { memcpy(line + len, SECRET_MASK, ml); len += ml; }
        return len;
    }
    return len;
}
} // namespace

size_t SecretScrubber::scrub(char* line, size_t len, size_t cap, bool cut) const {
    if (!line || len == 0) return len;
    for (size_t c = 0; c < n_; c++) {
        for (const SettingDef& d : reg().all()) {
            if (!d.secret || (!d.ref && !d.get)) continue;
            const std::string* v = nullptr;
            std::string copy;
            if (d.ref) v = d.ref(*cfg_[c]);                         // no allocation: the core secrets, and products that declare ref
            else {
                try { copy = d.get(*cfg_[c]); } catch (...) { return failed(line, cap); }
                v = &copy;
            }
            if (!v || v->size() < SECRET_SCRUB_MIN_LEN) continue;
            len = maskAll(line, len, *v);
            if (cut) len = maskTail(line, len, cap, *v);
        }
    }
    return len;
}

size_t SecretScrubber::failed(char* line, size_t cap) {
    // the value could not be read (out of memory): it is not known what to mask, so the line is not kept at all
    const size_t n = strlen(LOG_SCRUB_FAILED_TEXT) < cap ? strlen(LOG_SCRUB_FAILED_TEXT) : cap;
    memcpy(line, LOG_SCRUB_FAILED_TEXT, n);
    return n;
}

// ================================================================ ConsoleLog
void ConsoleLog::write(const char* data, size_t len, uint32_t ms) {
    if (!data) return;
    lock();
    for (size_t i = 0; i < len; i++) {
        const char c = data[i];
        if (c == '\r') continue;
        if (c == '\n') { commit(ms); continue; }
        if (pendingLen_ < LOG_LINE_MAX_BYTES) pending_[pendingLen_++] = c;
        else pendingCut_ = true;
    }
    unlock();
}

void ConsoleLog::flush(uint32_t ms) {
    lock();
    commit(ms);
    unlock();
}

void ConsoleLog::commit(uint32_t ms) {
    if (pendingLen_ == 0 && !pendingCut_) return;                  // empty lines are not stored
    size_t n = pendingLen_;
    const size_t room = LOG_LINE_MAX_BYTES - strlen(LOG_TRUNC_MARKER);
    if (pendingCut_ && n > room) n = room;                          // cut HERE, before scrubbing, so the ring never cuts a secret open
    if (scrub_) n = scrub_->scrub(pending_, n, room, pendingCut_);
    ring_.append(pending_, n, ms, pendingCut_);
    pendingLen_ = 0;
    pendingCut_ = false;
}

ConsoleLog::Stats ConsoleLog::stats() const {
    lock();
    const Stats s{ring_.firstSeq(), ring_.latestSeq(), ring_.evicted(), ring_.count()};
    unlock();
    return s;
}

bool ConsoleLog::read(uint32_t seq, char* out, size_t cap, size_t* len, uint32_t* ms) const {
    lock();
    const bool ok = ring_.read(seq, out, cap, len, ms);
    unlock();
    return ok;
}
