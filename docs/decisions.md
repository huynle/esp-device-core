# Design decisions

Short records of what was decided while extracting this library from a production firmware, and why. Newest at the bottom.

## D1. One registry declares every setting
Before: a config struct, a console `set` branch, a portal parser, a renderer, an NVS reader and an NVS writer each knew every field, so a new field touched six files.
Now a `SettingDef` declares it once and the console, portal status, validation, masking and NVS mapping are driven from the list. **Trade-off:** typed access goes through
`get`/`set` function pointers returning canonical text, which is slower than a field access (irrelevant here) and costs a few KB of flash. **Rejected:** a key/value map as the config
type (every existing test and caller touches typed fields), and macros (no way to check a declaration at registration time).

## D2. `CoreConfig` base class with virtual clone / assign / equals
A product's fields must survive the copies the console and portal make before they validate. Inheritance with three virtuals keeps the product's own typed fields, keeps its tests
untouched, and avoids a template on the console. **Rejected:** a type-erased `ext` map (each product field would be a string at every use).

## D3. NVS keys are part of the registry, and are frozen
`nvs_key` is declared per setting and must be 1..15 characters and unique; `ver` is reserved for the schema marker. Load keeps the legacy rules (a missing TLS flag is derived from the
port; keys a firmware never wrote take their defaults) and save keeps the "remove the marker first, write it last" order, so a power cut leaves no configuration instead of half of one.
A test loads the exact flash image a shipped firmware wrote and checks that saving writes it back identically.

## D4. `remote_settable` defaults to false and is enforced twice
A setting a remote caller may change is a safety decision, so it is opt-in per setting, refused at registration for secrets and safety settings, and checked again where it is
used. Both enforcement points have mutation tests (11 mutants, all killed).

## D5. Tools are registered, schemas are built on demand
The registry stores a `ToolDef` (pointers) per tool, about 100 bytes on the host. The schema is a function the core calls for `tools/list` (one tool at a time, freed after each) and
for validating one call. This keeps the response budget of the original firmware (largest allocation 2 KB, peak under 16 KB for a 40-tool `tools/list`) however many tools a
product registers.

## D6. The heap-guard exemption belongs to the tool
The original firmware let exactly one tool, the one that switches the output off, through when memory is too low to serve anything else. That is now `ToolDef::heapExempt`, so the
exemption is visible where the tool is defined and cannot be applied to a tool by name from elsewhere.

## D7. Telemetry is a source, not a ring
The publisher needs a sequence, a sample time and a formatter. Everything else (a sample ring, the field set, the number formatting) is the product's. The publisher keeps what
is generic: send only the newest sample, never mark a payload as sent unless it fit, time only when the clock is valid.

## D8. The glue is library classes; the runtime owns the loop
`DeviceRuntime` runs setup and loop; the product hands it hooks. **Trade-off:** one big class for the generic loop, in return for a product `main.cpp` of about 100 lines. The glue cannot
run on the host, so its safety properties are pinned by source lints (`test_glue_lints`) and by building the example for both chips.

## D9. TLS is verified everywhere; the debug switch exists once
All sessions use the CA bundle and the host name. `EDC_TLS_INSECURE` can switch certificate checking off for the **tunnel** only, in one function, behind a build flag that defaults to 0.
A lint fails if `setInsecure` appears anywhere else.

## D10. Names
The base64 header is `edc/base64.h`, not `base64.h`: the Arduino core ships a `base64.h` that HTTPClient includes, and a header with that name shadows it (the build fails with `base64 has not been declared`). Every library header lives under `edc/`.

## D11. The runtime adds the identity to the product's status document
Fleet tools need to know which device a retained status message is from (`device_id`, `device_name`, `product`, `chip`, `board`, `rssi`, `config_hash`) on every device,
including products already in the field. The status document is the product's, so the runtime appends the identity keys to whatever JSON object `statusPayload` wrote: a scan
of the top-level keys and an append before the closing brace, no parse and no allocation. A key the product already has stays the product's; when the result would not fit one
packet, the product's document goes out unchanged, so an existing consumer never loses what it had. **Rejected:** parsing and re-serialising with ArduinoJson (a second
document per publish on a fragmented heap), and an opt-in helper each product must call (existing products would publish nothing new). `board` is always present (`""` when the
product names none) so a consumer never has to tell a missing key from an empty one.

