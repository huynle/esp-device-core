# Using esp-device-core in a new device

This is the whole recipe. [examples/minimal/src/main.cpp](../examples/minimal/src/main.cpp) is a complete, building device that follows it.

## 1. platformio.ini

```ini
platform = https://github.com/pioarduino/platform-espressif32/releases/download/55.03.312/platform-espressif32.zip
lib_deps =
    symlink://../../esp-device-core          ; or a pinned git URL
    bblanchon/ArduinoJson@^7.2.0
    knolleary/PubSubClient@^2.8
    https://github.com/huynle/esp-fleet-ota.git#ecf779377e5a232b3ecf6b68fea16140a3db7100   ; the same commit esp-device-core pins
lib_ldf_mode = deep+
build_flags =
    -std=gnu++17
    -DFOTA_BOARD=\"esp32-c3-devkitm-1\"       ; the PlatformIO board id, checked against the release manifest
    -Wl,--wrap=esp_panic_handler              ; lets the Arduino core call the runtime's panic hook (the crash record, below)
    -I ${platformio.packages_dir}/framework-arduinoespressif32/libraries/Network/src
board_build.partitions = partitions.csv        ; two OTA slots, see examples/minimal/partitions.csv
```

**Pin the platform** to an exact release, as above, never `.../releases/download/stable/...`: that URL moves, and the release it points to since
61.04.00 no longer ships `mbedtls/sha256.h`, which esp-fleet-ota's verifier includes, so an unpinned product stops building without any change of its own.
55.03.312 is the release this library and its example are built with.

**Pin esp-fleet-ota to the same full commit** as esp-device-core's own `library.json` (currently `ecf779377e5a232b3ecf6b68fea16140a3db7100`). A different
commit or a short hash makes PlatformIO install a second copy, and the two copies' sources then compete in the link. Check
`.pio/libdeps/<env>/`: exactly one `esp-fleet-ota` directory.

