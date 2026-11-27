# esp-device-core

Shared runtime for ESP32-family devices (ESP32-C3 and ESP32-S3, Arduino framework on PlatformIO). It was extracted from a production device
firmware, so every part has run on real hardware:

- **Provisioning**: a settings registry, a USB console, and a WPA2 setup access point with a captive portal.
- **Gateway tunnel + on-device MCP server**: one TLS WebSocket to an MCP gateway, a JSON-RPC 2.0 server behind it, with a tool registry, streamed
  responses and a low-memory guard that refuses requests instead of crashing.
- **MQTT telemetry over TLS**: publish only, backoff, heap-based start/shed rules, and a telemetry source you implement.
- **Signed OTA**: the generic half of [esp-fleet-ota](https://github.com/huynle/esp-fleet-ota) (scheduler, queue, status, console, MCP tools) plus
  the LAN push OTA.
- **Guards**: heap watermarks, task watchdog around blocking handshakes, certificate verification on every TLS session.

A product writes only what is its own: its settings, its tools, its telemetry fields and its OTA policy. See [docs/integration.md](docs/integration.md).

```cpp
static DeviceRuntime rt(FIRMWARE_VERSION, DeviceBoard{/*button*/ 9, /*led*/ -1, 15000}, store, bootCfg, workCfg, portalCfg, hooks);
void setup() { rt.setup(); }       // hooks.build builds the product: tools, telemetry, OTA identity
void loop()  { rt.loop(); }
```

## Layout

| Path | What | Host-tested |
|---|---|---|
| `src/edc/*.h,*.cpp` | pure logic: config registry and store, console, portal, mode/LED/button, MQTT session and telemetry publisher, status identity and configuration hash (with a portable SHA-256), MCP server core, tunnel session and WebSocket codec, OTA service | yes (`pio test -e native`) |
| `src/edc/esp/` | ESP-only glue: tunnel client, MQTT client, setup AP, OTA runtime, NVS, the device runtime | no: source lints, and it builds for C3 and S3 |
| `src/edc/testing/memory_budget.h` | the memory-budget harness: a tracking allocator and a tunnel-frame collector | used by tests |
| `examples/minimal/` | a toy lamp using all of it; builds for ESP32-C3 and ESP32-S3 | build |
| `docs/` | integration, extension points, decisions | |

## Build and test

```sh
~/pio-venv/bin/pio test -e native                         # host tests, no hardware
~/pio-venv/bin/pio run -d examples/minimal -e esp32c3     # the example, one chip at a time
~/pio-venv/bin/pio run -d examples/minimal -e esp32s3
```

The host tests need no crypto library. Using the library from a product: add `lib_deps = symlink://<path>/esp-device-core` (or the git URL once a release is
pinned), plus ArduinoJson, PubSubClient and esp-fleet-ota; see [docs/integration.md](docs/integration.md).

## Status

Version 0.2.0 (adds the device identity and the configuration hash to the retained MQTT status). The API is what one production device needed; expect it to grow (device-info tool, remote settings tool, fleet hooks) behind the extension
points listed in [docs/extension-points.md](docs/extension-points.md). No hardware has been used for this repository's tests: what needs a device is
listed in [docs/integration.md](docs/integration.md#what-the-host-tests-cannot-show).

MIT licensed, see [LICENSE](LICENSE).