## D12. A portable SHA-256 for the configuration hash
`config_hash` must be computable in native tests exactly as on the device. The library has no crypto dependency on the host (esp-fleet-ota uses OpenSSL there and mbedTLS on the
device), so `edc/sha256.h` is a small FIPS 180-4 implementation used on both, checked against the standard vectors. It hashes public data only. The canonical text is
versioned (`edc-config-v1`), sorted by key, type-tagged and length-prefixed, and streamed into the hash (about 70 B peak allocation, measured in `test_memory_budget`).

## D13. The console log ring is static, holds whole lines, and is masked on the way in
Devices in the field have no cable, so the recent console output is kept on the device and read over the tunnel (`device_logs`). The ring is a static array
(`EDC_LOG_RING_BYTES`, 4 KB) of whole lines with a sequence number and an uptime stamp: a fragmented heap cannot take it away, and its cost shows up in the build's
static RAM (about the ring size: +4.7 KB on both chips, including the line buffer, the mutex and the crash report copy). The oldest lines are evicted whole, so a
reader never sees half a line; a long line is cut with a marker instead of evicting many short ones. Text is stored as printable ASCII so streaming it as JSON
needs only two escapes.
No secret may enter it, whatever a caller printed: the scrubber replaces the current value of every setting declared `secret` in the boot, console and portal
configurations before a line is stored (driven by the registry's `secret` flag, so product secrets are covered too), and a cut line never ends in the start of a
secret. Logging must keep working when the heap is exhausted (that is when the most important lines are printed), so the scrubber reads core secrets through the new
`SettingDef::ref` (no allocation, measured) and drops a line it could not check rather than store it unchecked. A source lint keeps every glue print on `edcLog()`.
**Rejected:** a heap ring (lost exactly when memory is short), masking at each print site only (one missed call site leaks; the lint and the scrubber now both
stand), hooking `esp_log`/`ets_printf` (the Arduino core's own messages would need a vprintf hook on every chip and are not needed for the runtime's lines), and
storing raw bytes (a partial UTF-8 sequence or a control byte would make the JSON invalid).

## D14. `device_logs` is a polling contract, not a stream
MCP over the tunnel is request/response, so following the log is polling: `since=<last seq>` returns the oldest lines after it, `more` says another page is waiting, and
`dropped` counts the lines evicted before the client read them, so a client either sees every line once or knows exactly how many it missed. A `since` beyond the newest
line means the device restarted (sequence numbers start at 1 every boot). The reply is streamed one line at a time from the ring (the core calls the generator twice, for
the text and the structured content; both read the same seq range), so its memory does not depend on the ring size: largest allocation 2120 B, peak 3.8 KB.
**Rejected:** a cursor kept on the device (state per client), timestamps as the cursor (not unique, not monotonic across an SNTP step).

## D15. The crash record: the Arduino core's panic hook, RTC no-init memory, no partition
The record must be written by code that runs during a panic and must survive the reset without flash: it lives in `RTC_NOINIT_ATTR` memory (124 B, sealed with magic,
layout version, size and CRC-32, so the garbage after a power-on is never read), and it is written from Arduino-ESP32 3.x's `set_arduino_panic_handler`, which the core
calls from inside ESP-IDF's panic handler with the exception text, the PC and a backtrace, for exceptions, `abort()`, asserts and both watchdogs (the runtime configures
the task watchdog to panic). The core only calls it when the firmware is linked with `-Wl,--wrap=esp_panic_handler`, which the stock Arduino build does not pass, so
products add that flag. The runtime reads the CPU cause and address registers itself (MCAUSE/MTVAL on RISC-V, EXCCAUSE/EXCVADDR on Xtensa). The record is read once at the next boot and
cleared; that boot reports it. A panic or watchdog reset with no valid record is still reported, from the reset reason.
**Rejected:** `esp_register_shutdown_handler` (ESP-IDF runs shutdown handlers on `esp_restart()` only, never on a panic); defining our own
`__wrap_esp_panic_handler` (the Arduino core already defines it: duplicate symbol); the ESP-IDF core dump (needs a coredump partition: no partition table changes);
detecting the missing flag at run time (any reference to `__wrap_esp_panic_handler` keeps the core's wrapper, which then fails to link without the flag; `nm` on the
ELF tells instead); adding the flag from the library's `library.json` (build flags there do not reach the final link, and a script that changes the product's link
silently was judged worse than one visible line in its `platformio.ini`).