Without `-Wl,--wrap=esp_panic_handler` the firmware still builds and runs, but a crash is then reported from the reset reason only (no PC, no
backtrace); see [The crash record](#the-crash-record-last_crash). Check a built firmware with `nm firmware.elf | grep __wrap_esp_panic_handler`: the symbol is
only there when the flag is active.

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

A product **secret** string setting should also set `ref` (`b.ref = [](const CoreConfig& c) { return &L(c).api_key; };`): the console log ring masks every secret
value before it stores a line, and with `ref` it reads the value without allocating. Without `ref` it reads it through `get` (one small allocation per logged line); if
that read fails (out of memory), the line is replaced by `[log line dropped: a secret could not be read to mask it]` rather than stored unmasked.

`ProductProfile` (`deviceRegistry().profile()`) names the product: `slug` (device name `<slug>-<mac4>`, default MQTT prefix `<slug>/<name>`), `product` and `board` (the
`product` and `board` keys of the retained MQTT status, see [The retained status message](#the-retained-status-message)), `portal_title`, `nvs_namespace`, an
optional `IPortalExtension` (HTML fields and their form handling) and console commands (`ConsoleCommandDef`).

`remote_settable` is the flag `config_set` uses (see [Remote settings](#remote-settings-config_get-and-config_set-since-070)). It defaults to **false**,
`add()` refuses it on a secret or a safety setting, and `applyRemote()` checks it again. Do not set it on anything that could harm a person or a device if
an attacker with a stolen token changed it. `requires_reboot = false` on a remote-settable setting means `config_set` also writes it into the running
(boot) configuration at once, so the product must read that field live; leave it `true` when the product reads it only at boot. `remote_choices`
("a|b|c", Str only) limits what a remote caller may set; the console is not limited by it.

## 3. The tunnel and the tools

```cpp
static McpServer mcp;
mcp.setServerInfo("lamp", FIRMWARE_VERSION, "instructions for the model");
mcp.addTool({"lamp_set", "Set the lamp", "Set the brightness.", /*readOnly*/false, /*destructive*/false, /*idempotent*/true, /*openWorld*/false,
             propsFn, runFn, ctx});
rt.attachMcp(mcp, &platformInfo, EDC_MIN_FREE_BLOCK);
```

The runtime registers `device_logs`, `identify`, `config_get` and `config_set` on the same server in `attachMcp` (see [Debugging without a cable](#debugging-without-a-cable),
[Finding a board](#finding-a-board-identify) and [Remote settings](#remote-settings-config_get-and-config_set-since-070)); do not register tools with those
names (a product tool registered first wins, and the runtime logs a warning).

`propsFn` returns the argument schema (`propNum`, `propInt`, `propStr`, `propBoolDef`, `propObject`, and since 0.7.0 `propMap` for a free-form
`{key: scalar}` object whose keys the tool checks itself); the core validates arguments against it before `runFn` runs, builds
it on demand and frees it, and streams `tools/list` one tool at a time. `runFn` fills `call.doc()` and calls `call.reply(isError)`, or streams with
`call.replyStream(gen)` for a large result. Set `heapExempt` on the one tool that must still work when memory is too low to serve anything else (the tool that switches
something off). The generic OTA tools are `OtaMcpTools`.

## 4. Telemetry

Implement `ITelemetrySource` (`latestSeq`, `sampleTimeMs`, `format`) and give it to `MqttRuntime` with `MqttRuntimeHooks`; add a `statusPayload` for the retained
status document. The library decides when to publish and attaches the time; you decide the fields. `format` must not allocate. The runtime adds the device identity to your
status document; see the next section for the whole contract.

**Memory rules of the MQTT session** (thresholds in `edc_config.h`, derivation in [D24](decisions.md)). A TLS session starts only when the largest free
block is >= `EDC_MQTT_TLS_START_BLOCK` (18432 B: one 16717 B mbedTLS record buffer plus a margin) **and** free heap is >= `EDC_MQTT_TLS_START_FREE`
(72000 B: the ~46 KB a running session holds plus the shed line plus a margin). Right before connecting, the runtime allocates and frees both record
buffers once; if the second does not fit, MQTT stays `down: low memory (no room for two 16717 B TLS record buffers; ...)` and checks again every
`EDC_MQTT_MEMORY_RECHECK_MS` (10 s), without counting a failure. A running session is shed when the largest block falls below `EDC_MQTT_DROP_BLOCK`
(10240 B) or free heap below `EDC_MQTT_DROP_FREE` (20000 B), before the MCP guard (8192 B) trips. After a shed it comes back by itself as soon as the
heap allows (no reboot); a shed after less than 10 minutes up counts as another step of the 10 s .. 5 min backoff, so a heap that cannot hold the
session costs at most one attempt every 5 minutes. The log ring keeps one line for the shed (`[mqtt] dropped: low memory (largest block .. B, free
.. B); retry in 10 s`) and one for the return (`[mqtt] resumed after a low-memory shed (largest block .. B, free .. B)`). A product with its own
mbedTLS build (different content length) sets `EDC_TLS_CONTENT_LEN`; the build fails if it is below the framework's.

## The retained status message

`<prefix>/status` (prefix: the `mqtt_prefix` setting, default `<slug>/<device_name>`) carries one JSON object, published **retained** at QoS 0 right after every connect
and then every 10 s while connected. Fleet tools (a dashboard with a read-only account, a relay, a metrics collector) discover devices from it.

**Keys are only ever added.** A key, once published, keeps its name, its type and its meaning in every later version; nothing is renamed, retyped or removed. Consumers
must ignore keys they do not know.

How it is built: your `statusPayload` writes a JSON object; the runtime (`MqttRuntime`, from `DeviceRuntime`) appends the identity keys below before the closing brace
(`statusAppendIdentity` in `edc/device_status.h`, no allocation). A key your document already has at its top level is left as yours and not added again. If your document
plus the identity would not fit one MQTT packet, your document goes out unchanged (no identity keys); keep it within `MQTT_STATUS_PRODUCT_BUDGET` (1537 B with the default
2 KB buffer since 0.3.0, 1647 B in 0.2.0: `last_crash` reserves 110 B) and the identity always fits. A document that is not a JSON object is published as it is.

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
| `last_crash` (since 0.3.0) | object or `null` | `null` unless the previous boot crashed; then `{"reason":"panic","exc":"LoadProhibited","pc":"0x42001234"}` (`exc`, `pc` may be `null`). Always present. See [The crash record](#the-crash-record-last_crash) | `crashReportSummaryJson` |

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
 "config_hash":"99a7887d87801dc87fd16bd4046847a569039f49f3ecc9f9ebb2dc6df284669d","last_crash":null}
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

The same values are in `PlatformInfo` (`wifi_mac`, `chip`, `config_hash`, `last_crash`, `last_crash_summary`, filled by `DeviceRuntime::fillPlatform`) for a device-info
tool, and on the console `status` (`id=... config=... chip=...` and `last_crash=...`).

## Debugging without a cable

### The console log ring and `device_logs`

Everything the runtime prints on the USB console (boot, WiFi, tunnel, MQTT, OTA, the 5 s status line, console replies) is also kept in a **static** ring of
`EDC_LOG_RING_BYTES` (default 4096; no heap) as whole lines, each with a sequence number. Products print through it with **`edcLog()`** (an Arduino `Print`: `print`,
`println`, `printf`) instead of `Serial`; a line printed with `Serial` directly reaches the USB console only. Rules of the ring:

- `seq` starts at 1 every boot and increases by 1 per line; `ms` is the uptime in ms when the line was logged.
- When the ring is full the oldest lines are evicted, whole. Each stored line costs its length + 10 B.
- A line longer than `EDC_LOG_LINE_BYTES` (default 256) is cut and ends in ` [...]`. Empty lines are not stored. Stored text is printable ASCII: control and non-ASCII
  bytes become `?`, a tab a space.
- **No secret ever enters the ring.** Before a line is stored, every occurrence of the current value of every setting declared `secret` (core and product) in the boot,
  console and portal configurations is replaced by `***`; a line that was cut never ends in the beginning of a secret. Values shorter than 4 characters are not searched for.
  The console `pin` reply is therefore stored as `setup pin: ***` (the USB console still shows the PIN).
- The `> ` prompt is not stored.

`device_logs` (read-only, registered by the runtime for every product):

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `lines` | integer 1..200 | 50 | at most this many lines |
| `since` | integer >= 0 | absent | only lines with `seq` > `since` |

Result (`structuredContent`, the same JSON in the text content):

```json
{"first_seq":41,"latest_seq":120,"dropped":0,"more":false,"restarted":false,
 "lines":[{"seq":119,"ms":86000,"text":"[tunnel] connected"},{"seq":120,"ms":90012,"text":"[mqtt] connecting (TLS ...)"}]}
```

- Without `since`: the newest `lines` lines, oldest first.
- With `since`: the **oldest** `lines` lines newer than `since`, oldest first; `more` is `true` when newer lines are left (call again with `since` = the last `seq`).
  `dropped` is how many lines newer than `since` were evicted before this call. A client that always passes the last `seq` it received sees every line exactly once, or
  learns exactly how many it missed.
- `since` > `latest_seq` means the device restarted (sequence numbers start again): `restarted` is `true` and the lines start at the oldest stored one.
- `first_seq` / `latest_seq` are the oldest and newest stored lines (both 0 before the first line).
- A line evicted while the reply was being streamed has `"text":null`. An out-of-range `lines` or a negative `since` is a tool error with `"code":"bad_argument"`.

The reply is streamed line by line (one line on the stack at a time): with a full ring the largest allocation is 2120 B and the peak 3.8 KB (`test_memory_budget`).

### The crash record (`last_crash`)

When the firmware panics (a CPU exception, `abort()`, a failed assert, a stack overflow, or the task / interrupt watchdog, which the runtime configures to panic), the
runtime's panic hook writes a record into RTC memory that the startup code does not clear (`RTC_NOINIT_ATTR`): magic, layout version and size, CRC-32, the exception
text, the core, the faulting PC, the CPU's cause and address registers, up to 8 backtrace PCs, the uptime and the firmware version. No partition is used.

Lifetime: the **next boot** reads it once, first thing in `setup`, and clears it. That boot reports it until it resets; the boot after it reports nothing again.
It survives every reset that keeps power (panic, watchdog, software restart, the reset pin); **a power loss erases it**. A panic or watchdog reset without a valid record
(the hook did not run, e.g. the build flag is missing) is still reported, from the reset reason, with every other field `null`. Ordinary resets (power-on, software,
reset pin, deep sleep, brownout) report `null`.

Where it is reported during that boot:

- `PlatformInfo::last_crash` (for a device-info tool): the full object, `"null"` when none:
  `{"reason":"panic","exc":"LoadProhibited","core":0,"arch":"riscv","pc":"0x42001234","addr":"0x00000000","cause":5,"bt":["0x42001234","0x42005678"],"bt_more":false,"uptime_s":1234,"fw":"0.4.0"}`
  (at most 352 B). `reason` is this boot's reset reason (`panic`, `task-watchdog`, `interrupt-watchdog`, `other-watchdog`, ...). `arch` says how to read the registers:
  `riscv` (ESP32-C3): `pc` = MEPC, `cause` = MCAUSE (bit 31 set: an interrupt, e.g. a watchdog), `addr` = MTVAL; `xtensa` (ESP32-S3): `pc` = EPC1, `cause` = EXCCAUSE,
  `addr` = EXCVADDR. The registers are read inside the panic handler: meaningful for a CPU exception, stale for `abort()` and watchdogs. `bt`: on Xtensa the unwound
  call stack; on RISC-V a best-effort scan of the stack for code addresses. Decode with `addr2line -e firmware.elf <pc> <bt...>`. `bt_more`: the stack went on.
- `PlatformInfo::last_crash_summary` and the retained MQTT status key `last_crash`: `{"reason":...,"exc":...,"pc":...}` or `null`.
- The console `status`: `last_crash=none`, or `last_crash=panic exc=LoadProhibited core=0 pc=0x42001234 addr=0x00000000 cause=5 bt=0x...,0x... uptime=1234s fw=0.4.0`.
- One console line at boot, `[crash] the previous boot ended in a crash: ...`, so `device_logs` shows it too.

## 5. OTA

Fill `OtaProduct` (product name, the one allowed host, your trusted public keys, self-test deadline) and `OtaRuntimeInit`, and implement the policy: an `IOtaPolicy`
(`canUpdateNow`, what the unconfirmed image waits for), an `IOtaHost` (hold MQTT, WiFi state) and the esp-fleet-ota `IDeviceHooks` (`onBeforeUpdate`, `selfTest`).
Then `rt.beginOta(init)`. Release signing and publishing are the esp-fleet-ota docs. A product keeps its own self-test build flag out of every normal build.

### `ota_status`: which device answers (`device_id`, `device_name`, since 0.5.1)

The JSON of `ota_status` (and of the console `ota status`) starts with the identity of the device that answers, then the keys of earlier versions in
their old order:

```json
{"device_id":"a0:b1:c2:d3:e4:f5","device_name":"lamp-e4f5","current_version":"0.4.0","running_slot":"app0","state":"idle",
 "last_result":{"kind":"none","reason":"none","version":""},"available_version":null,"last_check":"none","progress":0,"total":0,
 "channel":"stable","auto":{"mode":"off","interval_h":24},"update_queued":false,"self_test_waiting":null}
```

`device_id` is the same value as the retained status's `device_id` (station WiFi MAC, lowercase hex with colons, octet 0 first; `""` when the platform
could not read it) and `device_name` the configured name of this boot. Why: a fleet tool that installs through the gateway calls `ota_status` first and
installs only when `device_id` equals the MAC it knows from the retained MQTT status, so a tunnel that reaches another unit than it means (a
reassigned name, a swapped board) never gets the update. `DeviceRuntime::beginOta` fills both in; a product that builds `OtaService` itself calls
`setIdentity(deviceId, deviceName)` (bounded to 17 / 32 characters; characters that would need JSON escaping are dropped). The keys are additive: a
client that ignores unknown keys sees no change. The whole status fits `OTA_STATUS_JSON_MAX` (1024 B; the tested worst case, every field at its
longest with 8 rejected versions and a 32-character name, is about 860 B), up from 768 B in 0.5.0.

### Channels: stable, beta and the opt-in dev

`ota_channel` selects the manifest `https://<host>/<product>/<chip>/<channel>/manifest.json`. `stable` (the default) and `beta` are always selectable.
`dev` (since 0.4.0) is for bench and development builds and only exists when the **product opts in at build time**:

```cpp
#if defined(MYDEVICE_BENCH_BUILD)                    // a build flag of the product's bench environment only
deviceRegistry().profile().allow_dev_channel = true; // before rt.setup()
#endif
```

`allow_dev_channel` is false by default, and a production build refuses `dev` everywhere: the console (`set ota_channel dev` answers "not available in this
build"), validation (`ota_channel: must be stable or beta`), and the boot: a "dev" stored in NVS (e.g. by a bench build flashed earlier) is replaced by
`stable` for that boot, with the console line `[config] warning: stored ota_channel 'dev' is not available in this build; using stable`; the unit boots
normally and NVS is not rewritten until the next save. The setup portal never sets the channel. A bench build may also trust an extra dev signing key
(esp-fleet-ota docs, D24); a production build must not.

### Rejected versions and `force`

esp-fleet-ota remembers a version whose installed image failed its self-test or was rolled back (at most 8). A later check that finds that version again
answers `rejected` instead of offering it, so the device does not loop through download, reboot and rollback, and auto-install never forces. The list is in
`ota_status` and the console `ota status` as `"rejected":["0.4.1",...]` (oldest first; the key only when the list is not empty; the status always fits `OTA_STATUS_JSON_MAX`, 1024 B).

To retry such a version on purpose:

- MCP: `ota_update {"version":"0.4.1","force":true}`. `force` is an optional boolean, default false, description "retry a version that previously failed
  its self-test or rolled back on this device". The reply carries `"forced":true` when it started.
- Console: `ota check force` names the rejected version the server offers (`rejected_offer`, when it is the only remembered version newer than the
  running one), and `ota update <version> force` installs it.

A forced update still installs only what the server offers: it runs a check first, accepts the version only when that check offered it (normally, or as
`rejected`), and the library's own forced re-check refuses anything but the exact manifest version. `force` skips only the `rejected` refusal; every other
check (signature, product, chip, board, channel, newer, anti-downgrade floor, host) and the product's `canUpdateNow` still apply. Replies with code `rejected`
also carry a `hint` with this explanation.

What a product changes for 0.4.0: nothing, unless it wants `dev` (set `allow_dev_channel` in its bench build) or implements the interfaces itself:
`IOtaApi::check(bool force)` / `update(const char*, bool force)` and `IOtaEngine::update(const char*, bool force)` gained the flag, and a console host that
should accept `force` overrides `IConsoleHost::otaCommand(sub, arg, force)` (the two-argument form still serves plain commands). An MCP client that
validates schemas sees one new optional property on `ota_update`.

### Lower WiFi TX power during the download (`ota_tx_power_dbm`, since 0.5.0)

While a pull OTA download and its verification run, the runtime lowers the WiFi TX power to `ProductProfile::ota_tx_power_dbm` (default **11**
dBm) and puts the previous value back when the download ends without a reboot: failure, timeout, a refusal inside the library, any state that
is no longer downloading / verifying. After a successful download it stays low until the reboot (which resets the radio). It reads the current
power first (`esp_wifi_get_max_tx_power`) and restores exactly that; it never raises the power (a product already at or below the value keeps
its own), and it changes nothing when the power cannot be read. The value is mapped to the highest Arduino `WIFI_POWER_*` level not above it,
within 2..21 dBm (14 gives 13, 10 gives 8.5). **0 switches it off.** Console lines (also in `device_logs`):

```
[ota] wifi tx power 11 dBm for the download (was 19.5 dBm)
[ota] wifi tx power restored to 19.5 dBm
```

Why: a unit on a weak 5 V rail can wedge (no reset, no network) during a long download, when the radio's current peaks pull the supply down;
less TX power means smaller peaks. This is a **mitigation, not a substitute for an adequate supply**: a board that browns out under load
will still misbehave elsewhere. A lower power also means less range; a unit at the edge of its access point may download more slowly or fail
(it then retries like any failed download). The LAN push OTA (ArduinoOTA) is not covered.

```cpp
deviceRegistry().profile().ota_tx_power_dbm = 8;    // before rt.setup(); 0 = leave the power alone
```

## 6. DeviceHooks

`DeviceBoard` describes the board to the runtime: `buttonPin` (active low, -1 none), `ledPin` (-1 none), `watchdogMs`, and since 0.5.0
`ledKind`: `LedKind::ActiveHigh` (the default, so `DeviceBoard{9, 2, 15000}` keeps its meaning), `LedKind::ActiveLow`, or `LedKind::Ws2812` (an
addressable RGB LED, written with the Arduino core's `rgbLedWrite`; the runtime never calls `pinMode` on it). The ESP32-C3-DevKitM-1 has a WS2812
on GPIO 8, the ESP32-S3-DevKitC-1 on GPIO 48 (GPIO 38 on its v1.1): `DeviceBoard{9, 8, 15000, LedKind::Ws2812}`. The runtime drives that LED
(status pattern; on a WS2812 "on" is a dim white) and the `identify` blink over it, and writes it only when the frame changes.

`boardInit` (UARTs, pins), `build` (everything above), `tick` (your periodic work, first in every pass), `faulted` (LED), `beforeFactoryReset`, `beforeLanOta` (never leave an output on across
a firmware update), `statusLineMiddle` and `consoleStatusLine` (your part of the two status texts).

## Provisioning over USB (`provision`, since 0.6.0)

A flash page (or any script) sets a freshly flashed unit up in **one console line** over the same USB serial port, instead of a person typing
`wifi`, `gateway`, `token`, `mqtt` and `save`. Secrets travel from the browser to the chip only: the reply never contains a setting's value, the
log ring stores the line as `provision ***`, and the console never echoes input. Typical use: flash, wait for the `> ` prompt, send the line,
read one JSON reply line, then reboot (or ask for it with `"reboot":true`).

**Request** - one line, at most 1024 characters (every other console line stays at 256), terminated by `\n`:

```
provision {"provision_v":1,"wifi_ssid":"Home Net","wifi_pass":"...","gateway_host":"gateway.example.com","gateway_port":443,"tunnel_token":"mgt_...","mqtt_enabled":true,"mqtt_host":"mqtt.example.com","mqtt_port":8883,"mqtt_user":"lamp-e4f5","mqtt_pass":"...","device_name":"lamp-e4f5","ota_channel":"stable","reboot":true}
```

- `provision_v` (required) must be `1`. A later, incompatible format gets a new number; a device answers `bad_request` to one it does not speak.
- Every other key is a console setting (`set <key>`): the core keys (`device_name wifi_ssid wifi_pass gateway_host gateway_port gateway_auth
  tunnel_token mqtt_enabled mqtt_host mqtt_port mqtt_tls mqtt_user mqtt_pass mqtt_prefix ota_password ota_auto ota_interval_h ota_channel`) and
  the product's own console-settable keys. Each value is parsed exactly like `set` (same ranges and choices; `ota_channel` `dev` only on a bench
  build). Values may be JSON strings, whole numbers or `true`/`false` (`"8883"` and `8883`, `"on"` and `true` are the same). Keys you leave out
  keep their saved value. `setup_pin` can never be set.
- `reboot` (optional, default `false`): reboot 300 ms after a successful save. Never reboots when nothing was saved.
- **All or nothing.** The request starts from the *saved* configuration (unsaved console edits are dropped, see `discarded_unsaved`), applies
  every key, validates the result as a whole and saves it in one write. Any refused key, failed validation or flash error: nothing changes.
- A product may refuse provisioning right now (`DeviceHooks::provisionRefusal`, e.g. `output_on` on a power supply).

**Reply** - one JSON line (a page should read lines until it finds one starting with `{"provision_v":`; boot and log lines may come first):

```json
{"provision_v":1,"ok":true,"saved":true,"errors":{},"missing":[],"device_id":"a0:b1:c2:d3:e4:f5","device_name":"lamp-e4f5","config_hash":"<64 hex>","discarded_unsaved":false,"rebooting":true,"code":"saved"}
{"provision_v":1,"ok":false,"saved":false,"errors":{"gateway_port":"gateway_port must be a number 1..65535","wifi_power":"unknown key"},"missing":[],"device_id":"a0:b1:c2:d3:e4:f5","device_name":"psu-e4f5","code":"invalid","detail":"nothing was saved"}
```

| `code` | `ok` | Meaning |
|---|---|---|
| `saved` | true | stored; `missing` lists what setup still needs (`wifi_ssid`, `gateway_host`, `tunnel_token`): non-empty = the unit stays in setup mode |
| `invalid` | false | one or more keys refused: `errors` maps each key to a reason (never the value); nothing saved |
| `bad_request` | false | not a JSON object, no or unknown `provision_v`, `reboot` not a boolean; `detail` says which |
| `device_refused` | false | the product refuses now; `detail` is its reason |
| `store_failed` | false | the flash write failed; nothing saved |

`device_id` is the WiFi MAC (`ota_status` and the retained status use the same id), so a page can check it talks to the board it means.
`config_hash` is the hash of the saved configuration, i.e. the `config_hash` the unit reports in its status after the reboot (non-secret settings
only, see "The configuration hash"). `device_name` is the saved name (after a successful save, the new one).

## Finding a board (`identify`)

`identify` (MCP tool, registered by the runtime for every product, since 0.5.0) and the console `identify [seconds]` make a board findable on a
bench or in a cabinet: the LED blinks three fast blinks then a pause (120 ms steps, a 1.2 s cycle; white on a WS2812) for `seconds`, without
blocking the loop, and the console prints `[identify] <device_id> <device_name> for <n> s` (in `device_logs` too). A second call restarts the
time from its own `seconds`; afterwards the LED shows the runtime's normal pattern again. It changes no setting and no output except the LED, and
is annotated `readOnlyHint: true`, `openWorldHint: false`, so a gateway can treat it as safe.

| Argument | Type | Default | Meaning |
|---|---|---|---|
| `seconds` | integer 1..60 | 10 | how long to blink |

```json
{"blinking":true,"seconds":10,"led_kind":"ws2812","device_id":"a0:b1:c2:d3:e4:f5","device_name":"lamp-e4f5"}
{"blinking":false,"reason":"no LED on this board","device_id":"a0:b1:c2:d3:e4:f5","device_name":"lamp-e4f5"}
```

`led_kind` is `active_high`, `active_low` or `ws2812`. A board without an LED (`ledPin` -1) is not an error: it answers the second form and still
prints the console line (with ` (no LED on this board)`), so the unit can be found by its console. `seconds` out of range is a tool error with
`"code":"bad_argument"` (a wrong type is refused by the core, -32602); the console answers `error: identify seconds must be a whole number 1..60`.
The reply is a few small keys (largest allocation 1544 B, peak 2.2 KB in `test_memory_budget`). The blink runs from the runtime's loop: a product
whose `tick` blocks for long makes it stutter, like the status LED.

### What a product changes for 0.5.0

Nothing is required. To get the new behaviour on purpose: describe the LED in `DeviceBoard` (`ledPin` and, for a WS2812 or an active-low LED,
`ledKind`; without an LED `identify` still answers and prints the line), and set `ProductProfile::ota_tx_power_dbm` if 11 dBm does not suit the
board (0 keeps the power untouched during downloads). A product that already lights a WS2812 itself should hand the pin to the runtime instead
of writing it in `tick`, or the two writers fight. A console host that implements `IConsoleHost` itself overrides `identifyCommand(hasSeconds, seconds)`;
the default answers `error: identify not available`.

### What a product changes for 0.5.1

Pin esp-fleet-ota to `ecf779377e5a232b3ecf6b68fea16140a3db7100` (same code as 80a45a7, plus the dev public key file), the commit esp-device-core now
pins, so exactly one copy is installed. Nothing else: `ota_status` gains `device_id` / `device_name` by itself through `beginOta`. A console host or
tool of its own that formats the OTA status sizes its buffer with `OTA_STATUS_JSON_MAX`.

## Remote settings (`config_get` and `config_set`, since 0.7.0)

Registered by the runtime for every product (D25). `config_get` is read-only (`readOnlyHint: true`, no arguments). `config_set` writes
(`readOnlyHint: false`, `destructiveHint: true`, `idempotentHint: false`, `openWorldHint: false`); a gateway should ask its owner before every
call. Neither ever returns a secret's value, and neither reboots.

Which configuration: values and `config_hash` are those of the **running** configuration (the one this boot uses; `config_hash` equals the retained
status's `config_hash`). The **saved** configuration (flash, what the next boot uses) is read from the store each call: `saved_config_hash`,
`restart_pending` (saved differs from running, secrets included) and, per setting whose saved value differs, `pending`.

```json
{"device_id":"a0:b1:c2:d3:e4:f5","device_name":"lamp-e4f5","source":"running","config_hash":"5910...53fe","saved_config_hash":"eda9...08d2",
 "restart_pending":true,"settings":[
  {"key":"wifi_pass","type":"string","value":"set","remote_settable":false,"secret":true,"safety":false,"requires_reboot":true},
  {"key":"mqtt_host","type":"string","value":"","pending":"broker.example.com","remote_settable":true,"secret":false,"safety":false,"requires_reboot":true,"hint":"a host name or dotted IPv4 address"},
  {"key":"mqtt_port","type":"u16","value":8883,"remote_settable":true,"secret":false,"safety":false,"requires_reboot":true,"hint":"a number 1..65535","min":1,"max":65535},
  {"key":"ota_channel","type":"string","value":"stable","remote_settable":true,"secret":false,"safety":false,"requires_reboot":true,"hint":"stable or beta","choices":["stable","beta"]},
  ...]}
```

Every registered setting is listed in registry order. `type` is `string`, `bool`, `u8`, `u16` or `u32`; numbers carry `min`/`max`; a secret's
`value` (and `pending`) is only `"set"` or `"unset"`; a string value longer than 256 bytes is cut (`"truncated": true`); `choices` are the values a
remote caller may set. `saved_config_hash` is `null` when nothing is stored.

`config_set` arguments:

| Argument | Type | Meaning |
|---|---|---|
| `changes` | object, 1..16 keys of at most 32 characters | `{"<key>": <value>}`; a value is a string, a whole number or true/false (true/false only for a bool setting) |
| `expect_config_hash` | string, 64 lowercase hex | `saved_config_hash` from `config_get` (equal to `config_hash` unless a change waits for a restart) |

All or nothing: it starts from the saved configuration (with the boot's dev-channel fallback, D17), refuses when its hash is not `expect_config_hash`,
changes each key through `ConfigRegistry::applyRemote` (in request order; every key is checked so all problems are reported at once), validates the
whole result and saves it in **one** write. Settings with `requires_reboot = false` are also applied to the running configuration (`applied`; in the
core that is `ota_auto` and `ota_interval_h`, passed to `OtaService::setAuto`); the others are in `restart_required` and take effect after the next
restart. The console's and the portal's editing copies take the saved values of the changed keys (unsaved console edits of other keys stay).

```json
{"ok":true,"code":"saved","errors":{},"restart_required":["mqtt_enabled","mqtt_host"],"applied":["ota_auto"],"rebooting":false,
 "device_id":"a0:b1:c2:d3:e4:f5","device_name":"lamp-e4f5","config_hash":"eda9...08d2","running_config_hash":"5910...53fe"}
{"ok":false,"code":"invalid","errors":{"gateway_host":"this setting is not remotely changeable","ota_channel":"must be one of stable|beta (remotely)",
 "mqtt_port":"must be a number 1..65535"},"restart_required":[],"applied":[],"rebooting":false,"device_id":"a0:b1:c2:d3:e4:f5","device_name":"lamp-e4f5","detail":"nothing was changed"}
```

`config_hash` in the reply is the new saved hash (the base for the next `config_set`), `running_config_hash` the running one (what the status
publishes until the restart). Codes (every refusal is a tool error, `isError: true`, and changes nothing):

| Code | When |
|---|---|
| `saved` | saved; see `applied` / `restart_required` |
| `unchanged` | every value was already the saved one; nothing written (`ok: true`) |
| `invalid` | a key is unknown, not remote-settable (every secret, every safety setting, `gateway_*`, `tunnel_token`, `mqtt_tls`, `mqtt_user`, `device_name`, `mqtt_prefix`, `setup_pin`, `wifi_*`, `ota_password`), has a bad value or type, or the whole configuration does not validate; `errors{key: reason}`, never the value |
| `config_changed` | the saved configuration is no longer `expect_config_hash` (`config_hash` names the current one); read it again |
| `busy` | an OTA update is queued, downloading, verifying, rebooting or waiting for its self-test (`detail: ota_in_progress`) |
| `bad_request` | `expect_config_hash` not 64 lowercase hex, `changes` empty, more than 16 keys, or a key longer than 32 characters |
| `store_failed` | the saved configuration could not be read or written |

Core keys a remote caller may change: `mqtt_enabled`, `mqtt_host`, `mqtt_port`, `ota_auto` (off, check, install; applied at once), `ota_interval_h`
(1..8760; applied at once) and `ota_channel` (**stable or beta only**, also on a bench build whose console allows `dev`). A product opts its own
settings in with `remote_settable`. The console logs `[config] config_set saved: <keys>; restart needed for: <keys>` (names only).

Memory (`test_memory_budget`): `config_get` streams one setting at a time and holds one copy of the saved configuration: core plus 4 product settings,
largest allocation 2120 B (the tunnel's frame buffer, as for `device_logs`), peak 6.3 KB (2.0 KB of it the copy); with 40 product strings of 300 B
the peak is the 14 KB copy plus the same 4.6 KB. `config_set` holds the saved base, the working copy and `applyRemote`'s transient copy, plus the
request: 4 changes on the small product, largest allocation 1544 B, peak 6.8 KB. Keep a product's configuration small: on a C3 with about 37 KB free
next to two TLS sessions, `config_set` costs about three copies of it plus 4 KB.

### What a product changes for 0.7.0

Nothing is required: `config_get` / `config_set` appear by themselves through `attachMcp`, and only the core keys above are remote-settable. To let a
remote caller change a product setting, set `remote_settable = true` (never on a secret or safety setting; `add()` refuses) and, if the product
reads the field live, `requires_reboot = false`. A gateway policy should treat `config_get` as read-only and ask the owner for every `config_set`.
A console host of its own (not `DeviceRuntime`) that wants the console to keep remote changes calls `Console::adoptSaved` from `ConfigToolsHooks::saved`.

## What the host tests cannot show

Everything under `src/edc/esp/` needs a device: the panic hook really being called (the `--wrap` flag) and the registers it reads, the RTC no-init record
surviving a panic, a task-watchdog and an interrupt-watchdog reset on each chip (and being gone after a power cycle), the log mutex with other tasks printing, the TLS handshakes against a real server and the CA bundle, WiFi and the setup AP on real phones, NVS persistence across power loss,
USB-CDC behaviour, `config_set` writing NVS and the live OTA schedule change on a unit, the watchdog around blocking handshakes, the heap with two TLS sessions (and whether a session really fits at the D24 start thresholds), the OTA download and bootloader rollback, the TX power really changing during a download (and the restore line after a failed one), whether a lower
TX power actually keeps a unit on a weak supply alive, and the LED itself (the WS2812 colour and timing through `rgbLedWrite`, the pin numbers of each dev kit, an active-low LED). `test_glue_lints` pins the properties that must never
regress (certificate checks, no secret in a log line, the CA bundle on every session) by reading the source, and the example builds for both chips; that is the extent of automated coverage.
