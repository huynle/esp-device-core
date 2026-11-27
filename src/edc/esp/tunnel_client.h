// The gateway tunnel on the device: one TLS WebSocket to the gateway (Authorization: Bearer <token>), reconnect policy, ping/pong, and the
// frames handed to a TunnelSession (the on-device MCP server). The class is header-only (inline) so a product that does not use it links
// nothing. ESP targets only.
#pragma once
#if defined(ARDUINO)
#include <new>
#include <string>
#include "edc/base64.h"
#include "edc/esp/esp_glue.h"
#include "edc/tunnel_session.h"
#include "edc/ws_codec.h"

class TunnelClient {
public:
    // `cfg` supplies gateway_host / gateway_port / tunnel_token and must outlive the client; it is read at every (re)connect.
    explicit TunnelClient(const CoreConfig& cfg) : cfg_(cfg), policy_([]() { return esp_random(); }) {}
    // The frame handler (the MCP session). Optional until set: frames are ignored.
    void setSession(TunnelSession* s) { session_ = s; }

    void loop(uint64_t now, bool allowed) {
        if (!allowed) { if (state_ != State::Idle) dropConnection(now, 0, 0, false); return; }
        if (policy_.stopped()) { if (!announcedStop_) { announcedStop_ = true; edcLog().println("[tunnel] token revoked by the gateway (close 4003); not reconnecting until reboot or reconfiguration"); } return; }
        switch (state_) {
            case State::Idle:
                if (policy_.mayConnect(now)) connect(now);
                break;
            case State::Handshaking: pumpHandshake(now); break;
            case State::Open: pumpOpen(now); break;
        }
    }
    bool isOpen() const { return state_ == State::Open; }
    uint32_t reconnects() const { return connects_ > 0 ? connects_ - 1 : 0; }   // connections after the first one
    int lastCloseCode() const { return lastClose_; }

    // Called by TunnelSession for every outgoing wire frame. The masked WebSocket frame is written to the TLS socket in
    // small pieces straight from the caller's string: no second whole-frame copy on the ~96 KB heap.
    void sendText(const std::string& frame) {
        if (state_ != State::Open) return;
        uint8_t mask[4];
        esp_fill_random(mask, 4);
        ws::writeMaskedFrame(ws::OP_TEXT, (const uint8_t*)frame.data(), frame.size(), mask,
                             [this](const uint8_t* p, size_t n) { writeBytes(p, n); });
    }

private:
    enum class State { Idle, Handshaking, Open };

    void writeBytes(const uint8_t* p, size_t len) {
        size_t sent = 0;
        while (sent < len) {
            size_t n = tls_.write(p + sent, len - sent);
            if (n == 0) { broken_ = true; return; }
            sent += n;
            esp_task_wdt_reset();
        }
    }
    void writeAll(const std::string& f) { writeBytes((const uint8_t*)f.data(), f.size()); }
    void sendControl(uint8_t op, const std::string& payload) {
        uint8_t mask[4];
        esp_fill_random(mask, 4);
        writeAll(ws::encodeFrame(op, (const uint8_t*)payload.data(), payload.size(), mask));
    }
    void dropConnection(uint64_t now, uint16_t closeCode, int httpStatus, bool notify = true) {
        tls_.stop();
        if (closeCode) lastClose_ = closeCode;
        if (state_ == State::Open || state_ == State::Handshaking) {
            if (notify) policy_.onDisconnected(now, closeCode, httpStatus);
        }
        state_ = State::Idle;
        broken_ = false;
        edcLog().printf("[tunnel] disconnected (close=%u http=%d), retry in %u ms\n", (unsigned)closeCode, httpStatus, (unsigned)policy_.lastDelayMs());
    }

    void connect(uint64_t now) {
        tls_.stop();
        // Reachability pre-check with a bounded plain TCP connect. An unreachable gateway (firewall, VLAN, routing)
        // must fail in a few seconds here instead of blocking inside the TLS stack past the 15 s watchdog (boot loop).
        const char* host = cfg_.gateway_host.c_str();
        IPAddress ip;
        if (!WiFi.hostByName(host, ip)) {
            policy_.onDisconnected(now, 0, 0);
            edcLog().printf("[tunnel] DNS lookup of %s failed, retry in %u ms\n", host, (unsigned)policy_.lastDelayMs());
            return;
        }
        esp_task_wdt_reset();
        {
            WiFiClient probe;
            if (!probe.connect(ip, cfg_.gateway_port, 3000)) {
                policy_.onDisconnected(now, 0, 0);
                edcLog().printf("[tunnel] gateway %s (%s) not reachable on TCP %u (timeout): check firewall/VLAN; retry in %u ms\n",
                              host, ip.toString().c_str(), (unsigned)cfg_.gateway_port, (unsigned)policy_.lastDelayMs());
                esp_task_wdt_reset();
                return;
            }
            probe.stop();
        }
        esp_task_wdt_reset();
        edcTlsForTunnel(tls_, 8);
        edcLog().printf("[tunnel] connecting to %s:%u\n", cfg_.gateway_host.c_str(), (unsigned)cfg_.gateway_port);
        esp_task_wdt_delete(nullptr);                          // the handshake blocks inside mbedTLS (bounded by setTimeout)
        bool tlsOk = tls_.connect(host, cfg_.gateway_port);
        esp_task_wdt_add(nullptr);
        esp_task_wdt_reset();
        if (!tlsOk) {
            policy_.onDisconnected(now, 0, 0);
            edcLog().printf("[tunnel] TLS connect failed, retry in %u ms\n", (unsigned)policy_.lastDelayMs());
            return;
        }
        uint8_t raw[16];
        esp_fill_random(raw, sizeof raw);
        key_ = base64Encode(raw, sizeof raw);
        std::string req = ws::buildHandshake(cfg_.gateway_host, cfg_.gateway_port, "/tunnel/connect", key_,
                                             "mcp-gateway-tunnel.v1", "Authorization: Bearer " + cfg_.tunnel_token + "\r\n");
        broken_ = false;
        writeAll(req);
        req.assign(req.size(), '\0');                          // do not leave the token lying around in freed heap
        hs_.clear();
        decoder_ = ws::Decoder();
        startMs_ = lastRxMs_ = lastPingMs_ = now;
        state_ = State::Handshaking;
    }