## D16. The retained status carries a crash summary, not the whole record
`last_crash` is added through the identity path of D11 (always present, `null` when there was no crash), and its bound joins `STATUS_IDENTITY_MAX_BYTES`. The full
record (registers and backtrace, up to 352 B) would have cut the product's budget from 1647 B to about 1280 B, below what at least one product in the field publishes
in its worst case, and 0.2.0 promised a product at least 1.5 KB. So the status gets a summary (`reason`, `exc`, `pc`; at most 96 B), which says *that* a device
crashed and roughly where, and the full record is in `PlatformInfo::last_crash`, on the console `status` and in the boot line that `device_logs` returns. The product
budget is now 1537 B. **Rejected:** a separate, best-effort append after the identity (the identity would no longer be the one all-or-nothing contract).

## D17. The dev channel is a build-time product opt-in
esp-fleet-ota added the channel `dev` for bench builds. A device must never fetch it in the field, whoever has console access, so selecting it is decided
in code, not by a setting: `ProductProfile::allow_dev_channel` (default false). The vocabulary is split: `otaChannelKnown` (stable, beta, dev) is what the
manifest URL and the library config understand; `otaChannelValid(c, allowDev)` is what this build may select (the one-argument form keeps the production
rule). The console, validation and the OTA runtime (`otaEffectiveChannel`) all apply it. A "dev" stored by a bench build and read by a production build
falls back to stable for that boot with a console warning instead of failing validation, because a failed validation would put the unit into setup mode
over a setting that is safe to replace; NVS is not rewritten so nothing is lost if the bench build is flashed back. The portal does not set the channel
(unchanged). **Rejected:** a compile-time `EDC_ALLOW_DEV_CHANNEL` macro (the library is compiled once per product but the host tests need both flavours in
one binary; a profile field is set by the same product code that names the product); refusing the boot on a stored dev (a bench unit reflashed with
production firmware would lose its network until reprovisioned).

## D18. `force` retries a rejected version, but only what the server offers
esp-fleet-ota's `update(version, force)` skips only its `rejected` refusal; its public `check()` cannot force, and a check that ends in `rejected` does not
report the version. The rule "only a version offered by the last check can be installed" is kept: a forced update runs a check itself and accepts the
version when that check offered it normally, or ended in `rejected` and the version is a remembered one newer than the running one; the library's forced
re-check then refuses anything but the exact manifest version. `ota check force` names the offered version when exactly one remembered version qualifies.
A rejected version is never `update_available`, so auto-install (which never forces) cannot take it. **Rejected:** a forced check in the library
(needs a library change; the pin is 80a45a7); letting `force` install without a check (would break the offered-version rule); guessing among several
remembered versions (the library enforces the exact one anyway, so the console names none rather than a wrong one).

## D19. The platform is pinned to an exact release
The pioarduino `stable` download URL moved to 61.04.00, which lacks `mbedtls/sha256.h`, and every unpinned build broke without a change of its own. The
example pins 55.03.312 and products are told to pin too (integration.md, section 1). esp-fleet-ota is pinned by full commit in `library.json`, the native
env and the example alike, so a product that uses the same full hash gets one copy in `.pio/libdeps`.

