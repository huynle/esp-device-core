# Using esp-device-core in a new device

This is the whole recipe. [examples/minimal/src/main.cpp](../examples/minimal/src/main.cpp) is a complete, building device that follows it.

## 1. platformio.ini

```ini
lib_deps =
    symlink://../../esp-device-core          ; or a pinned git URL
    bblanchon/ArduinoJson@^7.2.0
    knolleary/PubSubClient@^2.8
    https://github.com/huynle/esp-fleet-ota.git#<pinned commit>
lib_ldf_mode = deep+
build_flags =
    -std=gnu++17
    -DFOTA_BOARD=\"esp32-c3-devkitm-1\"       ; the PlatformIO board id, checked against the release manifest
    -I ${platformio.packages_dir}/framework-arduinoespressif32/libraries/Network/src
board_build.partitions = partitions.csv        ; two OTA slots, see examples/minimal/partitions.csv
```

Optional: a header named `edc_user_config.h` on the include path is included before the library's defaults, so a product maps its own build knobs
onto the `EDC_*` ones (AP window, button hold times, MQTT heap thresholds, `EDC_MQTT`, `EDC_TLS_INSECURE`, `EDC_MIN_FREE_BLOCK`). All of them are in
[src/edc/edc_config.h](../src/edc/edc_config.h).

## 2. Settings

Derive your config from `CoreConfig` (WiFi, gateway, MQTT, OTA and the setup PIN are already in it), override `clone`, `assignFrom` and `equals` so copies keep your fields,
and declare each field once in the registry:

```cpp
SettingDef b;
b.key = "brightness"; b.nvs_key = "bri"; b.type = SettingType::U16; b.def = "50"; b.min = 1; b.max = 100;
b.hint = "a whole number 1..100";            // "error: brightness must be a whole number 1..100"
b.get = ...; b.set = ...;                    // typed access, canonical text
b.validate = ...;                            // optional; appends "<key>: <why>" (never the value)
b.safety = false; b.secret = false; b.remote_settable = false;   // see below
deviceRegistry().add(b);
```

What this gives you without more code: `set <key> <value>` and `show` on the USB console (with your `hint` and range), the key in the portal's `/status`, validation on
`save` and in the setup portal, masking of secrets everywhere, and persistence under `nvs_key`. Keep an `nvs_key` stable forever: it is what is already in flash.

