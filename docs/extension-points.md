# Extension points

Where a product, or a later version of this library, plugs in. Each one is an existing interface; none of them needs a change to the core to use.

| Extension point | Where | What a product does | Reserved for later |
|---|---|---|---|
| **Config registry** | `ConfigRegistry::add(SettingDef)`, `ProductProfile` | declares its settings (key, NVS key, type, default, range, validation, secret, safety, reboot need, `remote_settable`), console commands, portal fields | `config_get` / `config_set` (0.7.0) are built on `applyRemote()`; `remote_choices` limits remote values |
| **Tool registry** | `McpServer::addTool(ToolDef)`, `ToolCall` | registers its tools; each has a lazily built schema, a handler, annotations and an optional heap-guard exemption | core tools such as `device_info` registered with the same call |
| **Telemetry field provider** | `ITelemetrySource`, `MqttRuntimeHooks` | supplies the sequence, the sample time and the payload formatter; supplies the retained status document (the runtime adds the identity keys, see integration.md) | more core status keys (only ever added) |
| **Board LED** | `DeviceBoard` (`ledPin`, `ledKind`), `ILedDriver` | names its LED pin and kind (active high / active low / WS2812); the runtime drives the status pattern and `identify` through one frame writer | |
| **OTA TX power** | `ProductProfile::ota_tx_power_dbm`, `IOtaDownloadWatcher` | sets the TX power for downloads (default 11 dBm, 0 = off); a watcher on `OtaService` sees the download window open and close | |
| **Portal extension** | `IPortalExtension` | renders and applies its own fieldset in the setup form | |
| **Console command** | `ConsoleCommandDef` | adds a command that changes the config through the same checked `change` as the built-ins | |
| **OTA policy** | `IOtaPolicy`, `IOtaHost`, `fota::IDeviceHooks`, `OtaProduct` | decides when an update may start, what runs before it, what the self-test checks, which keys it trusts | fleet-wide update scheduling |
| **Runtime hooks** | `DeviceHooks` | `boardInit`, `build`, `tick`, `faulted`, `beforeFactoryReset`, `beforeLanOta`, status texts | a hook for fleet check-in |
| **Console log** | `edcLog()`, `SettingDef::ref` | prints its own lines through the ring (`device_logs` returns them); gives its secret strings a by-reference accessor so masking never allocates | |
| **Crash record** | `-Wl,--wrap=esp_panic_handler`, `PlatformInfo::last_crash` | links the panic hook; shows `last_crash` in its device-info tool | |
| **Build knobs** | `edc_user_config.h`, `EDC_*` | maps product flags onto the library's (`EDC_LOG_RING_BYTES`, `EDC_LOG_LINE_BYTES` too) | |
| **Memory harness** | `edc/testing/memory_budget.h` | measures the largest allocation and the peak of its own response paths; fails the Nth allocation | |

## The remote-settings rule (read before using `applyRemote`)

`remote_settable` is false by default. `ConfigRegistry::add()` refuses a declaration that is `remote_settable` and also `secret` or `safety`, and `ConfigRegistry::applyRemote()`
checks `remoteAllowed()` again at the moment of use, then parses the value against the declared type and range, runs every validator on a copy, and applies it only if nothing it
touches is invalid. A future remote tool must go through `applyRemote()` and must not write fields itself. All core settings are non-remote today (`test_no_core_setting_is_remote_settable`).

## Not implemented yet (deliberately)

A `device_info` tool (the data is in `PlatformInfo`, including `last_crash`), a remote settings tool, fleet hooks (check-in, staged rollout), and any command path over MQTT. The extension points above are where they attach.
