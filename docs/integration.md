# Using esp-device-core in a new device

This is the whole recipe. [examples/minimal/src/main.cpp](../examples/minimal/src/main.cpp) is a complete, building device that follows it.

## 1. platformio.ini

```ini
lib_deps =
    symlink://../../esp-device-core          ; or a pinned git URL
    bblanchon/ArduinoJson@^7.2.0
    knolleary/PubSubClient@^2.8
    https://github.com/huynle-dev/esp-fleet-ota.git#<pinned commit>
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

`ProductProfile` (`deviceRegistry().profile()`) names the product: `slug` (device name `<slug>-<mac4>`, default MQTT prefix `<slug>/<name>`), `portal_title`, `nvs_namespace`, an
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
status document. The library decides when to publish and attaches the time; you decide the fields. `format` must not allocate.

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
