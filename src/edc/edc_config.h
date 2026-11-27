// Compile-time knobs of esp-device-core. Every value has a default here; a product overrides them with build flags or by providing
// its own header named "edc_user_config.h" on the include path (picked up automatically when present), for example:
//     #include "config.h"
//     #define EDC_AP_WINDOW_S PRODUCT_AP_WINDOW_S
// The header is included BEFORE the defaults below, so a product value always wins. No Arduino headers.
#pragma once

#if defined(__has_include)
#if __has_include("edc_user_config.h")
#include "edc_user_config.h"
#endif
#endif

// ---- setup mode ----
#ifndef EDC_AP_WINDOW_S
#define EDC_AP_WINDOW_S 600          // how long a requested setup AP stays open
#endif
#ifndef EDC_STA_FALLBACK_S
#define EDC_STA_FALLBACK_S 180       // no WiFi after this long => open the setup AP
#endif
#ifndef EDC_BUTTON_PORTAL_MS
#define EDC_BUTTON_PORTAL_MS 5000    // hold the button this long: open the setup AP
#endif
#ifndef EDC_BUTTON_RESET_MS
#define EDC_BUTTON_RESET_MS 15000    // hold the button this long: factory reset
#endif

// ---- MQTT (heap thresholds: a TLS session needs ~34 KB of buffers plus a transient handshake peak) ----
#ifndef EDC_MQTT_BUFFER
#define EDC_MQTT_BUFFER 2048         // PubSubClient packet buffer: one allocation
#endif
#ifndef EDC_MQTT_TLS_START_BLOCK
#define EDC_MQTT_TLS_START_BLOCK 24576   // largest free block needed to START a TLS session
#endif
#ifndef EDC_MQTT_TLS_START_FREE
#define EDC_MQTT_TLS_START_FREE 72000    // total free heap needed to start TLS
#endif
#ifndef EDC_MQTT_PLAIN_START_BLOCK
#define EDC_MQTT_PLAIN_START_BLOCK 14336
#endif
#ifndef EDC_MQTT_PLAIN_START_FREE
#define EDC_MQTT_PLAIN_START_FREE 30000
#endif
#ifndef EDC_MQTT_DROP_BLOCK
#define EDC_MQTT_DROP_BLOCK 10240        // a connected session is shed below this (keep it ABOVE the MCP guard so MQTT goes first)
#endif
#ifndef EDC_MQTT_DROP_FREE
#define EDC_MQTT_DROP_FREE 20000
#endif

// ---- features ----
#ifndef EDC_MQTT
#define EDC_MQTT 1                       // 0: the runtime never starts MQTT (the class is still linked)
#endif

// ---- MCP ----
#ifndef EDC_MIN_FREE_BLOCK
#define EDC_MIN_FREE_BLOCK 8192          // MCP requests are refused (HTTP 503) below this largest free block
#endif

// ---- console log ring (edc/log_ring.h): static, not heap ----
#ifndef EDC_LOG_RING_BYTES
#define EDC_LOG_RING_BYTES 4096          // recent console lines kept for the device_logs tool (10 B per line overhead)
#endif
#ifndef EDC_LOG_LINE_BYTES
#define EDC_LOG_LINE_BYTES 256           // one stored line at most (a longer line is cut and ends in " [...]")
#endif

// ---- debug only ----
#ifndef EDC_TLS_INSECURE
#define EDC_TLS_INSECURE 0               // 1 = tunnel TLS without certificate validation. NEVER for a release.
#endif
