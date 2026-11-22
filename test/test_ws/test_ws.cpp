#include <unity.h>
#include <string>
#include <vector>
#include "edc/base64.h"
#include "edc/ws_codec.h"

using namespace ws;

void setUp() {}
void tearDown() {}

static std::string hex(const std::string& s) {
    static const char* d = "0123456789abcdef";
    std::string o;
    for (unsigned char c : s) { o += d[c >> 4]; o += d[c & 15]; }
    return o;
}
static std::string bytes(std::initializer_list<int> l) { std::string s; for (int b : l) s.push_back((char)b); return s; }
static void feed(Decoder& d, const std::string& s) { d.feed((const uint8_t*)s.data(), s.size()); }
static const uint8_t MASK[4] = {0x37, 0xfa, 0x21, 0x3d};

// ================================================================ sha1 / accept
void test_sha1_vectors() {
    TEST_ASSERT_EQUAL_STRING("da39a3ee5e6b4b0d3255bfef95601890afd80709", hex(sha1("")).c_str());
    TEST_ASSERT_EQUAL_STRING("a9993e364706816aba3e25717850c26c9cd0d89d", hex(sha1("abc")).c_str());
    TEST_ASSERT_EQUAL_STRING("84983e441c3bd26ebaae4aa1f95129e5e54670f1",
                             hex(sha1("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")).c_str());
    TEST_ASSERT_EQUAL_STRING("34aa973cd4c4daa4f61eeb2bdbad27316534016f", hex(sha1(std::string(1000000, 'a'))).c_str());
}
void test_accept_key_rfc6455_example() {
    TEST_ASSERT_EQUAL_STRING("s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", acceptKey("dGhlIHNhbXBsZSBub25jZQ==").c_str());
}

