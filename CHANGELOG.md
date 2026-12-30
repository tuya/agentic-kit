# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

Historical bare `(#N)` references identify [GitHub PRs](https://github.com/tuya/agentic-kit/pulls).
New entries use platform-qualified references such as `GitLab MR !N` and, for GitHub contributions, `GitHub PR #N`. See [CONTRIBUTING.md](CONTRIBUTING.md).

## [Unreleased]

### Added

- tuya-ble — BLE-only Activation and Bound control: `tuya_ble_prov_bind()`, `tuya_ble_prov_unbind()`, `tuya_ble_prov_is_bound_session_ready()`, `tuya_ble_send_passthrough()`, `tuya_ble_send_voice_control()`, `tuya_ble_send_voice_frame()`, the `tuya_ble_dp_report()` family and `tuya_ble_dp_next()` / `tuya_ble_dp_validate()` / `tuya_ble_dp_to_json()` in the new public header `tuya_ble_dp.h`, and the `tuya_ble_prov_cfg_ext_t` hooks `dp_write`, `dp_query`, `activation_info`, `voice_control`, `voice_data`, `unbound` (enables App Unbind `0x0005` and Device reset `0x0006`), `passthrough`, `bt_info` (cmd `0x0060`, Classic Bluetooth state) and `prepare_unbind` (GitLab MR !8).
  - New `tuya_ble_prov_cfg_ext_t` fields: `comm_ability` value `TUYA_BLE_COMM_ABILITY_BLE` (`0x0001`), `dev_capability` with `TUYA_BLE_DEV_CAP_*`, `local_key` and `secret_key`. New public types `tuya_ble_activation_info_t`, `tuya_ble_bt_info_t`, `tuya_ble_dp_tlv_t`; new constants `TUYA_BLE_DP_TYPE_*`, `TUYA_BLE_VOICE_OP_*`, `TUYA_BLE_VOICE_TYPE_*`, `TUYA_BLE_VOICE_FORMAT_*`, `TUYA_BLE_PASSTHROUGH_MAX_LEN`, `TUYA_BLE_BT_NAME_MAX_LEN`, `TUYA_BLE_ENCRYPTION_MODE_KEY_14`, `TUYA_BLE_ENCRYPTION_MODE_KEY_15`. The `tuya_ble_prov_cfg_ext_t` and `tuya_ble_prov_state_t` layouts changed; rebuild consumers. `tuya_ble_dp_report*()` and `tuya_ble_send_voice_control()` return `TUYA_BLE_SEND_BUSY` while the TX queue is full; retry later.
- iot-client — `iot_client_init_local()` installs Activation credentials and validates the schema without IoT DNS, ATOP or MQTT; a NULL or empty schema keeps DP operations disabled, and `iot_dp_get_schema_info()` reports a DP's type and read-only flag (GitLab MR !8).
- tuya-ble — add `TUYA_BLE_CMD_BIGDATA_DOWNLINK` and `TUYA_BLE_CMD_BIGDATA_UPLINK`; `TUYA_BLE_FRM_BIGDATA_*` remain as backward-compatible aliases (GitLab MR !8).
- tuya-ble — add `0x0093` AI voice downlink (`voice_data` callback) with ES8311 Opus speaker playback in the ESP-IDF AI earphones example (GitLab MR !8).
- iot-client — add `IOT_DP_TYPE_BITMAP` (`bitmap` schema type, `uint32_t` bitmask with optional `maxlen` 1–32 bits) across DP state, reporting, persistence, schema upgrades, and BLE-only adapters (GitLab MR !8).
- tools — `tools/extract_dp_schema.py` generates the product function-point header from an IoT platform DP function-point file for BLE-only firmware (GitLab MR !8).
  - `--name` selects the C identifier of the schema array; the default is `BLE_ONLY_PRODUCT_SCHEMA`.
  - The header is written to the `<schema.h>` argument, defaulting to `ble_only_product_schema.h` in the current directory; an existing file is never replaced.
- tuya-ble — add `tuya_ble_try_send_voice_frame()` so applications can discard unsent live audio on stop (GitLab MR !8).
- tuya-ble — add ESP-IDF BLE-only AI earphones with Opus uplink (`judaytxe`) and curtain control (`b9pa4ubn`), both with DP operation logs (GitLab MR !8).
- Examples — retry BLE-only DP snapshot saves and Unbind cleanup while disconnected on ESP-IDF (GitLab MR !8).
- iot-client — `iot_dp_apply_local_batch()` atomically applies authenticated local DP writes (GitLab MR !8).

### Changed

- **BREAKING** iot-client — `iot_dp_restore_json()` rejects invalid snapshots atomically. With a valid schema, `iot_client_init()` now returns NULL on restore failure (GitLab MR pending).

- **BREAKING** common — the default log sink calls POSIX `localtime_r`, `flockfile` and `funlockfile` directly; native Win32 ports need a POSIX shim or their own `AGENTIC_KIT_LOG` sink (GitLab MR !8).
- tuya-ble — add `TUYA_BLE_HAL_LOGD` (level 4) and bind `TUYA_BLE_HAL_LOGI` to info (level 3, was debug at level 4); per-packet, Trsmitr, DP frame, voice frame and advertising traces move to debug while pairing, binding and unbind/reset milestones stay info (GitLab MR !8).
- tuya-ble — `tuya_ble_prov_init()` accepts `product_key` lengths 8 to 16 and advertises the actual length (was exactly 16) (GitLab MR !8).
- tuya-ble — the device-info response advertises protocol version 4.8 for every product (was 4.4), including WiFi Provisioning-only devices (GitLab MR !8).
- iot-client — `iot_client_connect()` resolves IoT DNS itself when the client has a devid but no resolved `mqtt_url`, and returns `OPRT_OK` on an already-connected client; with auto-connect enabled, `iot_client_init()` now returns `NULL` when IoT DNS fails or yields no MQTT endpoint (GitLab MR !8).
- tuya-ble — keep the ESP-IDF `pair/pair-by-ble-only` and POSIX `pair/ble-only-activate` examples focused on Activation and reconnect. Use `examples/esp-idf/ble-only/` for product controls (GitLab MR !8).
- **BREAKING** iot-client — validate every DP in a supplied schema. Invalid schemas disable DPs on Cloud Activation and restart, and block Local Activation (GitLab MR !8).

### Fixed

- tuya-ble — clear binding and session state in `tuya_ble_prov_unbind()` (GitLab MR !8).
- iot-client — commit schema upgrades atomically and retain pending DP reports for compatible values (GitLab MR !8, GitHub PR #49).
- iot-client — retain credentials and schema after Token or QR code Activation if the first MQTT connection fails (GitLab MR !8, GitHub PR #49).

## [0.6.0] - 2026-12-21

### Added

- Examples, iot-client — `cloud_activation_demo` and `tuya_openapi.py` support OpenSDK direct Cloud Activation and two-stage token Activation, and omit Activation tokens from on-boarding and ATOP logs (GitLab MR !16).
- iot-client, Examples — `iot_client_init_on_boarding_without_token()` adds tokenless Activation with factory credentials, with ESP-IDF (`tokenless_activate`) and POSIX (`tokenless_activate_demo`) examples (GitLab MR !15).
- biz-client, iot-client — weather service (`tuya_weather_get_current()`, `tuya_weather_get_forecast()`) and timezone dynamic configuration (`tuya_dynamic_config_time_get()`, `tuya_dynamic_config_time_ack()`), plus `iot_atop_call_json()`, `iot_client_publish_with_ack()`, demos, and bilingual guides (GitLab MR !14).
  - Build knobs: `TUYA_WEATHER_MAX_FORECAST_DAYS` (7) and `TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS` (4). Typed biz-client services no longer fail with `OPRT_UNINITIALIZED` when PAL UTC is unavailable.
- ci, docs — GitLab CI pipeline (sanitizers, valgrind, CodeScan, gitleaks, deduplicated MR/branch runs) and manual GitLab-to-GitHub contribution workflow docs (GitLab MR !5).
- Examples — `workflow_variables_demo` sends sequential `chat`, `generate-img`, and `decide` Events with structured JSON responses.
- biz-client — typed AI role management, language/timbre queries, POSIX/ESP-IDF examples, and bilingual API docs (#47).
- iot-client, Examples — `iot_get_binding_status()` and `iot_client_get_binding_status()` query cloud binding status via `tuya.device.info.sync`, demonstrated in `unbind_demo` and `activate_demo --release` (#44).

### Changed

- **BREAKING** iot-client — publish and DP report calls enqueue messages for `iot_client_process()` (returning `OPRT_MQTT_QUEUE_FULL` when full), with stalled-connection recovery and payload-limit enforcement (GitLab MR !9).
  - Build knobs: `AGENTIC_KIT_MQTT_PUBLISH_QUEUE_CAPACITY` (4) and `AGENTIC_KIT_MQTT_PUBACK_LIVENESS_MS` (30000 ms).
- **BREAKING** pal, SDK-wide — mandatory `wal_clock_time` supplies Unix UTC milliseconds for cloud signing, DP, biz-client, and TAI media/Ping timestamps (warning when unavailable), while `time_ms` fixes FreeRTOS tick-wrap handling (#45).
  - Custom PALs must implement `wal_clock_time` (FreeRTOS defaults to `gettimeofday()`, POSIX to `CLOCK_REALTIME`) and rebuild.

### Fixed

- tuya-ble — accept direct `0x0021` provisioning for pure-HarmonyOS apps and omit WiFi credentials from BLE logs (GitLab MR !7).
- rtc-tcp-client — reject frames shorter than the signature in `tai_frame_verify()` before computing payload length, preventing a `size_t` underflow (GitLab MR !5).

## [0.5.0] - 2026-09-24

### Added

- iot-client — MQTT protocol-9000 AI control channel for server-initiated `asrInterrupt` notices, delivered via `ai_ctrl_callback_t` independently of the RTC TCP Connection (#42).
  - The notice payload carries `eventId` and the server time `time`; the time is the interruption cutoff.
- rtc-tcp-client — `on_flow_control` admission hook for TCP receive backpressure; pauses all inbound Frames when the application's audio queue is full, including codec-frame callbacks mid-Packet (#42).
  - New knobs: `AGENTIC_KIT_TAI_FLOW_CONTROL_POLL_MS` (admission-check period while paused, default 50 ms) and `AGENTIC_KIT_TAI_WORKER_YIELD_MS` (worker drain-pass yield under sustained traffic, default 10 ms).
- rtc-tcp-client — `tai_event_msg_t` gains borrowed `user_data` / `user_data_len` (attr 111), so an interruption notice can be read without the SDK parsing JSON (#42).
  - `TAI_EVT_CHAT_BREAK` carries `{"breakAttributes":{"time":"<server-time>"}}`; compare that time with the `timestamp_ms` latched from audio START to discard an interrupted stream. A notice whose time is missing or unusable fails closed onto the in-flight stream.

### Changed

- **BREAKING** pal — `pal_t` gains a mandatory `sleep_ms` member; custom PALs must supply it and all consumers must rebuild (#42).
- rtc-tcp-client — audio Packets paused mid-body now retain a pending-delivery cursor instead of silently dropping codec frames; reopening admission resumes from the first unadmitted byte (#42).
  - A pinned Packet whose recorded wire length cannot be consumed exactly once fails fast with `TAI_PROTO_ERR_FRAME_DECODE` instead of sliding the receive buffer out of range.
  - A header-only START/ONE_SHOT now reaches `on_audio` with `len == 0`, so its server-side `timestamp_ms` can be latched for interruption filtering.
- rtc-tcp-client — `tai_connect()` returns once the session acknowledgement is handled; media the server coalesced into the handshake stays buffered and is first delivered by the receive worker after connect returns (#42).

- docs-site — English edition of the full documentation site, published at `/en/` with Simplified Chinese retained at `/`.
  - All 29 docs are mirrored under `docs-site/i18n/en/`, with a locale selector in both the landing-page navbar and the custom docs topbar, localized navbar/footer/sidebar catalogs, and English SVG schematics under `current/images/`.
  - Heading anchors use explicit IDs shared across locales, and `npm run check:i18n` gates path, image, and anchor parity as part of `npm run build`.

- iot-client — `iot_client_config_t.skip_version_report` skips SDK-meta and firmware-version reports during `iot_client_init()` (#37).
  - Default `false` reports both; set `true` when the cloud already has the current version.
- tuya-ble — asynchronous nearby-WiFi lists over big-data, fixed CFG-status query replies, and an ESP-IDF scan provider (#35).
  - Configure `wifi_scan_request`; complete scans with their original token via `tuya_ble_bigdata_wifi_list_complete()` on the BLE owner context.
  - A scan provider enables WiFi-list/status capability discovery, not a complete PSK3.0 activation exchange.
- docs-site — new bilingual guide "DP (Data Point): Definition, Creation, and Usage" under User Guides → Cloud Configuration (#41).
  - Covers the official three-level DP definition, the four elements (DPID/DPCode/type/constraints), the six data types, rw/ro/wr transfer modes, `dps` and cloud command-set message formats, cloud rate limits, platform-side DP creation, and DP usage in agentic-kit (schema intake, type mapping, core `iot_dp_*` APIs, a typical code flow), with official and on-site references.

### Changed

- SDK-wide — every build-time knob is renamed with an `AGENTIC_KIT_` prefix and its default moves to its owning subsystem's config file; override per product with one `agentic_kit_config.h` on the include path, `-D<NAME>=<value>`, or `AGENTIC_KIT_USER_CONFIG` (#38).
  - **BREAKING** `TAI_FRAG_BUF_SIZE` → `AGENTIC_KIT_TAI_FRAG_BUF_SIZE`, `RESPONSE_BUFFER_SIZE` → `AGENTIC_KIT_RESPONSE_BUFFER_SIZE`, and likewise the rest — old→new table in `docs-site/docs/guides/compile-time-knobs.md`.
  - Knob defaults live at: the override pickup in `common/log.h`; PAL task sizing in `pal/pal_config_defaults.h`; per-module knobs in each module's include/ (`iot_client_config_defaults.h`, `tai_config_defaults.h`, `tuya_ble_config_defaults.h`). Non-knob module data (version strings, endpoints, log binding) lives in each module's src-side internal header (`src/iot_internal.h` restores and renames the former `iot_config_defaults.h`).
  - Removed the dead `IOT_DO_NOT_USE_CUSTOM_CONFIG` flag from the ESP-IDF component.
- SDK-wide — one compile-time log ceiling `AGENTIC_KIT_LOG_LEVEL` (0–4, default 4) gates every SDK log macro via the new `log_tag_*` facade in `common/log.h`; module code no longer calls `log_emit()` directly (#40).
  - **BREAKING** `-DTAI_LOG_LEVEL=N` (rtc-tcp-client only) and the dead `-DLOG_LEVEL` both move to `-DAGENTIC_KIT_LOG_LEVEL=N`, which now silences the whole SDK at compile time. Lowering only rtc-tcp-client afterwards is the new `-DAGENTIC_KIT_TAI_LOG_LEVEL=N` (see below).
  - Optional per-module log ceilings were added back on top: `AGENTIC_KIT_IOT_LOG_LEVEL`, `AGENTIC_KIT_TAI_LOG_LEVEL` and `AGENTIC_KIT_TUYA_BLE_LOG_LEVEL` all default to the SDK-wide ceiling and can only lower their one module below it (effective ceiling = the smaller of the two; values above the global ceiling are clamped to it once in each module's config file, so block-level gates see the effective ceiling too). They gate each module's vocabulary where it is defined, ride the same override pickup, and keep the compile-time-only property — below 3, the rtc-tcp-client packet-log formatter vanishes with its calls. tuya-ble gains its first knob and its `tuya_ble_config_defaults.h` this way.
  - **BREAKING** the runtime log layer is removed: `log_set_level()`, `log_get_level()` and the `tai_set_log_level()`/`tai_get_log_level()` wrappers are gone, and `log_emit()` no longer filters — the ceiling is the only level gate, so what compiles in is what emits. Migrate runtime `log_set_level(N)` calls to a lower ceiling at build time, or to level filtering inside your `AGENTIC_KIT_LOG` target.
  - **BREAKING** the runtime handler is removed too: `log_set_handler()`, `log_fn_t` and the public `log_default_handler()` are gone — the destination is a compile-time fact, with no mutable log state left in the SDK. Make the old handler function the `AGENTIC_KIT_LOG` target (it now receives the level and the bare tag directly), and use the new `log_emit_valist()` — the facade's `va_list` entry, the `esp_log_writev` role — to reuse the default stderr output from a function sink. The SDK's own tests migrated the same way: each test build remaps the dispatch into one sink whose capture/quiet/count are modes, not handler swaps.
  - The dispatch itself is customer-remappable at compile time: defining `AGENTIC_KIT_LOG(level, tag, fmt, ...)` routes every SDK log line into your own macro — straight into `ESP_LOGx`-style systems with no `va_list` round trip (the tag arrives as its own token). The `AGENTIC_KIT_LOG_LEVEL` ceiling still applies, and since there is no runtime handler anymore, the remap is the one and only destination switch. The ESP-IDF pair-by-ble example now uses exactly this: `kit_opts/agentic_kit_config.h` maps the facade onto `ESP_LOG_LEVEL_LOCAL`, replacing its old runtime callback (each line also keeps its real module tag instead of one shared `"tuya_ble"` tag).
  - rtc-tcp-client packet logging selects its INFO/DEBUG sink at compile time — sampling builds have exactly one level; flood mode needs `AGENTIC_KIT_TAI_LOG_MEDIA_SAMPLE_N=0` plus a DEBUG ceiling and vanishes otherwise — and its JSON formatter compiles out below INFO. A compile-matrix test builds 19 level × sampling combinations across both the SDK-wide and the rtc-tcp-client-only ceiling, including module-above-global clamp probes.
- tuya-ble — the SDK-internal log-facade binding, scan-token rotation and pending-credential
  delivery are each defined once in `tuya_ble_internal.h` instead of being repeated per module.
- tuya-ble — bounded per-state Trsmitr reassembly, queued TX with backpressure, and configurable radio capability (#35).
  - Ports drive `tuya_ble_prov_set_gatt_payload()`, `tuya_ble_prov_tx_ready()` and `tuya_ble_prov_tick()`; call `tuya_ble_prov_close()` on disconnect/reset.
  - Recompile consumers for the public state/config layout changes; `comm_ability = 0` selects 2.4 GHz.

- rtc-client — upgrade libstm(#33).
- rtc-client — frames under `TAI_FRAME_COALESCE_LIMIT` (default 512 B) now coalesce into a
  single transport write: Ping, control packets and small audio chunks drop from 2–3 TLS
  records to 1(#32).

### Fixed

- tuya-ble — accept incoming Trsmitr versions >= 2 for app Pairing compatibility while keeping TX at version 4 (#39).
- Docs — the pair-by-ble callback sample no longer claims credentials are never logged; the
  demo's DEBUG protocol log prints the credential JSON on purpose, for device bring-up.
- Docs — the pair-by-ble stop section now also states the port's `nimble_port_deinit()` abort,
  instead of implying every `tuya_ble_nimble_stop()` failure is retryable (#35).
- tuya-ble — preserve pending credentials under TX backpressure and route Trsmitr diagnostics through the log facade (#35).
- Examples — isolate BLE WiFi scan completions across cancellation, join workers before teardown, and restart STA before connecting (#35).
- tuya-ble — enforce Pairing/KEY_12 credential authorization, reject replayed Frames, and accept the app's extra CBC padding block (#35).
- tuya-ble — reset Pairing state on device-info re-query and defer credential delivery until queued acknowledgements are accepted by the port (#35).
- iot-client — US-East (`UEAZ`) fell back to an ATOP host that does not resolve(#31).
  `IOT_UEAZ_HOST` is now `a1-ueaz.tuyaus.com`.

## [0.4.0] - 2026-08-27

### Added

- iot-client — device-initiated reset (`iot_client_reset`), for a device that
  unbinds itself instead of waiting to be removed from the app(#27).
  - `OPRT_OK` destroys the client; any other code leaves it usable so the call
    can be retried.
  - `iot_reset_scope_t` chooses how much the cloud clears(#28):
    `IOT_RESET_UNBIND_ONLY` drops the binding and keeps the device's cloud-side
    data, `IOT_RESET_FACTORY` also discards that data and **cannot be undone**.
  - The optional `error_code` out-param carries the cloud's rejection reason —
    needed to tell a terminal `GATEWAY_NOT_EXISTS` (wipe credentials, re-pair)
    from a retryable `REMOTE_API_RUN_UNKNOW_FAILED`.
  - It does not erase persisted credentials/DP state/schema; that stays the
    app's job. Shown in `pair/api-activate --release`.
- iot-client — `iot_client_get_session_token_ex()` reports *why* the cloud
  refused an agent token(#29). The refusals need opposite handling — a terminal
  `GATEWAY_NOT_EXISTS` (device removed; re-pair) versus retryable ones — and the
  plain function cannot tell them apart.
- iot-client — `iot_client_connect()` / `iot_client_disconnect()` are public(#26).
  A reconnect loop previously had to reach into `src/iot_client_message.h`,
  which is not installed.
- iot-client — generic ATOP call (`iot_atop_call`), for cloud interfaces the SDK
  does not wrap by name(#19).
  - New public header `iot_atop.h`: pass an `api` name, its `version` and a JSON
    body; get the envelope's `result` back as a JSON string plus the cloud's
    `errorCode` / `errorMsg`. Activated devices only.
  - `docs-site/docs/guides/atop-generic-call.md` lists the named wrappers and
    when to promote an interface to one.
- iot-client — cloud device-remove (protocol 11) callback(#18).
  - New `iot_reset_callback_t` / `iot_reset_type_t`; registering it makes the
    SDK consume protocol-11 notices instead of passing them to
    `message_callback`.
- iot-client — OTA firmware digest verification (`iot_ota_verify_*`)(#17).
  - Streaming verifier (`init` / `update` / `finish` / `abort`) so a download can
    be checked without buffering the image.
- common — coreMQTT and coreHTTP Error/Warn logs are routed into the SDK log
  facade (`common/core_{mqtt,http}_config.h`)(#24, #25).
  - A refused CONNECT now names the reason (`Connection refused: bad user name
    or password.`) instead of a bare `MQTT_Connect failed: 6`, and an oversized
    ATOP response says `insufficient space: responseBufferLen=...`.
  - `mqtt.c`'s own log lines print the symbolic `MQTTStatus_t` name alongside the
    number. `docs-site/docs/reference/iot-client.md` gains status and CONNACK
    tables for reading older logs.
  - Do not set `MQTT_DO_NOT_USE_CUSTOM_CONFIG` / `HTTP_DO_NOT_USE_CUSTOM_CONFIG`
    again — in either build path — or the reasons go silent.
- iot-client — APP-confirmed OTA notice (protocol 15) callback(#21).
  - New `iot_ota_confirm_callback_t` on both config structs: the cloud pushes it
    once the user confirms the upgrade in the app, with the firmware channel.
    Registering it makes the SDK consume protocol-15 notices.
- Examples — device-unbind demo (`unbind_demo`)(#18).
- Examples — agent trigger demo (`tai_agent_trigger_demo`)(#22).
- Examples — music play demo (`tai_music_play_demo`)(#12).
- rtc-tcp-client — send an image and streamed audio as ONE multimodal event
  (`tai_send_image_audio_start()` / `_chunk()` / `_end()`)(#20).
- rtc-tcp-client — per-connection custom parameters on `EventStart` via
  `tai_config_t.event_custom_param_json`(#20).
- rtc-tcp-client — `tai_set_event_params()` changes event parameters per turn,
  for devices that alternate between turn kinds(#20).

### Changed

- **BREAKING** iot-client — MQTT auto-connect is on by default;
  `mqtt_auto_connect` becomes `mqtt_disable_auto_connect` on both config
  structs(#26).
  - Migration: `.mqtt_auto_connect = false` → `.mqtt_disable_auto_connect = true`;
    `.mqtt_auto_connect = true` can be deleted. The rename means old code fails
    to compile rather than silently changing behaviour.
  - A failed auto-connect still returns `NULL` from `iot_client_init()`. Devices
    that may boot without a network, or that use ATOP over HTTP with no broker,
    must now opt out and drive the link themselves.
- **BREAKING** iot-client — `iot_get_qrcode_info` and `iot_get_ca_certificate`
  write into caller-provided buffers; `iot_qrcode_response_t` is removed(#10).
- **BREAKING** Examples — every POSIX example binary is named after its source
  file. The rtc-client (prebuilt UDP lib) demos gain a `udp_` prefix:
  `chat_demo` / `edu_camera_demo` become `udp_chat_demo` / `udp_edu_camera_demo`.
- Docs — the cloud-VAD turn boundary is `TAI_EVT_CHAT_BREAK`, not
  `TAI_EVT_SERVER_VAD`.
  - The cloud no longer sends `TAI_EVT_SERVER_VAD` (type 5) in cloud-VAD mode; it
    ends a user turn with an inbound `TAI_EVT_CHAT_BREAK` (type 4). The constant
    is kept for protocol compatibility but marked legacy.
- Observability — diagnostic logging on previously-silent error paths (core
  modules + PAL)(#11). PAL logs `errno` on socket failures; `tls_read`/`tls_write`
  log the raw mbedTLS cause instead of collapsing to `TLS_ERR_NET`.
- Examples — the rtc-tcp-client POSIX demos share their parsing helpers
  (`demo_json.h`, `demo_text.h`)(#14).

### Fixed

- iot-client — a cloud-rejected ATOP call reported success(#19). A `success: false`
  envelope logged `errorCode` / `errorMsg`, dropped them and returned `OPRT_OK`;
  it now returns `OPRT_ATOP_BUSINESS_ERROR` uniformly, with both strings on the
  response. Callers needing per-code policy branch on `error_code`.
- iot-client — a peer that closed a non-TLS MQTT connection went unnoticed until
  the 60 s keepalive expired(#26): `transport_recv()` passed a 0 (EOF per `pal.h`)
  straight to coreMQTT, which reads it as "no data yet".
- iot-client — tearing down an already-dead link no longer pushes a DISCONNECT
  into a socket that cannot carry it(#26). Only `MQTTRecvFailed` / `MQTTSendFailed` /
  `MQTTKeepAliveTimeout` count as dead; a completed exchange clears the flag.
- iot-client — `iot_client_deinit()` wipes the client before freeing it(#27). `devid`,
  `secret_key` and `local_key` are plaintext in `iot_client_t`, and an embedded
  allocator hands the block to whatever mallocs next.
- iot-client — US-East (`UEAZ`) and West-Europe (`WEAZ`) never resolved an MQTT
  broker(#15). `iot_region_to_string()` sent the enum name where the service
  expects the two-letter activation-token prefix.
- iot-client — an ATOP response larger than the buffer reported a generic
  communication error(#23). `REQUEST_HEADER_BUFFER_SIZE` and
  `RESPONSE_BUFFER_SIZE` are now `#ifndef`-guarded so an application can size
  them with `-D`, and `HTTPInsufficientMemory` logs what was needed versus what
  the buffer holds. A product whose schema came back at contentLength 6558
  against the 4096 default looked like a network fault.
- iot-client — SG region no longer falls back to the China ATOP host(#9).
- iot-client — US region renamed to `AZ`(#7). The DNS region string and token
  prefix for US West (Oregon) is `AZ`, not `US`.
- common/tls — a TLS 1.3 `NewSessionTicket` tore the session down(#20).
  `MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET` is a non-fatal "read again"
  signal that `tls_read()` treated as an error.
- Examples — `unbind-demo --reset` no longer requires a working MQTT connection(#27).
  Reset travels over ATOP HTTPS, and gating it on CONNECT disabled the flag in
  the one case it exists for: a device the cloud has already unbound.
- Examples — `audio_chat_demo` could not parse its session token on hosts where
  `/opt/homebrew/include` holds mbedtls 4.x headers: that directory lands first
  on this one target's include path (via `find_path(opus)`), shadowing the
  vendored 3.6.6 headers.
- Examples — `audio_chat_demo` sends its one-shot file audio under the device-VAD
  attributes it actually implements (`asr.enableVad`).
- Examples — the tool-less rtc-tcp-client demos answer MCP requests correctly:
  each reply now echoes the request id instead of a hardcoded `"id":1`(#14).
- Examples — text streams that cannot be reassembled are reported, not dropped
  silently(#14).
- Examples — NLG prose is unescaped before printing(#14).
- Examples — a value too long for a display-only field truncates instead of
  being emptied(#14).
- Examples — out-of-bounds read on received text: `tai_text_msg_t.text` is a
  borrowed, non-NUL-terminated slice(#14).
- Examples — stack overflow from over-long `argv` credentials(#14).

## [0.3.0] - 2026-07-13

### Added

- IoT Client — OTA firmware upgrade support(#3).
  - `iot_ota_report_version` — reports the device's current firmware version
    (auto-called during `iot_client_init` from `iot_client_config_t.sw_ver`, so
    the cloud can evaluate upgrades against the running version).
  - `iot_ota_check_upgrade` — queries the cloud for a pending upgrade and
    returns version, download URL (`cdnUrl` preferred, `httpsUrl` fallback),
    file size, and MD5/HMAC hashes. Takes no `sw_ver` argument — the cloud
    compares against the version already reported at init.
  - `iot_ota_report_status` — drives the upgrade lifecycle
    (UPGRADING → FINI / EXEC / ABORT).
- RTC TCP Client (`tuya_ai`) — received images delivered via `on_image` callback(#6).
  - New `tai_image_msg_t` + `on_image` callback (message-struct API); format/width/height parsed from image-params on START/ONE_SHOT.
  - `TAI_PKT_IMAGE` now handled in `tai_proto_dispatch` (was dropped as unknown) — strips the 8-byte media header and emits each chunk for the caller to reassemble START..END / ONE_SHOT.

### Changed

- PAL / common — TCP connect timeout(#1).
  - `tcp_connect` takes a `timeout_ms`, bounded by `select()` (0 = single non-blocking attempt).
  - Threaded through all call sites (ai-tcp, HTTP, MQTT's new `MQTT_CONNECT_TIMEOUT_MS`).
  - `tls_config_t`'s two timeouts collapse into `connect_timeout_ms` — one deadline for TCP connect + TLS handshake (removes `handshake_timeout_ms`).
- common / TLS — ESP-IDF cert-bundle decoupled via callback(#2).
- iot-client / common — memory-management pass(#4).
  - `iot_client_t` inlines `https_url`/`mqtt_url` as `char[64]` and the DP context as inline storage (were `strdup` / lazy `malloc`), `_Static_assert`-guarded.
  - Per-op allocations removed: stacked atop sign buffer + MQTT subscribe/publish topics; HTTP request-header and response share one allocation; DP report/state returns the cJSON string directly; `tai_pkt_log` formats into a stack buffer.
  - mbedTLS global config (allocator, record sizes) left to the integrator — removed the SDK-side `MBEDTLS_USER_CONFIG_FILE` wiring, ownership documented in `common/tls.h`.
- RTC TCP Client (`tuya_ai`) — protocol-layer redesign.
  - Receive callbacks are now struct-based (ABI break).
  - Downstream audio-params re-read per stream.
  - Scatter-gather streaming send.
  - Smaller receive buffers via a smaller max fragment.

### Fixed

- RTC TCP Client (`tuya_ai`) — protocol-layer redesign.
  - `tai_disconnect` holds the send lock across the transport close (fixes a use-after-free).
  - Unknown downstream Packet/Event types are tolerated (logged + skipped); malformed packets stay fail-fast.
  - Oversized inbound frame is fail-fast (`TAI_PROTO_ERR_OVERSIZED`) instead of stalling to the liveness timeout.
  - `on_disconnect` fires at most once per Connection, for terminal disconnects only.
  - `on_disconnect` is no longer fired on the connecting thread.
  - Unsigned ClientHello framed into a `TAI_TX_CTRL_BUF_SIZE` buffer (was a fixed 256 B).
  - A send failure after committing bytes no longer rolls back the sequence number.
  - `gen_id` fails cleanly when the RNG errors, instead of emitting an uninitialized id.
  - Graceful peer TLS close (`close_notify`) surfaced as a comms error, detected immediately.
  - Shared process-wide RNG (`rng_bytes`) serialized by a pal mutex (fixes a CTR-DRBG data race).
  - `iot_init` now fails if RNG seeding fails.
  - `tai_connect` completes on the server's `AuthenticateResponse` (type 3), not only a `SessionNew` ack.
  - `tai_disconnect` returns promptly on an idle link (worker poll capped by `TAI_WORKER_POLL_CAP_MS`).
- PAL (FreeRTOS) — allocator mismatch: the worker-thread struct is freed with `pal_free`, not `vPortFree`.
- atop — `atop_activate_request` stack-allocates its response like the other ATOP calls, fixing an OOM leak of the POST-body buffer on the response-malloc-failure path.
- common / TLS — hardening follow-ups.
  - Restored human-readable X.509 verification diagnostics (`mbedtls_x509_crt_verify_info`).
  - `rng_bytes()` / `pv23_encrypt()` reject a NULL `pal`; redundant `memset`/`strlen` dropped in `tls_connect`.

## [0.2.0] - 2026-06-12

### Added

- **IoT Client — Data Point (DP) management layer** (`modules/iot-client/include/iot_dp.h`).
  Sits on top of the existing transport: uplink reuses `iot_client_publish()`, downlink is
  intercepted on the `iot_client_process()` receive path — no new crypto path, threads, or timers.
  - Schema registry with typed validation (type / range / maxlen / enum) and a per-DP dirty
    bit; an empty or invalid schema falls back to loose pass-through mode.
  - Uplink reporting: `iot_dp_report` (single) and `iot_dp_report_all_dirty` /
    `iot_dp_report_all` (batched), guarded by the MQTT packet budget
    (`OPRT_DP_PAYLOAD_TOO_LARGE`).
  - Downlink protocol-5 DP-set dispatch with a per-DP change callback.
  - Persistence mechanism (the application decides when/where): `iot_dp_dump_json`,
    `iot_dp_validate_json` (strict) and `iot_dp_restore_json` (lenient); RAW DPs are reported
    uplink but never persisted.
  - Non-destructive schema upgrade via `iot_dp_schema_check_update()` (existing values kept,
    new DPs defaulted).
  - DP access mode (`ro`/`rw`/`wr`) from the product schema is treated as a cloud-side hint
    and is not enforced by the device SDK — the device may set/report any DP.
- **POSIX `dp_management_demo` example** demonstrating the DP layer end to end (connect,
  restore, report, downlink, persist).
- **MCP `mcp_example` example** demonstrating MCP tool integration with the agentic-kit
  framework.

[0.3.0]: https://github.com/tuya/agentic-kit/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/tuya/agentic-kit/compare/v0.1.0...v0.2.0
