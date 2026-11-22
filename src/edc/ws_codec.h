// Minimal RFC 6455 client codec + reconnect policy for the gateway tunnel. Pure logic, no Arduino
// headers. Exists because the stock Arduino WebSocket libraries swallow the close code, which the
// tunnel protocol needs (4003 = token revoked: stop; 4001 = replaced: back off longer).
#pragma once
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <string>

namespace ws {

constexpr uint8_t OP_CONT = 0x0, OP_TEXT = 0x1, OP_BIN = 0x2, OP_CLOSE = 0x8, OP_PING = 0x9, OP_PONG = 0xA;
constexpr uint16_t CLOSE_NORMAL = 1000, CLOSE_PROTOCOL = 1002, CLOSE_TOO_BIG = 1009;
constexpr uint16_t CLOSE_REPLACED = 4001, CLOSE_REVOKED = 4003;
constexpr uint16_t CLOSE_NONE = 1005;     // close frame without a status code

std::string sha1(const std::string& data);                       // 20 raw bytes
std::string acceptKey(const std::string& clientKey);             // base64(sha1(key + GUID))

// Client handshake request. `extraHeaderLines` are complete "Name: value\r\n" lines (e.g. Authorization).
std::string buildHandshake(const std::string& host, uint16_t port, const std::string& path, const std::string& key,
                           const std::string& subprotocol, const std::string& extraHeaderLines);

enum class HandshakeResult { NeedMore, Ok, Failed };
// `consumed` = bytes of `buf` belonging to the HTTP response head (frames may follow). `httpStatus` is
// set whenever a status line was seen.
HandshakeResult parseHandshakeResponse(const std::string& buf, const std::string& key, const std::string& subprotocol,
                                       size_t* consumed, int* httpStatus);

// Client->server frames are always masked.
std::string encodeFrame(uint8_t opcode, const uint8_t* payload, size_t len, const uint8_t maskKey[4]);
std::string encodeClose(uint16_t code, const uint8_t maskKey[4]);

// Allocation-free variant for big payloads: header and masked payload are handed to `write(const uint8_t*, size_t)` in
// small pieces (<= 512 bytes of payload each), so the caller never needs a second whole-frame copy.
size_t encodeFrameHeader(uint8_t opcode, size_t len, const uint8_t maskKey[4], uint8_t out[14]);   // returns header bytes
template <class Write>
void writeMaskedFrame(uint8_t opcode, const uint8_t* payload, size_t len, const uint8_t maskKey[4], Write&& write) {
    uint8_t head[14];
    write(head, encodeFrameHeader(opcode, len, maskKey, head));
    uint8_t piece[512];
    for (size_t pos = 0; pos < len;) {
        size_t n = len - pos < sizeof piece ? len - pos : sizeof piece;
        for (size_t i = 0; i < n; i++) piece[i] = payload[pos + i] ^ maskKey[(pos + i) % 4];
        write(piece, n);
        pos += n;
    }
}

struct Event {
    enum class Type { Text, Binary, Ping, Pong, Close, Error } type = Type::Error;
    std::string data;              // message / control payload
    uint16_t closeCode = 0;        // Close: peer's code (CLOSE_NONE if absent); Error: code to answer with
};

// Incremental server->client frame decoder (reassembles fragments, enforces RFC rules).
class Decoder {
public:
    explicit Decoder(size_t maxMessage = 24 * 1024) : maxMessage_(maxMessage) {}
    void feed(const uint8_t* data, size_t len);
    bool next(Event& out);         // pops the next complete event
    bool failed() const { return failed_; }
private:
    void parse();
    void error(uint16_t code);
    size_t maxMessage_;
    std::string buf_;
    std::deque<Event> events_;
    std::string msg_;
    uint8_t msgOp_ = 0;
    bool inMessage_ = false;
    bool failed_ = false;
};

// Reconnect with exponential backoff + jitter (1 s .. 60 s), reset after a successful connection.
class ReconnectPolicy {
public:
    using Rng = std::function<uint32_t()>;
    explicit ReconnectPolicy(Rng rng) : rng_(std::move(rng)) {}
    void onConnected();                                             // handshake accepted
    // Call when a connection attempt failed or an open connection ended.
    // closeCode: peer's close code or 0; httpStatus: handshake status or 0.
    void onDisconnected(uint64_t nowMs, uint16_t closeCode, int httpStatus);
    bool mayConnect(uint64_t nowMs) const { return !stopped_ && nowMs >= nextAtMs_; }
    bool stopped() const { return stopped_; }                       // 4003: do not reconnect until reboot/reconfig
    uint32_t lastDelayMs() const { return lastDelayMs_; }
private:
    Rng rng_;
    uint32_t backoffMs_ = 1000;
    uint64_t nextAtMs_ = 0;
    uint32_t lastDelayMs_ = 0;
    bool stopped_ = false;
};

} // namespace ws