// ================================================================ handshake
void test_build_handshake() {
    std::string h = buildHandshake("gateway.example.org", 443, "/tunnel/connect", "dGhlIHNhbXBsZSBub25jZQ==", "mcp-gateway-tunnel.v1",
                                   "Authorization: Bearer mgt_x\r\n");
    TEST_ASSERT_TRUE(h.compare(0, 36, "GET /tunnel/connect HTTP/1.1\r\nHost: ") == 0 || h.find("GET /tunnel/connect HTTP/1.1\r\n") == 0);
    TEST_ASSERT_TRUE(h.find("\r\nHost: gateway.example.org\r\n") != std::string::npos);      // default port omitted
    TEST_ASSERT_TRUE(h.find("\r\nUpgrade: websocket\r\n") != std::string::npos);
    TEST_ASSERT_TRUE(h.find("\r\nConnection: Upgrade\r\n") != std::string::npos);
    TEST_ASSERT_TRUE(h.find("\r\nSec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n") != std::string::npos);
    TEST_ASSERT_TRUE(h.find("\r\nSec-WebSocket-Version: 13\r\n") != std::string::npos);
    TEST_ASSERT_TRUE(h.find("\r\nSec-WebSocket-Protocol: mcp-gateway-tunnel.v1\r\n") != std::string::npos);
    TEST_ASSERT_TRUE(h.find("\r\nAuthorization: Bearer mgt_x\r\n") != std::string::npos);
    TEST_ASSERT_TRUE(h.size() >= 4 && h.compare(h.size() - 4, 4, "\r\n\r\n") == 0);
    std::string p = buildHandshake("10.0.0.5", 8443, "/tunnel/connect", "k", "p", "");
    TEST_ASSERT_TRUE(p.find("\r\nHost: 10.0.0.5:8443\r\n") != std::string::npos);
}
static std::string okResponse(const std::string& key, const char* proto = "mcp-gateway-tunnel.v1") {
    std::string r = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + acceptKey(key) + "\r\n";
    if (proto) r += std::string("Sec-WebSocket-Protocol: ") + proto + "\r\n";
    return r + "\r\n";
}
void test_handshake_response_ok_and_leftover_frame() {
    std::string key = "dGhlIHNhbXBsZSBub25jZQ==";
    std::string head = okResponse(key);
    std::string buf = head + bytes({0x81, 0x01, 'x'});          // server spoke immediately
    size_t used = 0; int st = 0;
    TEST_ASSERT_TRUE(parseHandshakeResponse(buf, key, "mcp-gateway-tunnel.v1", &used, &st) == HandshakeResult::Ok);
    TEST_ASSERT_EQUAL(head.size(), used);
    TEST_ASSERT_EQUAL(101, st);
}
void test_handshake_response_incremental() {
    std::string key = "k1", head = okResponse(key);
    size_t used = 0; int st = 0;
    TEST_ASSERT_TRUE(parseHandshakeResponse(head.substr(0, head.size() - 3), key, "mcp-gateway-tunnel.v1", &used, &st) == HandshakeResult::NeedMore);
    TEST_ASSERT_TRUE(parseHandshakeResponse(head, key, "mcp-gateway-tunnel.v1", &used, &st) == HandshakeResult::Ok);
}
void test_handshake_headers_case_insensitive() {
    std::string key = "k1";
    std::string r = "HTTP/1.1 101 Switching Protocols\r\nupgrade: WebSocket\r\nCONNECTION: upgrade\r\nsec-websocket-accept: " + acceptKey(key) +
                    "\r\nsec-websocket-protocol: mcp-gateway-tunnel.v1\r\n\r\n";
    size_t used; int st;
    TEST_ASSERT_TRUE(parseHandshakeResponse(r, key, "mcp-gateway-tunnel.v1", &used, &st) == HandshakeResult::Ok);
}
void test_handshake_failures() {
    std::string key = "k1";
    size_t used; int st = 0;
    std::string wrongAccept = "HTTP/1.1 101 x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: AAAA\r\n\r\n";
    TEST_ASSERT_TRUE(parseHandshakeResponse(wrongAccept, key, "", &used, &st) == HandshakeResult::Failed);
    std::string noUpgrade = "HTTP/1.1 101 x\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " + acceptKey(key) + "\r\n\r\n";
    TEST_ASSERT_TRUE(parseHandshakeResponse(noUpgrade, key, "", &used, &st) == HandshakeResult::Failed);
    TEST_ASSERT_TRUE(parseHandshakeResponse(okResponse(key, "other.v9"), key, "mcp-gateway-tunnel.v1", &used, &st) == HandshakeResult::Failed);
    TEST_ASSERT_TRUE(parseHandshakeResponse(okResponse(key, nullptr), key, "mcp-gateway-tunnel.v1", &used, &st) == HandshakeResult::Ok);   // absent echo tolerated
    std::string unauth = "HTTP/1.1 401 Unauthorized\r\nContent-Length: 0\r\n\r\n";
    st = 0;
    TEST_ASSERT_TRUE(parseHandshakeResponse(unauth, key, "", &used, &st) == HandshakeResult::Failed);
    TEST_ASSERT_EQUAL(401, st);
    TEST_ASSERT_TRUE(parseHandshakeResponse("garbage\r\n\r\n", key, "", &used, &st) == HandshakeResult::Failed);
    std::string huge(9000, 'a');
    TEST_ASSERT_TRUE(parseHandshakeResponse(huge, key, "", &used, &st) == HandshakeResult::Failed);       // head too large
}

// ================================================================ encoding
void test_encode_masked_text_rfc_example() {
    std::string f = encodeFrame(OP_TEXT, (const uint8_t*)"Hello", 5, MASK);
    TEST_ASSERT_EQUAL_STRING("818537fa213d7f9f4d5158", hex(f).c_str());
}
void test_encode_lengths_126_and_65536() {
    std::string p(300, 'a');
    std::string f = encodeFrame(OP_TEXT, (const uint8_t*)p.data(), p.size(), MASK);
    TEST_ASSERT_EQUAL_HEX8(0x81, (uint8_t)f[0]);
    TEST_ASSERT_EQUAL_HEX8(0xFE, (uint8_t)f[1]);                       // mask bit + 126
    TEST_ASSERT_EQUAL_HEX8(0x01, (uint8_t)f[2]);
    TEST_ASSERT_EQUAL_HEX8(0x2C, (uint8_t)f[3]);
    TEST_ASSERT_EQUAL(4 + 4 + 300, f.size());
    std::string big(70000, 'b');
    std::string g = encodeFrame(OP_BIN, (const uint8_t*)big.data(), big.size(), MASK);
    TEST_ASSERT_EQUAL_HEX8(0xFF, (uint8_t)g[1]);                       // mask bit + 127
    TEST_ASSERT_EQUAL(2 + 8 + 4 + 70000, g.size());
    // round trip through XOR
    for (size_t i = 0; i < 300; i++) TEST_ASSERT_EQUAL_HEX8('a', (uint8_t)(f[8 + i] ^ MASK[i % 4]));
}
void test_encode_close_and_empty_payload() {
    std::string c = encodeClose(1000, MASK);
    TEST_ASSERT_EQUAL_HEX8(0x88, (uint8_t)c[0]);
    TEST_ASSERT_EQUAL_HEX8(0x82, (uint8_t)c[1]);
    TEST_ASSERT_EQUAL_HEX8(0x03 ^ MASK[0], (uint8_t)c[6]);
    TEST_ASSERT_EQUAL_HEX8(0xE8 ^ MASK[1], (uint8_t)c[7]);
    std::string pong = encodeFrame(OP_PONG, nullptr, 0, MASK);
    TEST_ASSERT_EQUAL_STRING("8a8037fa213d", hex(pong).c_str());
}