`ProductProfile` (`deviceRegistry().profile()`) names the product: `slug` (device name `<slug>-<mac4>`, default MQTT prefix `<slug>/<name>`), `product` and `board` (the
`product` and `board` keys of the retained MQTT status, see [The retained status message](#the-retained-status-message)), `portal_title`, `nvs_namespace`, an
optional `IPortalExtension` (HTML fields and their form handling) and console commands (`ConsoleCommandDef`).

`remote_settable` is the flag a future remote-settings tool will use. It defaults to **false**, `add()` refuses it on a secret or a safety setting, and
`applyRemote()` checks it again. Do not set it on anything that could harm a person or a device if an attacker with a stolen token changed it.

## 3. The tunnel and the tools

```cpp
static McpServer mcp;
mcp.setServerInfo("lamp", FIRMWARE_VERSION, "instructions for the model");
mcp.addTool({"lamp_set", "Set the lamp", "Set the brightness.", /*readOnly*/false, /*destructive*/false, /*idempotent*/true, /*openWorld*/false,
             propsFn, runFn, ctx});
rt.attachMcp(mcp, &platformInfo, EDC_MIN_FREE_BLOCK);
```

`propsFn` returns the argument schema (`propNum`, `propInt`, `propStr`, `propBoolDef`, `propObject`); the core validates arguments against it before `runFn` runs, builds
it on demand and frees it, and streams `tools/list` one tool at a time. `runFn` fills `call.doc()` and calls `call.reply(isError)`, or streams with
`call.replyStream(gen)` for a large result. Set `heapExempt` on the one tool that must still work when memory is too low to serve anything else (the tool that switches
something off). The generic OTA tools are `OtaMcpTools`.

## 4. Telemetry

Implement `ITelemetrySource` (`latestSeq`, `sampleTimeMs`, `format`) and give it to `MqttRuntime` with `MqttRuntimeHooks`; add a `statusPayload` for the retained
status document. The library decides when to publish and attaches the time; you decide the fields. `format` must not allocate. The runtime adds the device identity to your
status document; see the next section for the whole contract.

## The retained status message

`<prefix>/status` (prefix: the `mqtt_prefix` setting, default `<slug>/<device_name>`) carries one JSON object, published **retained** at QoS 0 right after every connect
and then every 10 s while connected. Fleet tools (a dashboard with a read-only account, a relay, a metrics collector) discover devices from it.

**Keys are only ever added.** A key, once published, keeps its name, its type and its meaning in every later version; nothing is renamed, retyped or removed. Consumers
must ignore keys they do not know.

How it is built: your `statusPayload` writes a JSON object; the runtime (`MqttRuntime`, from `DeviceRuntime`) appends the identity keys below before the closing brace
(`statusAppendIdentity` in `edc/device_status.h`, no allocation). A key your document already has at its top level is left as yours and not added again. If your document
plus the identity would not fit one MQTT packet, your document goes out unchanged (no identity keys); keep it within `MQTT_STATUS_PRODUCT_BUDGET` (1647 B with the default
2 KB buffer) and the identity always fits. A document that is not a JSON object is published as it is.

### Keys the runtime adds (since 0.2.0)

| Key | Type | Unit / format | Source |
|---|---|---|---|
| `device_id` | string | station WiFi MAC, lowercase hex with colons, octet 0 first: `"a0:b1:c2:d3:e4:f5"`; `""` if the platform could not read it | `PlatformInfo::wifi_mac` (`esp_read_mac`, eFuse) |
| `device_name` | string | the `device_name` setting, `[a-z0-9-]`, 1..32 | config |
| `product` | string | product slug, <= 32 characters | `ProductProfile::product`, or `ProductProfile::slug` when empty |
| `chip` | string | ESP-IDF target name: `"esp32c3"`, `"esp32s3"`, ... | `CONFIG_IDF_TARGET` |
| `board` | string | product-defined board slug, e.g. the PlatformIO board id, <= 48 characters; `""` when the product names none (the key is always present) | `ProductProfile::board` |
| `rssi` | integer | dBm; the same value as `wifi_rssi` | WiFi |
| `config_hash` | string | 64 lowercase hex characters: SHA-256 of the non-secret configuration (below) | config |

### Keys products publish

These come from the product's `statusPayload`, not from the library. They are the established fleet keys (published before 0.2.0); keep them with exactly these names
and types. The minimal example publishes all of them.

| Key | Type | Unit / format |
|---|---|---|
| `fw_version` | string | the running firmware version (semver) |
| `uptime_s` | integer | seconds since boot |
| `wifi_rssi` | integer | dBm |
| `ota` | object | `state` (string), `last_result` (string, `<kind>\|<reason>\|<version>`), `available` (string, or `null` when nothing is known) |

Anything else in the document is the product's own (the minimal example also has `fw` and `level`).

Example (from `test_device_status`, a product document plus the identity):

```json
{"fw_version":"0.4.0","uptime_s":42,"wifi_rssi":-61,"ota":{"state":"idle","last_result":"none","available":null},
 "device_id":"a0:b1:c2:d3:e4:f5","device_name":"lamp-ab12","product":"lamp","chip":"esp32c3","board":"esp32-c3-devkitm-1","rssi":-61,
 "config_hash":"99a7887d87801dc87fd16bd4046847a569039f49f3ecc9f9ebb2dc6df284669d"}
```

### The configuration hash

`config_hash` = lowercase hex SHA-256 of this text (`configCanonical()`; format version 1):

```
edc-config-v1\n
<key>:<type>:<length>:<value>\n        one line per NON-SECRET setting, in byte order of <key>
```

`<type>` is `s` (string), `b` (bool), `u8`, `u16` or `u32`; `<value>` is the setting's canonical text (bool `1`/`0`, numbers in decimal, strings as they are) and
`<length>` its length in bytes, so no string value can imitate another line. Every setting declared `secret` (WiFi, MQTT and OTA passwords, the tunnel token, the setup PIN,
and any product secret) is left out. So: the same configuration gives the same hash on every boot; any change to a non-secret setting changes it; changing only a secret
does not. It is computed from the configuration the device booted with. A firmware that registers a new setting, or changes a default, changes the hash too
(the configuration really is different). The SHA-256 is the library's own (`edc/sha256.h`), the same code on the host and on the device.

The same values are in `PlatformInfo` (`wifi_mac`, `chip`, `config_hash`, filled by `DeviceRuntime::fillPlatform`) for a device-info tool, and on the console `status`
(`id=... config=... chip=...`).

## 5. OTA

Fill `OtaProduct` (product name, the one allowed host, your trusted public keys, self-test deadline) and `OtaRuntimeInit`, and implement the policy: an `IOtaPolicy`
(`canUpdateNow`, what the unconfirmed image waits for), an `IOtaHost` (hold MQTT, WiFi state) and the esp-fleet-ota `IDeviceHooks` (`onBeforeUpdate`, `selfTest`).
Then `rt.beginOta(init)`. Release signing and publishing are the esp-fleet-ota docs. A product keeps its own self-test build flag out of every normal build.

## 6. DeviceHooks

`boardInit` (UARTs, pins), `build` (everything above), `tick` (your periodic work, first in every pass), `faulted` (LED), `beforeFactoryReset`, `beforeLanOta` (never leave an output on across
a firmware update), `statusLineMiddle` and `consoleStatusLine` (your part of the two status texts).

## What the host tests cannot show

Everything under `src/edc/esp/` needs a device: the TLS handshakes against a real server and the CA bundle, WiFi and the setup AP on real phones, NVS persistence across power loss,
USB-CDC behaviour, the watchdog around blocking handshakes, the heap with two TLS sessions, the OTA download and bootloader rollback. `test_glue_lints` pins the properties that must never
regress (certificate checks, no secret in a log line, the CA bundle on every session) by reading the source, and the example builds for both chips; that is the extent of automated coverage.
