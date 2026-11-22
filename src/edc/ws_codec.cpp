#include "edc/ws_codec.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include "edc/base64.h"

namespace ws {

// ---------------------------------------------------------------- SHA-1 (RFC 3174)
namespace {
inline uint32_t rol(uint32_t v, int b) { return (v << b) | (v >> (32 - b)); }
}

std::string sha1(const std::string& data) {
    uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::string msg = data;
    uint64_t bits = (uint64_t)data.size() * 8;
    msg.push_back((char)0x80);
    while (msg.size() % 64 != 56) msg.push_back(0);
    for (int i = 7; i >= 0; i--) msg.push_back((char)((bits >> (i * 8)) & 0xFF));
    for (size_t off = 0; off < msg.size(); off += 64) {
        uint32_t w[80];
        for (int i = 0; i < 16; i++)
            w[i] = ((uint32_t)(uint8_t)msg[off + i * 4] << 24) | ((uint32_t)(uint8_t)msg[off + i * 4 + 1] << 16) |
                   ((uint32_t)(uint8_t)msg[off + i * 4 + 2] << 8) | (uint32_t)(uint8_t)msg[off + i * 4 + 3];
        for (int i = 16; i < 80; i++) w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; i++) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6; }
            uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rol(b, 30); b = a; a = t;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    std::string out;
    for (int i = 0; i < 5; i++)
        for (int j = 3; j >= 0; j--) out.push_back((char)((h[i] >> (j * 8)) & 0xFF));
    return out;
}

