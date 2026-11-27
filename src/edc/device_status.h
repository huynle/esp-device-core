// The device identity in the retained MQTT status message, and the configuration hash. Pure logic, host-tested, no Arduino headers.
//
// The status document itself is the product's (MqttRuntimeHooks::statusPayload). The runtime adds the identity keys to whatever JSON object
// the product wrote (statusAppendIdentity): keys are only ever ADDED, a key the product already has is never touched, and when the result
// would not fit, the product's payload goes out unchanged. The contract (every key, type, unit, since-version) is docs/integration.md.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include "edc/config_registry.h"
#include "edc/crash_record.h"
#include "edc/platform_info.h"

// "a0:b1:c2:d3:e4:f5": lowercase hex, colons, octet 0 first (the order the radio sends it in)
std::string formatMac(const uint8_t mac[6]);

// ---- configuration hash ------------------------------------------------------------------------------------------------
// Canonical serialisation of the NON-SECRET settings of `c` (every setting declared secret is left out, so changing only a secret keeps the
// hash). Format version 1, all ASCII:
//     "edc-config-v1\n"
//     then for every non-secret setting, in byte order of its key:  <key> ":" <type> ":" <byte length of value> ":" <value> "\n"
// <type> is s (string), b (bool), u8, u16, u32; <value> is the setting's canonical text (SettingDef::get: Bool "1"/"0", numbers decimal,
// strings raw). The length prefix makes any string value unambiguous.
constexpr const char* CONFIG_HASH_FORMAT = "edc-config-v1";
std::string configCanonical(const CoreConfig& c, const ConfigRegistry& r);
// Lowercase hex SHA-256 of configCanonical(), computed without building the text.
std::string configHash(const CoreConfig& c, const ConfigRegistry& r);
std::string configHash(const CoreConfig& c);                     // the process-wide registry

// ---- identity in the status message --------------------------------------------------------------------------------------
struct StatusIdentity {
    std::string device_id;      // station WiFi MAC (formatMac); "" when the platform does not know it
    std::string device_name;
    std::string product;        // ProductProfile::product, or the slug when that is empty
    std::string chip;           // e.g. "esp32c3"
    std::string board;          // ProductProfile::board; "" when the product does not name one (the key is still present)
    int rssi = 0;               // dBm, same value as the product's wifi_rssi
    std::string config_hash;    // configHash() of the running configuration
    std::string last_crash;     // JSON value: crashReportSummaryJson() of the previous boot; "" or "null": null
};
StatusIdentity statusIdentity(const PlatformInfo& p, const ProductProfile& profile);

// Upper bound of what statusAppendIdentity adds with values inside the documented limits (device_name <= 32, product <= 32, board <= 48,
// chip <= 16 characters, none needing JSON escapes, last_crash a crashReportSummaryJson()). Budget the product's status payload so that payload + this fits the MQTT buffer.
constexpr size_t STATUS_LAST_CRASH_MAX_BYTES = 14 + CRASH_SUMMARY_MAX_BYTES;    // ,"last_crash": + the summary
constexpr size_t STATUS_IDENTITY_MAX_BYTES = 320 + STATUS_LAST_CRASH_MAX_BYTES;

// `buf[0..len)` holds the product's status document. If it is a JSON object, the identity keys missing at its top level are appended before
// the closing brace, and the new length is returned (buf stays NUL terminated when there is room). The result is limited to `cap` bytes.
// Not an object, or the result would not fit: buf is untouched and `len` is returned. No allocation.
size_t statusAppendIdentity(char* buf, size_t len, size_t cap, const StatusIdentity& id);
