// TEST-ONLY firmware signing key of the example (its private half was discarded). A real device lists the public keys of its own signing
// service here, exactly as its release tooling names them (key id + key version): see the esp-fleet-ota docs.
#pragma once
#include <cstddef>
#include <cstdint>
#include "fota_signature.h"

inline const char kExampleKeyPem[] =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE3jxrCT4RVv2k/cuukLwIR3bjBVhH\n"
    "Z7pv1rco2yYSPuWErn7Seqv60Chv1u6rtgAVoVU6Q17vp3jEinilGOJxcw==\n"
    "-----END PUBLIC KEY-----\n";
inline const fota::TrustedKey kExampleKeys[] = {
    {"example-test-only", 1, (const uint8_t*)kExampleKeyPem, sizeof(kExampleKeyPem) - 1},
};