## D20. Lower the TX power for the OTA download, in the service's download window
A unit on a weak 5 V rail wedged during a 1.6 MB download and was fine on a steady supply; the radio's transmit peaks are the largest current
draw of a download. `ProductProfile::ota_tx_power_dbm` (default 11, 0 = off) is applied by `OtaTxPowerGuard`, a pure watcher that
`OtaService` tells when its existing MQTT hold opens (before the engine's `update()`, so the TLS handshake is covered) and closes (every
way out without a reboot goes through the same `endHold`). It reads the power first and restores exactly what it read, never raises it, and
leaves it alone when the read fails. The device side uses `esp_wifi_get/set_max_tx_power`, because `WiFi.getTxPower()` answers 19.5 dBm when it
cannot read, and restoring a guess is worse than not lowering. It is a mitigation, documented as such. **Rejected:** feeding the guard the
engine's state every tick (the power would drop only after `update()` had already connected); a setting (it is a property of the board's
supply, decided by the product in code); lowering for the manifest check too (short, and the check needs range to find the server at all).

## D21. `identify` belongs to the runtime, and the LED goes through one frame
Finding one board among several is needed for every product, so the runtime registers `identify` next to `device_logs`. It is read-only by
construction: it only changes what the LED shows, and only for 1..60 s, so it is annotated read-only and closed-world for the gateway. The
LED has one writer: each loop pass computes a frame (`ledFrame`: the identify pattern while it runs, else the runtime's status pattern) and
`LedWriter` writes it only when it changed, through `ILedDriver` (digitalWrite, or `rgbLedWrite` for a WS2812). So identify cannot fight the status
LED, ends by itself, and a WS2812 sees an RMT transfer per change instead of one every 2 ms loop pass. `DeviceBoard` gained `ledKind` as its LAST
member with the old meaning as default, so existing aggregate initialisers compile unchanged. A board without an LED answers `blinking:false`
instead of an error: the call still did something useful (the console line names the unit). **Rejected:** a blocking blink inside the tool (stalls
the tunnel and the watchdog); letting the product implement it (every product would, slightly differently); full-brightness white (about 60 mA
on a WS2812, on the same weak supplies D20 is about).


## D22 (0.5.2): stopClients() never touches a PubSubClient that has no network client

Found on hardware (2026-11-28): with MQTT disabled, `ota check` called `MqttRuntime::hold(true)` -> `stopClients()` ->
`PubSubClient::disconnect()`, which dereferences its network client; that is attached only by `connect()`, so the device
crashed (load access fault, address 0) on every OTA check or update. `stopClients()` now disconnects only after
`connect()` set a client (`clientSet_`). The other PubSubClient calls (`connected`, `publish`, `loop`) already check for a
missing client. Guarded by a glue lint; the ESP glue has no host test.

## D23 (0.6.0): `provision`: one-shot, all-or-nothing setup line for flash pages

A flash page sets a unit up right after flashing over the same USB port (esp-fleet decision df4qjyko, A). It is a console command, not a new
protocol: the console is already the trusted local path that may set secrets, it never echoes input, and the page needs no second parser on the
device. JSON in one line (up to 1024 characters, only for `provision`; other lines keep 256) because the page must send every field at once and
get a machine-readable answer. All or nothing, starting from the saved configuration, so a half-provisioned unit cannot happen and a retry is
idempotent. Every key goes through the same `makeSetter` as `set`, so ranges, choices and the dev-channel rule cannot drift. The reply carries key
names, codes, `config_hash` and `device_id`, never a value; the log form is `provision ***`. Improv-Serial was considered: it carries only
Wi-Fi credentials, so the page would still need this command for the tunnel and MQTT; left out unless a page built on ESP Web Tools needs it.


## D24 (0.6.1): MQTT TLS start thresholds come from what mbedTLS allocates, and MQTT returns after a shed without a reboot

**Found on the production unit (2026-11-28).** ESP32-C3, tunnel (wss) + MQTT (mqtts). After ~1.5 h MQTT was shed (largest block below
`EDC_MQTT_DROP_BLOCK`, as designed), but then sat at `down: low memory (largest block 21492 B, free 83300 B)` for good: the start rule wanted a
24576 B block, and the heap stayed fragmented at 21.5 KB although 83 KB were free. Only a power cycle brought it back. The 24576 was a guess.

**What a client session allocates** (pioarduino 55.03.312, framework-arduinoespressif32 3.3.12, libs 5.5.5, esp32c3 and esp32s3 alike):
- `framework-arduinoespressif32-libs/esp32c3/sdkconfig`: `CONFIG_MBEDTLS_SSL_MAX_CONTENT_LEN=16384`, `CONFIG_MBEDTLS_ASYMMETRIC_CONTENT_LEN`
  and `CONFIG_MBEDTLS_SSL_VARIABLE_BUFFER_LENGTH` not set, no dynamic buffers, `CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC=y` (internal RAM),
  `CONFIG_MBEDTLS_SSL_KEEP_PEER_CERTIFICATE=y`, TLS 1.3 off. mbedTLS 3.x ignores `MAX_CONTENT_LEN`; `mbedtls/ssl.h` defaults
  `MBEDTLS_SSL_IN_CONTENT_LEN` = `MBEDTLS_SSL_OUT_CONTENT_LEN` = 16384.
- `mbedtls/library/ssl_misc.h`: buffer = `MBEDTLS_SSL_HEADER_LEN` 13 + `MBEDTLS_MAX_IV_LENGTH` 16 + `MBEDTLS_SSL_MAC_ADD` 48 (SHA-384 is
  enabled) + `MBEDTLS_SSL_PADDING_ADD` 256 (CBC is enabled) + 16384 = **16717 B**, once for in and once for out: two **separate** allocations
  made by `mbedtls_ssl_setup` (`ssl_tls.c` upstream: `in_buf`, then `out_buf`; the .c file is not shipped with the libs). These are the largest single allocations of a session; the rest (context, handshake state, the peer certificate,
  ECDHE/ECDSA numbers, one CA of the bundle at a time) are a few KB each.
- Total, measured on the unit: free heap rose from ~37.5 KB to 83.3 KB when the running MQTT session was shed: **~46 KB held** by a session
  (`EDC_MQTT_TLS_SESSION_BYTES` 46080). The handshake adds a transient on top (estimated 15-20 KB in the product notes; not measured separately).

**Decision.**
- Start TLS when largest block >= `EDC_MQTT_TLS_START_BLOCK` = **18432** (one record buffer 16717 B + ~1.7 KB for allocator headers and
  slack) and free >= `EDC_MQTT_TLS_START_FREE` = **72000** (unchanged, now derived: session 46 KB + `EDC_MQTT_DROP_FREE` 20 KB + ~6 KB, so a
  session that started settles above the shed line). 21492 / 83300 passes. Requiring one 33.4 KB block would be wrong: the buffers are separate.
- The largest block says nothing about the **second** buffer. So right before DNS/TCP/TLS the glue allocates both 16717 B buffers with the same
  caps mbedTLS uses and frees them at once (`tlsRecordBuffersFit`). No room: `MqttSession::memoryShort` -> `down: low memory (no room for two
  16717 B TLS record buffers; ...)`, no failure counted, no backoff step, recheck after `EDC_MQTT_MEMORY_RECHECK_MS` (10 s, not every loop
  pass). The probe takes microseconds and never blocks the loop or the tunnel. If the real connect still fails it is an ordinary failure (backoff).
- Hysteresis: start (18432 / 72000) stays well above shed (10240 / 20000), which stays above the MCP guard (8192): drop-first ordering
  unchanged. Against flapping, a shed resets the backoff only if the session was up for **10 minutes** (a connection loss keeps 60 s): a heap
  that can start a session but not hold it costs one attempt per 10 s, 20 s, ... at most one per 5 minutes.
- Log: one line at the shed (`[mqtt] dropped: low memory (largest block N B, free N B); retry in 10 s`) and one at the return (`[mqtt] resumed
  after a low-memory shed (largest block N B, free N B)`, the heap when the connect was decided). Memory waits log once per reason; the threshold
  wait and the probe wait share the reason "memory", so the 4 KB ring is not filled by a heap hovering around the start line.
- `EDC_TLS_CONTENT_LEN` (16384) is the knob for a product with its own mbedTLS build; `mqtt_runtime.cpp` static_asserts it is not below the
  framework's in/out content length, so the derivation cannot silently go stale.

**Rejected.** Lowering the block threshold alone (cannot see the second buffer; would turn into repeated failing handshakes). Just attempting
the connect on a timer (DNS + TCP probe + a blocking handshake to learn what a malloc says in microseconds). An automatic reboot (a product
policy, not a library one; see below). Asymmetric/variable record buffers (need a rebuilt framework).

**Not verifiable on the host.** That two 16717 B blocks are actually free at 21492 / 83300 on the unit (the probe answers that on the device;
if not, MQTT now says so instead of waiting silently), the handshake transient at these numbers, and that `heap_caps_malloc` with
`MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT` reaches the same heap mbedTLS uses (it is what `CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC` calls). A
product that must have MQTT may add its own fallback (e.g. reboot when MQTT has been down for low memory for N minutes with the outputs off);
the library does not.

## D25 (0.7.0): `config_get` / `config_set`: remote changes of approved, non-secret, non-safety settings

The owner approved remote changes of settings that are neither secret nor safety-relevant and cannot cut a unit off its gateway. Two runtime tools,
registered for every product next to `identify`. **Which configuration:** values and `config_hash` are the RUNNING (boot) configuration, so the hash
is the retained status's; the SAVED configuration (store) is read on every call and shown as `saved_config_hash`, `restart_pending` and per-key
`pending`, because the console may have saved a change that waits for a reboot. **Lost updates:** `config_set` starts from the saved configuration
and refuses (`config_changed`) unless its hash is `expect_config_hash`, so it never overwrites a change it did not see (the hash leaves secrets out,
which is fine: no secret is remotely settable). **One write path:** every key goes through `ConfigRegistry::applyRemote`, which re-checks
`remote_settable`, secret and safety (D4); the whole result is validated and saved in one write; any refusal changes nothing. **Approved core keys:**
`mqtt_enabled`, `mqtt_host`, `mqtt_port`, `ota_auto`, `ota_interval_h`, `ota_channel`; never `gateway_*`, `tunnel_token` (the remote path itself),
`mqtt_tls` (a downgrade to clear text), `mqtt_user`/`mqtt_pass`, `device_name`/`mqtt_prefix` (identity and topics), `wifi_*`, `setup_pin`,
`ota_password`. `ota_tx_power_dbm` is a product profile field, not a setting (D20), so it is not offered. **`dev` stays local:** a new
`SettingDef::remote_choices` limits remote values ("stable|beta"), enforced in `applyRemote`, so even a bench build whose console may select `dev`
(D17) never takes it remotely. **Live vs restart:** a changed setting declared `requires_reboot = false` is also written into the running config
(core: the OTA schedule, re-armed through `OtaService::setAuto`); the rest is listed in `restart_required`. The MQTT keys are not applied live: the MQTT
client keeps pointers into the host string and turning a TLS session on at run time is the memory risk D20/MQTT shedding already manage at boot;
the tool never reboots, the caller decides. **Busy:** refused while an OTA update is queued, downloading, verifying, rebooting or in its self-test
(`OtaService::busy()`). The console's and portal's copies adopt the saved keys (`Console::adoptSaved`), so a later console `save` does not undo a
remote change. **Memory:** `config_get` streams one setting at a time and holds one copy of the saved configuration; `config_set` holds the base and
working copies (plus `applyRemote`'s transient one) and replies with a small document; keys and counts are bounded (16 keys, 32 characters) so an
unknown key named in `errors` stays small. The core gained `propMap` (a free-form `{key: scalar}` argument) because a strict object schema cannot
describe a product's keys. **Rejected:** a per-key schema of the remote keys (unknown keys would become JSON-RPC errors instead of per-key reasons),
comparing `expect_config_hash` with the running hash (a pending console save would be silently overwritten), applying every key live (MQTT host
strings are referenced by the client), rebooting after a save (a remote caller should not be able to restart a unit that may be driving an output),
and `"empty"` for an unset secret (the console, portal and provision already say `"unset"`).

