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