// ================================================================ decoding
void test_decode_text_frame() {
    Decoder d; Event e;
    feed(d, bytes({0x81, 0x05, 'H', 'e', 'l', 'l', 'o'}));
    TEST_ASSERT_TRUE(d.next(e));
    TEST_ASSERT_TRUE(e.type == Event::Type::Text);
    TEST_ASSERT_EQUAL_STRING("Hello", e.data.c_str());
    TEST_ASSERT_FALSE(d.next(e));
}
void test_decode_byte_by_byte_and_multiple_frames() {
    Decoder d;
    std::string s = bytes({0x81, 0x02, 'h', 'i', 0x81, 0x03, 'y', 'o', 'u'});
    for (char c : s) d.feed((const uint8_t*)&c, 1);
    Event e;
    TEST_ASSERT_TRUE(d.next(e)); TEST_ASSERT_EQUAL_STRING("hi", e.data.c_str());
    TEST_ASSERT_TRUE(d.next(e)); TEST_ASSERT_EQUAL_STRING("you", e.data.c_str());
    TEST_ASSERT_FALSE(d.next(e));
}
void test_decode_extended_lengths() {
    Decoder d; Event e;
    std::string p(200, 'z');
    feed(d, bytes({0x81, 126, 0x00, 200}) + p);
    TEST_ASSERT_TRUE(d.next(e)); TEST_ASSERT_EQUAL(200, e.data.size());
    std::string q(70000, 'y');
    Decoder big(100000);
    feed(big, bytes({0x82, 127, 0, 0, 0, 0, 0, 1, 0x11, 0x70}) + q);
    TEST_ASSERT_TRUE(big.next(e));
    TEST_ASSERT_TRUE(e.type == Event::Type::Binary);
    TEST_ASSERT_EQUAL(70000, e.data.size());
}
void test_decode_fragmented_message_with_interleaved_ping() {
    Decoder d; Event e;
    feed(d, bytes({0x01, 0x03, 'H', 'e', 'l'}));
    feed(d, bytes({0x89, 0x01, 'p'}));                                   // ping between fragments
    feed(d, bytes({0x80, 0x02, 'l', 'o'}));
    TEST_ASSERT_TRUE(d.next(e)); TEST_ASSERT_TRUE(e.type == Event::Type::Ping); TEST_ASSERT_EQUAL_STRING("p", e.data.c_str());
    TEST_ASSERT_TRUE(d.next(e)); TEST_ASSERT_TRUE(e.type == Event::Type::Text); TEST_ASSERT_EQUAL_STRING("Hello", e.data.c_str());
}
void test_decode_ping_pong_close() {
    Decoder d; Event e;
    feed(d, bytes({0x89, 0x04, 'p', 'i', 'n', 'g'}));
    feed(d, bytes({0x8A, 0x00}));
    feed(d, bytes({0x88, 0x0A, 0x0F, 0xA3, 'r', 'e', 'v', 'o', 'k', 'e', 'd', '!'}));
    TEST_ASSERT_TRUE(d.next(e)); TEST_ASSERT_TRUE(e.type == Event::Type::Ping); TEST_ASSERT_EQUAL_STRING("ping", e.data.c_str());
    TEST_ASSERT_TRUE(d.next(e)); TEST_ASSERT_TRUE(e.type == Event::Type::Pong);
    TEST_ASSERT_TRUE(d.next(e)); TEST_ASSERT_TRUE(e.type == Event::Type::Close);
    TEST_ASSERT_EQUAL(4003, e.closeCode);
    TEST_ASSERT_EQUAL_STRING("revoked!", e.data.c_str());
}
void test_decode_close_without_code_and_with_4001() {
    Decoder d; Event e;
    feed(d, bytes({0x88, 0x00}));
    TEST_ASSERT_TRUE(d.next(e));
    TEST_ASSERT_EQUAL(CLOSE_NONE, e.closeCode);
    Decoder d2;
    feed(d2, bytes({0x88, 0x02, 0x0F, 0xA1}));
    TEST_ASSERT_TRUE(d2.next(e));
    TEST_ASSERT_EQUAL(4001, e.closeCode);
}
void test_decode_protocol_errors() {
    struct { std::string frame; const char* what; } cases[] = {
        {bytes({0x81, 0x85, 1, 2, 3, 4, 0, 0, 0, 0, 0}), "masked server frame"},
        {bytes({0xC1, 0x01, 'x'}), "RSV1 set"},
        {bytes({0x83, 0x00}), "reserved opcode"},
        {bytes({0x09, 0x00}), "fragmented control frame"},
        {bytes({0x89, 126, 0x00, 0x80}), "oversized control frame"},
        {bytes({0x80, 0x01, 'x'}), "continuation without start"},
        {bytes({0x01, 0x01, 'a', 0x01, 0x01, 'b'}), "new data frame inside a fragmented message"},
    };
    for (auto& c : cases) {
        Decoder d; Event e;
        feed(d, c.frame);
        TEST_ASSERT_TRUE_MESSAGE(d.next(e), c.what);
        TEST_ASSERT_TRUE_MESSAGE(e.type == Event::Type::Error, c.what);
        TEST_ASSERT_EQUAL_MESSAGE(CLOSE_PROTOCOL, e.closeCode, c.what);
        TEST_ASSERT_TRUE(d.failed());
        feed(d, bytes({0x81, 0x01, 'x'}));                                // decoder stays failed
        TEST_ASSERT_FALSE(d.next(e));
    }
}
void test_decode_message_size_limit() {
    Decoder d(100); Event e;
    feed(d, bytes({0x81, 101}) + std::string(101, 'a'));
    TEST_ASSERT_TRUE(d.next(e));
    TEST_ASSERT_TRUE(e.type == Event::Type::Error);
    TEST_ASSERT_EQUAL(CLOSE_TOO_BIG, e.closeCode);
    Decoder f(100);                                                      // limit applies to the reassembled message
    feed(f, bytes({0x01, 60}) + std::string(60, 'a'));
    feed(f, bytes({0x80, 60}) + std::string(60, 'a'));
    TEST_ASSERT_TRUE(f.next(e));
    TEST_ASSERT_EQUAL(CLOSE_TOO_BIG, e.closeCode);
    Decoder ok(100);
    feed(ok, bytes({0x81, 100}) + std::string(100, 'a'));
    TEST_ASSERT_TRUE(ok.next(e));
    TEST_ASSERT_TRUE(e.type == Event::Type::Text);
}
void test_decode_waits_for_complete_frame() {
    Decoder d; Event e;
    feed(d, bytes({0x81, 0x05, 'H', 'e'}));
    TEST_ASSERT_FALSE(d.next(e));
    feed(d, "llo");
    TEST_ASSERT_TRUE(d.next(e));
}

