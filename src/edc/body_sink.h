// Receiver of a response body that is produced piece by piece (tools-list-oom fix). The MCP server never builds a
// whole large response in memory: it calls begin() once (status known) and then write() with small pieces, and the
// transport (TunnelSession) turns those into small data frames immediately. No Arduino headers.
#pragma once
#include <cstddef>
#include <string>

class IBodySink {
public:
    virtual ~IBodySink() = default;
    // Exactly once, before any write(). `hasBody` false: no content (202, ...); true: an application/json body follows.
    virtual void begin(int status, bool hasBody) = 0;
    virtual void write(const char* data, size_t len) = 0;
};

// Collects everything in a string (the buffered API used by the host tests and the stdio sim).
class StringSink : public IBodySink {
public:
    int status = 0;
    bool hasBody = false;
    std::string body;
    void begin(int s, bool b) override { status = s; hasBody = b; }
    void write(const char* d, size_t n) override { body.append(d, n); }
};
