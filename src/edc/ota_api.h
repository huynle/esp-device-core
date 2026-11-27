// What the MCP tools, the console and the status publishers see of the OTA service (no esp-fleet-ota types, so they build and
// test without the library). OtaService implements it. No Arduino headers.
#pragma once
#include <cstddef>
#include <cstring>

// The buffer ota_status and the console `ota status` format into. The worst case (identity, every field at its longest, 8 rejected
// versions) is ~860 B, tested to fit with >= 128 B to spare (test_ota_service).
#define OTA_STATUS_JSON_MAX 1024

struct OtaCallResult {
    bool ok = false;
    const char* code = "none";        // library reason name, or "started" / "version_required" / "ota_unavailable"
    bool update_available = false;
    char available[34] = {0};
    char detail[64] = {0};
    bool forced = false;              // update: queued with force (the library skips only the `rejected` refusal)
    char rejected_offer[34] = {0};    // forced check: the version the server offers that this device rejected before ("" if unknown)
};

// User-facing text for a reason code; "" when the code needs no explanation.
inline const char* otaReasonText(const char* code) {
    if (code && !strcmp(code, "rejected"))
        return "this version failed its self-test or rolled back on this device before, so it is not installed again; "
               "to retry it on purpose use ota_update with force: true (console: ota update <version> force)";
    return "";
}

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
    // Fetch + verify the manifest; never installs. `force`: when the offer is a version this device rejected before, also name it
    // (rejected_offer); it is still not available and never auto-installed.
    virtual OtaCallResult check(bool force = false) = 0;
    // Exact available version required; returns at once, the download runs in tick(). `force`: runs a check first and also accepts
    // the offered version when this device rejected it before (every other check still applies).
    virtual OtaCallResult update(const char* version, bool force = false) = 0;
    virtual size_t statusJson(char* out, size_t cap) const = 0;   // 0 when it does not fit
    virtual OtaOverview overview() const = 0;
};