// ================================================================ reconnect policy
static uint32_t rngVal = 0;
static uint32_t fakeRng() { return rngVal; }
void test_backoff_doubles_to_60s_with_jitter_bounds() {
    rngVal = 0;                                                           // no jitter
    ReconnectPolicy p(fakeRng);
    TEST_ASSERT_TRUE(p.mayConnect(0));                                    // first attempt immediately
    uint64_t t = 0;
    const uint32_t expect[] = {1000, 2000, 4000, 8000, 16000, 32000, 60000, 60000, 60000};
    for (uint32_t e : expect) {
        p.onDisconnected(t, 0, 0);
        TEST_ASSERT_EQUAL(e, p.lastDelayMs());
        TEST_ASSERT_FALSE(p.mayConnect(t + e - 1));
        TEST_ASSERT_TRUE(p.mayConnect(t + e));
        t += e;
    }
    rngVal = 0xFFFFFFFF;                                                  // max jitter: never above 1.25x, never above cap+jitter
    ReconnectPolicy j(fakeRng);
    j.onDisconnected(0, 0, 0);
    TEST_ASSERT_TRUE(j.lastDelayMs() >= 1000 && j.lastDelayMs() <= 1250);
    for (int i = 0; i < 12; i++) j.onDisconnected(0, 0, 0);
    TEST_ASSERT_TRUE(j.lastDelayMs() >= 60000 && j.lastDelayMs() <= 75000);
}
void test_backoff_resets_after_successful_connection() {
    rngVal = 0;
    ReconnectPolicy p(fakeRng);
    p.onDisconnected(0, 0, 0); p.onDisconnected(0, 0, 0); p.onDisconnected(0, 0, 0);
    TEST_ASSERT_EQUAL(4000, p.lastDelayMs());
    p.onConnected();
    p.onDisconnected(100000, 1006, 0);
    TEST_ASSERT_EQUAL(1000, p.lastDelayMs());
}
void test_close_4003_stops_for_good() {
    rngVal = 0;
    ReconnectPolicy p(fakeRng);
    p.onDisconnected(0, CLOSE_REVOKED, 0);
    TEST_ASSERT_TRUE(p.stopped());
    TEST_ASSERT_FALSE(p.mayConnect(0));
    TEST_ASSERT_FALSE(p.mayConnect(1000000000ull));
    p.onConnected();                                                      // even a stray success does not un-stop it
    TEST_ASSERT_TRUE(p.stopped());
}
void test_close_4001_backs_off_longer() {
    rngVal = 0;
    ReconnectPolicy p(fakeRng);
    p.onDisconnected(0, CLOSE_REPLACED, 0);
    TEST_ASSERT_FALSE(p.stopped());
    TEST_ASSERT_TRUE(p.lastDelayMs() >= 30000);
    ReconnectPolicy q(fakeRng);
    q.onDisconnected(0, 0, 0);
    TEST_ASSERT_TRUE(p.lastDelayMs() > q.lastDelayMs());
}
void test_http_auth_rejection_backs_off_5_minutes() {
    rngVal = 0;
    ReconnectPolicy p(fakeRng);
    p.onDisconnected(0, 0, 401);
    TEST_ASSERT_FALSE(p.stopped());
    TEST_ASSERT_EQUAL(300000, p.lastDelayMs());
    ReconnectPolicy q(fakeRng);
    q.onDisconnected(0, 0, 403);
    TEST_ASSERT_EQUAL(300000, q.lastDelayMs());
    ReconnectPolicy r(fakeRng);
    r.onDisconnected(0, 0, 502);                                          // other HTTP failures use the normal curve
    TEST_ASSERT_EQUAL(1000, r.lastDelayMs());
}

