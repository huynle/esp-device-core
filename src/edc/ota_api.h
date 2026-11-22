// What the MCP tools, the console and the status publishers see of the OTA service (no esp-fleet-ota types, so they build and
// test without the library). OtaService implements it. No Arduino headers.
#pragma once
#include <cstddef>

struct OtaCallResult {
    bool ok = false;
    const char* code = "none";        // library reason name, or "started" / "version_required" / "ota_unavailable"
    bool update_available = false;
    char available[34] = {0};
    char detail[64] = {0};
};

struct OtaOverview {
    char version[24] = {0};
    char slot[16] = {0};
    char state[16] = {0};
    char last_result[96] = {0};       // "<kind>|<reason>|<version>"
    char available[34] = {0};         // "" when none
};

class IOtaApi {
public:
    virtual ~IOtaApi() = default;
    virtual OtaCallResult check() = 0;                    // fetch + verify the manifest; never installs
    virtual OtaCallResult update(const char* version) = 0; // exact available version required; returns at once, the download runs in tick()
    virtual size_t statusJson(char* out, size_t cap) const = 0;   // 0 when it does not fit
    virtual OtaOverview overview() const = 0;
};
