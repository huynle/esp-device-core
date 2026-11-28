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
- **Finding a board**: `identify` blinks its LED for a few seconds and prints its id and name.
- **Debugging without a cable**: a static console log ring read with the `device_logs` MCP tool (secrets masked), and a crash record in RTC memory reported
  after the next boot as `last_crash`.

| Feature | What a product gets | Since |
|---|---|---|
| Settings registry, USB console, setup AP | `SettingDef` once: console `set`/`show`, portal, validation, masking, NVS | 0.1.0 |
| Gateway tunnel + MCP server | tool registry, streamed replies, low-memory guard | 0.1.0 |
| MQTT telemetry and retained status | TLS, backoff, heap rules; identity keys and `config_hash` added to the status | 0.1.0 / 0.2.0 |
| Signed OTA | scheduler, console and MCP tools on top of esp-fleet-ota | 0.1.0 |
| Console log ring + `device_logs` | the last ~4 KB of console lines over MCP, polled with `since`, no secret ever stored | 0.3.0 |
| Crash record | panic / watchdog cause, PC, registers, backtrace after the next boot: `last_crash` in platform info, console `status`, MQTT status | 0.3.0 |
| OTA `dev` channel, rejected versions, `force` | `dev` only when the product opts in (`allow_dev_channel`); `ota_update` `force` retries a version that failed here; rejected list in `ota_status` | 0.4.0 |
| OTA TX power | WiFi TX power lowered during an OTA download (`ota_tx_power_dbm`, default 11 dBm) and restored afterwards: a mitigation for weak supplies | 0.5.0 |
| `identify` | MCP tool + console command: a non-blocking blink of the board's LED (single colour or WS2812) to find the unit, with its id and name on the console | 0.5.0 |
| `ota_status` identity | `device_id` (the MAC) and `device_name` first in `ota_status`, so a fleet tool checks which unit answers before it installs | 0.5.1 |
| Remote settings | `config_get` (every setting, secrets only set/unset, running and saved hash) and `config_set` (approved non-secret, non-safety keys, all or nothing, hash-guarded, no reboot) | 0.7.0 |

A product writes only what is its own: its settings, its tools, its telemetry fields and its OTA policy. See [docs/integration.md](docs/integration.md).

```cpp
static DeviceRuntime rt(FIRMWARE_VERSION, DeviceBoard{/*button*/ 9, /*led*/ -1, 15000}, store, bootCfg, workCfg, portalCfg, hooks);
void setup() { rt.setup(); }       // hooks.build builds the product: tools, telemetry, OTA identity
void loop()  { rt.loop(); }
```

## Layout

| Path | What | Host-tested |
|---|---|---|
| `src/edc/*.h,*.cpp` | pure logic: config registry and store, console, portal, mode/LED/button, MQTT session and telemetry publisher, status identity and configuration hash (with a portable SHA-256), MCP server core, tunnel session and WebSocket codec, OTA service, console log ring and `device_logs`, crash record, OTA TX power guard, identify (blink pattern, LED frame, tool) | yes (`pio test -e native`) |
| `src/edc/esp/` | ESP-only glue: tunnel client, MQTT client, setup AP, OTA runtime, NVS, the log ring's mutex and `edcLog()`, the panic hook, the device runtime | no: source lints, and it builds for C3 and S3 |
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

Version 0.5.1: `ota_status` names the answering device (`device_id`, `device_name`) for the fleet's identity check, and esp-fleet-ota is pinned to
ecf7793. 0.5.0: the WiFi TX power is lowered during an OTA download (`ProductProfile::ota_tx_power_dbm`, default 11 dBm, 0 = off) and the
`identify` tool / console command blinks the board's LED (`DeviceBoard::ledKind`: active high, active low or WS2812). 0.4.0 (esp-fleet-ota 80a45a7: the `dev` OTA channel behind a build-time product opt-in, the rejected-version list in `ota_status`, and an optional
`force` on `ota_update` / `ota update <version> force`; the example pins the PlatformIO platform to 55.03.312, and products should too). 0.3.0 added the
console log ring with the `device_logs` tool and the crash record `last_crash` (products add `-Wl,--wrap=esp_panic_handler` to their build flags). 0.2.0 added the device identity and the configuration hash to the retained MQTT status. The API is what one production device needed; expect it to grow (device-info tool, remote settings tool, fleet hooks) behind the extension
points listed in [docs/extension-points.md](docs/extension-points.md). No hardware has been used for this repository's tests: what needs a device is
listed in [docs/integration.md](docs/integration.md#what-the-host-tests-cannot-show).

MIT licensed, see [LICENSE](LICENSE).