int main() {
    UNITY_BEGIN();
    RUN_TEST(test_sha1_vectors);
    RUN_TEST(test_accept_key_rfc6455_example);
    RUN_TEST(test_build_handshake);
    RUN_TEST(test_handshake_response_ok_and_leftover_frame);
    RUN_TEST(test_handshake_response_incremental);
    RUN_TEST(test_handshake_headers_case_insensitive);
    RUN_TEST(test_handshake_failures);
    RUN_TEST(test_encode_masked_text_rfc_example);
    RUN_TEST(test_encode_lengths_126_and_65536);
    RUN_TEST(test_encode_close_and_empty_payload);
    RUN_TEST(test_decode_text_frame);
    RUN_TEST(test_decode_byte_by_byte_and_multiple_frames);
    RUN_TEST(test_decode_extended_lengths);
    RUN_TEST(test_decode_fragmented_message_with_interleaved_ping);
    RUN_TEST(test_decode_ping_pong_close);
    RUN_TEST(test_decode_close_without_code_and_with_4001);
    RUN_TEST(test_decode_protocol_errors);
    RUN_TEST(test_decode_message_size_limit);
    RUN_TEST(test_decode_waits_for_complete_frame);
    RUN_TEST(test_backoff_doubles_to_60s_with_jitter_bounds);
    RUN_TEST(test_backoff_resets_after_successful_connection);
    RUN_TEST(test_close_4003_stops_for_good);
    RUN_TEST(test_close_4001_backs_off_longer);
    RUN_TEST(test_http_auth_rejection_backs_off_5_minutes);
    return UNITY_END();
}
