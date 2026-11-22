#include "edc/base64.h"

namespace {
const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

int decodeChar(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}
} // namespace

std::string base64Encode(const uint8_t* data, size_t len) {
    std::string out;
    base64Append(out, data, len);
    return out;
}

void base64Append(std::string& out, const uint8_t* data, size_t len) {
    out.reserve(out.size() + (len + 2) / 3 * 4);
    size_t i = 0;
    for (; i + 2 < len; i += 3) {
        uint32_t v = (uint32_t)data[i] << 16 | (uint32_t)data[i + 1] << 8 | data[i + 2];
        out += ALPHABET[v >> 18];
        out += ALPHABET[(v >> 12) & 63];
        out += ALPHABET[(v >> 6) & 63];
        out += ALPHABET[v & 63];
    }
    if (i + 1 == len) {
        uint32_t v = (uint32_t)data[i] << 16;
        out += ALPHABET[v >> 18];
        out += ALPHABET[(v >> 12) & 63];
        out += "==";
    } else if (i + 2 == len) {
        uint32_t v = (uint32_t)data[i] << 16 | (uint32_t)data[i + 1] << 8;
        out += ALPHABET[v >> 18];
        out += ALPHABET[(v >> 12) & 63];
        out += ALPHABET[(v >> 6) & 63];
        out += '=';
    }
}

size_t base64DecodedSize(const char* s, size_t len) {
    if (len % 4 != 0) return (size_t)-1;
    if (len == 0) return 0;
    size_t pad = 0;
    if (s[len - 1] == '=') pad++;
    if (len >= 2 && s[len - 2] == '=') pad++;
    return len / 4 * 3 - pad;
}

bool base64Decode(const char* s, size_t len, std::string& out) {
    out.clear();
    size_t n = base64DecodedSize(s, len);
    if (n == (size_t)-1) return false;
    out.reserve(n);
    for (size_t i = 0; i < len; i += 4) {
        bool last = i + 4 == len;
        int v[4];
        int pad = 0;
        for (int k = 0; k < 4; k++) {
            char c = s[i + k];
            if (c == '=') {
                if (!last || k < 2) return false;          // padding only as the last 1-2 chars
                v[k] = 0;
                pad++;
            } else {
                if (pad) return false;                     // data after padding
                v[k] = decodeChar(c);
                if (v[k] < 0) return false;
            }
        }
        uint32_t w = (uint32_t)v[0] << 18 | (uint32_t)v[1] << 12 | (uint32_t)v[2] << 6 | (uint32_t)v[3];
        out += (char)(w >> 16);
        if (pad < 2) out += (char)((w >> 8) & 0xFF);
        if (pad < 1) out += (char)(w & 0xFF);
    }
    return true;
}