std::string acceptKey(const std::string& clientKey) {
    std::string d = sha1(clientKey + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11");
    return base64Encode((const uint8_t*)d.data(), d.size());
}

// ---------------------------------------------------------------- handshake
std::string buildHandshake(const std::string& host, uint16_t port, const std::string& path, const std::string& key,
                           const std::string& subprotocol, const std::string& extraHeaderLines) {
    std::string h = "GET " + path + " HTTP/1.1\r\nHost: " + host;
    if (port != 443) h += ":" + std::to_string(port);
    h += "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: " + key + "\r\nSec-WebSocket-Version: 13\r\n";
    if (!subprotocol.empty()) h += "Sec-WebSocket-Protocol: " + subprotocol + "\r\n";
    h += extraHeaderLines;
    h += "\r\n";
    return h;
}

namespace {
std::string lower(std::string s) {
    for (auto& c : s) c = (char)tolower((unsigned char)c);
    return s;
}
std::string trim(const std::string& s) {
    size_t a = 0, b = s.size();
    while (a < b && isspace((unsigned char)s[a])) a++;
    while (b > a && isspace((unsigned char)s[b - 1])) b--;
    return s.substr(a, b - a);
}
}

HandshakeResult parseHandshakeResponse(const std::string& buf, const std::string& key, const std::string& subprotocol,
                                       size_t* consumed, int* httpStatus) {
    size_t end = buf.find("\r\n\r\n");
    if (end == std::string::npos) return buf.size() > 8192 ? HandshakeResult::Failed : HandshakeResult::NeedMore;
    if (consumed) *consumed = end + 4;
    std::string head = buf.substr(0, end);
    size_t eol = head.find("\r\n");
    std::string status = head.substr(0, eol);
    int code = 0;
    if (status.compare(0, 5, "HTTP/") == 0) {
        size_t sp = status.find(' ');
        if (sp != std::string::npos) code = atoi(status.c_str() + sp + 1);
    }
    if (httpStatus && code) *httpStatus = code;
    if (code != 101) return HandshakeResult::Failed;

    std::string upgrade, connection, accept, proto;
    bool haveProto = false;
    size_t pos = eol == std::string::npos ? head.size() : eol + 2;
    while (pos < head.size()) {
        size_t e = head.find("\r\n", pos);
        if (e == std::string::npos) e = head.size();
        std::string line = head.substr(pos, e - pos);
        pos = e + 2;
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        std::string name = lower(trim(line.substr(0, colon)));
        std::string val = trim(line.substr(colon + 1));
        if (name == "upgrade") upgrade = lower(val);
        else if (name == "connection") connection = lower(val);
        else if (name == "sec-websocket-accept") accept = val;
        else if (name == "sec-websocket-protocol") { proto = val; haveProto = true; }
    }
    if (upgrade != "websocket") return HandshakeResult::Failed;
    if (connection.find("upgrade") == std::string::npos) return HandshakeResult::Failed;
    if (accept != acceptKey(key)) return HandshakeResult::Failed;
    if (haveProto && !subprotocol.empty() && proto != subprotocol) return HandshakeResult::Failed;
    return HandshakeResult::Ok;
}

// ---------------------------------------------------------------- encoding
size_t encodeFrameHeader(uint8_t opcode, size_t len, const uint8_t maskKey[4], uint8_t* out) {
    size_t n = 0;
    out[n++] = (uint8_t)(0x80 | (opcode & 0x0F));
    if (len < 126) out[n++] = (uint8_t)(0x80 | len);
    else if (len <= 0xFFFF) { out[n++] = 0x80 | 126; out[n++] = (uint8_t)(len >> 8); out[n++] = (uint8_t)(len & 0xFF); }
    else {
        out[n++] = 0x80 | 127;
        for (int i = 7; i >= 0; i--) out[n++] = (uint8_t)(((uint64_t)len >> (i * 8)) & 0xFF);
    }
    for (int i = 0; i < 4; i++) out[n++] = maskKey[i];
    return n;
}

std::string encodeFrame(uint8_t opcode, const uint8_t* payload, size_t len, const uint8_t maskKey[4]) {
    std::string f;
    f.reserve(len + 14);
    uint8_t head[14];
    f.append((const char*)head, encodeFrameHeader(opcode, len, maskKey, head));
    for (size_t i = 0; i < len; i++) f.push_back((char)(payload[i] ^ maskKey[i % 4]));
    return f;
}

std::string encodeClose(uint16_t code, const uint8_t maskKey[4]) {
    uint8_t p[2] = {(uint8_t)(code >> 8), (uint8_t)(code & 0xFF)};
    return encodeFrame(OP_CLOSE, p, 2, maskKey);
}

// ---------------------------------------------------------------- decoder
void Decoder::error(uint16_t code) {
    Event e;
    e.type = Event::Type::Error;
    e.closeCode = code;
    events_.push_back(e);
    failed_ = true;
    buf_.clear();
    msg_.clear();
}

void Decoder::feed(const uint8_t* data, size_t len) {
    if (failed_) return;
    buf_.append((const char*)data, len);
    parse();
}

bool Decoder::next(Event& out) {
    if (events_.empty()) return false;
    out = std::move(events_.front());
    events_.pop_front();
    return true;
}

void Decoder::parse() {
    while (!failed_) {
        if (buf_.size() < 2) return;
        const uint8_t b0 = (uint8_t)buf_[0], b1 = (uint8_t)buf_[1];
        const bool fin = b0 & 0x80;
        const uint8_t op = b0 & 0x0F;
        if (b0 & 0x70) return error(CLOSE_PROTOCOL);          // RSV bits: no extensions negotiated
        if (b1 & 0x80) return error(CLOSE_PROTOCOL);          // servers must not mask
        const bool control = op >= 0x8;
        uint64_t plen = b1 & 0x7F;
        size_t hdr = 2;
        if (control && (plen > 125 || !fin)) return error(CLOSE_PROTOCOL);
        if (plen == 126) {
            if (buf_.size() < 4) return;
            plen = ((uint64_t)(uint8_t)buf_[2] << 8) | (uint8_t)buf_[3];
            hdr = 4;
        } else if (plen == 127) {
            if (buf_.size() < 10) return;
            plen = 0;
            for (int i = 0; i < 8; i++) plen = (plen << 8) | (uint8_t)buf_[2 + i];
            hdr = 10;
        }
        if (!control && (plen > maxMessage_ || msg_.size() + plen > maxMessage_)) return error(CLOSE_TOO_BIG);
        if (buf_.size() < hdr + plen) return;
        std::string payload = buf_.substr(hdr, (size_t)plen);
        buf_.erase(0, hdr + (size_t)plen);

        Event e;
        if (op == OP_CONT || op == OP_TEXT || op == OP_BIN) {
            if (op == OP_CONT) {
                if (!inMessage_) return error(CLOSE_PROTOCOL);
            } else {
                if (inMessage_) return error(CLOSE_PROTOCOL);
                msgOp_ = op;
                msg_.clear();
                inMessage_ = true;
            }
            msg_ += payload;
            if (fin) {
                e.type = msgOp_ == OP_TEXT ? Event::Type::Text : Event::Type::Binary;
                e.data = std::move(msg_);
                msg_.clear();
                inMessage_ = false;
                events_.push_back(std::move(e));
            }
        } else if (op == OP_PING || op == OP_PONG) {
            e.type = op == OP_PING ? Event::Type::Ping : Event::Type::Pong;
            e.data = std::move(payload);
            events_.push_back(std::move(e));
        } else if (op == OP_CLOSE) {
            if (payload.size() == 1) return error(CLOSE_PROTOCOL);
            e.type = Event::Type::Close;
            if (payload.size() >= 2) {
                e.closeCode = (uint16_t)(((uint8_t)payload[0] << 8) | (uint8_t)payload[1]);
                e.data = payload.substr(2);
            } else {
                e.closeCode = CLOSE_NONE;
            }
            events_.push_back(std::move(e));
        } else {
            return error(CLOSE_PROTOCOL);                      // reserved opcodes
        }
    }
}

// ---------------------------------------------------------------- reconnect policy
void ReconnectPolicy::onConnected() {
    if (stopped_) return;
    backoffMs_ = 1000;
}

void ReconnectPolicy::onDisconnected(uint64_t nowMs, uint16_t closeCode, int httpStatus) {
    if (stopped_) return;
    if (closeCode == CLOSE_REVOKED) { stopped_ = true; return; }
    uint32_t base;
    if (closeCode == CLOSE_REPLACED) base = 30000;
    else if (httpStatus == 401 || httpStatus == 403) base = 300000;
    else { base = backoffMs_; backoffMs_ = std::min<uint32_t>(backoffMs_ * 2, 60000); }
    uint32_t jitter = (uint32_t)((uint64_t)(base / 4) * rng_() / 0xFFFFFFFFull);
    lastDelayMs_ = base + jitter;
    nextAtMs_ = nowMs + lastDelayMs_;
}

} // namespace ws