    void readInto(std::string& out) {
        uint8_t buf[512];
        int avail;
        while ((avail = tls_.available()) > 0) {
            int n = tls_.read(buf, avail > (int)sizeof buf ? (int)sizeof buf : avail);
            if (n <= 0) break;
            out.append((const char*)buf, (size_t)n);
        }
    }

    void pumpHandshake(uint64_t now) {
        readInto(hs_);
        size_t used = 0;
        int st = 0;
        ws::HandshakeResult r = ws::parseHandshakeResponse(hs_, key_, "mcp-gateway-tunnel.v1", &used, &st);
        if (r == ws::HandshakeResult::Failed) { dropConnection(now, 0, st); return; }
        if (r == ws::HandshakeResult::NeedMore) {
            if (now - startMs_ > 10000 || !tls_.connected()) dropConnection(now, 0, 0);
            return;
        }
        policy_.onConnected();
        connects_++;
        state_ = State::Open;
        lastRxMs_ = now;
        edcLog().println("[tunnel] connected");
        decoder_.feed((const uint8_t*)hs_.data() + used, hs_.size() - used);
        hs_.clear();
        pumpOpen(now);
    }

    void pumpOpen(uint64_t now) {
        try {
            pumpOpenInner(now);
        } catch (const std::bad_alloc&) {
            // out of memory while receiving/decoding: never terminate, reconnect (the gateway re-sends what it needs)
            edcLog().printf("[tunnel] out of memory (heap=%u largest=%u), reconnecting\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getMaxAllocHeap());
            dropConnection(now, 0, 0);
        }
    }

    void pumpOpenInner(uint64_t now) {
        std::string in;
        readInto(in);
        if (!in.empty()) { lastRxMs_ = now; decoder_.feed((const uint8_t*)in.data(), in.size()); }
        ws::Event e;
        while (state_ == State::Open && decoder_.next(e)) {
            switch (e.type) {
                case ws::Event::Type::Text:
                    if (session_) session_->onFrame(e.data.data(), e.data.size());   // may block ~1-2 s for tool calls
                    break;
                case ws::Event::Type::Binary: break;                                 // not part of the tunnel protocol
                case ws::Event::Type::Ping: sendControl(ws::OP_PONG, e.data); break;
                case ws::Event::Type::Pong: break;
                case ws::Event::Type::Close: {
                    uint8_t mask[4];
                    esp_fill_random(mask, 4);
                    writeAll(ws::encodeClose(e.closeCode == ws::CLOSE_NONE ? ws::CLOSE_NORMAL : e.closeCode, mask));
                    dropConnection(now, e.closeCode, 0);
                    return;
                }
                case ws::Event::Type::Error: {
                    uint8_t mask[4];
                    esp_fill_random(mask, 4);
                    writeAll(ws::encodeClose(e.closeCode, mask));
                    dropConnection(now, 0, 0);
                    return;
                }
            }
        }
        if (state_ != State::Open) return;
        if (broken_ || !tls_.connected()) { dropConnection(now, 0, 0); return; }
        if (now - lastPingMs_ >= 30000) { lastPingMs_ = now; sendControl(ws::OP_PING, ""); }
        if (now - lastRxMs_ > 100000) { edcLog().println("[tunnel] no traffic for 100 s, reconnecting"); dropConnection(now, 0, 0); }
    }

    const CoreConfig& cfg_;
    TunnelSession* session_ = nullptr;
    NetworkClientSecure tls_;
    ws::ReconnectPolicy policy_;
    ws::Decoder decoder_;
    State state_ = State::Idle;
    std::string hs_, key_;
    uint64_t startMs_ = 0, lastRxMs_ = 0, lastPingMs_ = 0;
    bool broken_ = false, announcedStop_ = false;
    uint32_t connects_ = 0;
    int lastClose_ = 0;
};
#endif
