// SHA-256 (FIPS 180-4), small and portable: the same code runs on the host tests and on the device, so a hash computed in a native test is
// byte-for-byte what a device computes. No allocation, no Arduino headers. Not for secrets that need constant-time handling (it hashes
// public data such as the non-secret configuration).
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

class Sha256 {
public:
    Sha256() { reset(); }
    void reset();
    void update(const void* data, size_t len);
    void update(const std::string& s) { update(s.data(), s.size()); }
    void finish(uint8_t out[32]);                 // the object must be reset() before it is used again
    void finishHex(char out[65]);                 // lowercase hex, NUL terminated
private:
    void block(const uint8_t* p);
    uint32_t h_[8];
    uint8_t buf_[64];
    size_t used_ = 0;
    uint64_t bytes_ = 0;
};

std::string sha256Hex(const void* data, size_t len);
inline std::string sha256Hex(const std::string& s) { return sha256Hex(s.data(), s.size()); }
