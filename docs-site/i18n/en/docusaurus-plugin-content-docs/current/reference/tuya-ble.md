---
title: Tuya BLE provisioning and local control
sidebar_label: Tuya BLE
---

# Tuya BLE provisioning and local control

## Responsibilities {#overview}

| Integration | Device WiFi / MQTT | Cloud Activation | Firmware schema | Local BLE DPs |
| --- | --- | --- | --- | --- |
| [WiFi Provisioning over BLE](../tutorials/pair-by-ble.md) | Both required | Device uses the token from the App | Product dependent | Application adds Bound control separately |
| [BLE Single-Point Provisioning example](../tutorials/ble-only-activate.md) | Neither required | App | Embedded (optional) | Write, query, report and passthrough echo |
| [BLE single-point product](../tutorials/ble-only/custom-product.md) | Neither required | App | Embedded | Write, query and report handlers |

`modules/tuya-ble` (CMake target `tuya_ble`) provides two device-to-app BLE modes:
unactivated devices receive WiFi credentials after Pairing; activated devices use saved
Activation credentials for local DP control. Both reuse advertising, encrypted Frames and
Trsmitr segmentation, with their mode selected by initialization configuration.
Single-mode (WiFi-less) devices can also receive Activation credentials and bind inside
the unbound session; see [Single-mode binding](#单模绑定).

BLE owns neither the product schema nor DP state and creates no thread. Reception, TX-ready,
monotonic ticks, DP callbacks and reports all run on the port's BLE owner context. The
application connects local control to existing IoT DP state and hardware behavior. LAN,
MQTT and BLE can connect and report independently.

The protocol follows a [fixed TuyaOpen version](https://github.com/tuya/TuyaOpen/tree/68f76c966ef6154c319ce122506d4e0934b2979b/src/tuya_cloud_service/ble).
For WiFi onboarding, see the [BLE provisioning tutorial](../tutorials/pair-by-ble.md).

## Configuration and modes {#configuration}

Keep NUL-terminated configuration strings valid for the lifetime of the BLE state. The `product_key` is 8–16 bytes. Advertising uses the actual length before binding and a 16-byte encrypted block after binding. Supply a 32-byte `auth_key` and a `uuid` of 16 bytes or 20 alphanumeric characters.

`tuya_ble_prov_cfg_ext_t` in public header `tuya_ble_prov.h` retains the existing
Provisioning configuration and adds:

- `local_key` and `secret_key`: saved Activation credentials for the same device, each
  exactly 16 bytes followed by NUL. Both NULL preserve Provisioning; supplying both
  enables Bound control. A missing partner or invalid length fails initialization.
  The caller owns these strings for the entire BLE state lifetime.
- `dp_write(tlv, len, dp_ctx)`: receives a validated DP TLV batch.
- `dp_query(ids, count, dp_ctx)`: receives validated DP IDs; an empty list queries all.
- `dp_ctx`: application context shared by the two DP callbacks.
- `activation_info(info, activation_ctx)`:
  Credential persistence callback for extended single-mode Pairing. See
  [Single-mode binding](#单模绑定).
- `unbound(unbound_ctx)` enables App Unbind and Device reset requests and notifies
  the application after the success ACK drains. Clear persisted credentials in the callback.
- `bt_info(info, bt_info_ctx)` supplies the Classic Bluetooth MAC, status and name for
  `0x0060`. The SDK returns a failure status if the provider is absent or fails.
- `dev_capability`: 3-byte device-capability bitmask carried in the `0x0000` device-info response (`TUYA_BLE_DEV_CAP_*`). Zero keeps the legacy bit `TUYA_BLE_DEV_CAP_LEGACY` (bit 8). Set explicit bits only when the port implements the behavior: `TUYA_BLE_DEV_CAP_TRANSPORT_DP` (bit 19) lets the App negotiate transparent DP via `AppFlag` bit 0 in extended Pairing (recorded in `state.app_dp_transport`), and `TUYA_BLE_DEV_CAP_BLE_MESH_CTRL` (bit 21) makes it append `nodeId` / `bleNetKey`.
- `voice_control(opcode, version, type, voice_ctx)` and `voice_ctx`: receives `0x0094` Hey Tuya voice-control commands; see [Hey Tuya voice control and bidirectional audio](#voice).
- `voice_data(sn, format, audio, len, voice_data_ctx)` and `voice_data_ctx`: receives `0x0093` App-originated AI voice playback frames; see [Hey Tuya voice control and bidirectional audio](#voice).
- `passthrough(data, len, passthrough_ctx)`: receives `0x001D` Tuya data
  passthrough; see [Tuya data passthrough](#passthrough).
- `general_passthrough(data, len, general_passthrough_ctx)`: receives `0x0023`
  general data passthrough; see [Tuya data passthrough](#passthrough).

DP callback buffers are borrowed only for that call. Return 0 after copying and accepting
work; any other result sends a failure ACK to the app. Callbacks must not block, reenter
the BLE state or call MQTT. Reject work when the application queue is full. The ACK
means the request was accepted; the application handles later schema or hardware results.

This runtime configuration is independent of any optional LAN build capability: disabling
LAN still allows BLE local control. Rebuild consumers for the updated public config/state layout.

## Authentication and protocol {#authentication}

Provisioning retains KEY_11 / KEY_12. Bound control uses KEY_14 / KEY_15:

```text
KEY_14 = MD5(local_key || secret_key)
KEY_15 = MD5(local_key || secret_key || pair_rand)
```

`pair_rand` is the six-byte device nonce generated for this device-info exchange. Bound
advertising and device-info carry the bound indicators; successful Pairing returns result
2. Only KEY_15 Frames after successful Pairing may execute DP writes (`0x0027`) and
queries (`0x0003`). Provisioning keys cannot authorize Bound control, and Provisioning
mode does not accept DP control. Bound control disables WiFi credentials and big-data
Provisioning commands.

Frames still check length, CRC, mode, command authorization and nonzero increasing SN.
The compatibility `set_paired(true)` interface cannot grant cryptographic authorization.
This capability does not automatically perform the complete PSK3.0 Activation flow;
Unbind (`0x0005`) and Device reset (`0x0006`) request handling is described in
[Single-mode binding](#单模绑定).

## Single-mode binding {#单模绑定}

The [BLE Single-Point Provisioning example](../tutorials/ble-only-activate.md) demonstrates binding, reconnect, basic DP control and `0x001D`/`0x0023` data passthrough echo (leaving DP callbacks unset also supports schema-less binding). The [AI earphones](../tutorials/ble-only/ai-earphones.md) and [SmartCurtain](../tutorials/ble-only/curtain.md) examples build product-specific workflows on the same flow.

Set `comm_ability` to `TUYA_BLE_COMM_ABILITY_BLE` for a BLE single-point product.
Binding uses extended Pairing (`0x0001`). Activation delivery (`0x001B`) is currently unsupported.

For binding, reconnects and data passthrough alone, leave `dp_write` and `dp_query`
as `NULL`. DP writes and queries receive a failure ACK without affecting binding,
reconnects or data passthrough. The BLE transport neither holds nor validates a
product schema; when DPs are needed, validate the firmware schema and manage DP
state in `iot-client` (`iot_client_init_local()`) or the application.

- The SDK validates Activation credentials before calling
  `activation_info(const tuya_ble_activation_info_t *info, void *ctx)`.
  Copy any borrowed device ID, credentials or synthesized JSON you need to
  persist. Return 0 to accept.
- The SDK queues its KEY_12 ACK before copying and installing the
  credentials. The App can continue with KEY_15 on the same connection.
- To replace installed credentials, stop the port, discard old queued work,
  and reinitialize.

The application can also call `tuya_ble_prov_bind()`, `tuya_ble_prov_unbind()`,
or `tuya_ble_prov_is_bound_session_ready()` explicitly (the readiness helper checks
whether the bound KEY_15 session is authenticated, paired, and not pending unbind). App Unbind (`0x0005`) and Device reset (`0x0006`) require a paired bound
session and an `unbound` callback. Once the success ACK (`0x00`) drains, the SDK
drops the session credentials, restores unbound advertising, and calls the
application to clear persistence.
An optional `prepare_unbind(unbound_ctx)` callback persists a removal marker before
the ACK. Preparation failure returns a failure ACK and keeps the binding. After
successful preparation, the SDK finishes local Unbind even if sending the ACK
fails or the link drops. On reboot, the application finishes clearing the marker.

## DP TLV and conversion {#dp-format}

Public header `tuya_ble_dp.h` provides `tuya_ble_dp_validate()`,
`tuya_ble_dp_next()`, and `tuya_ble_dp_to_json()`. `tuya_ble_dp_next()` iterates a
validated TLV batch entry by entry and decodes big-endian scalars (including
signed `int32_t` values) without manual offset or sign-extension code. A batch contains entries encoded as
`[DPID:1][type:1][length:2][value:length]`, with a big-endian length. DP IDs must be
nonzero and unique within a batch. The whole batch is validated before conversion or callbacks.

- raw (0): arbitrary bytes, converted to a Base64 JSON string.
- bool (1): one byte containing 0 or 1, converted to JSON boolean.
- value (2): four-byte big-endian signed integer, converted to JSON number.
- string (3): valid UTF-8, converted to a JSON string with special characters escaped.
- enum (4) and bitmap (5): one-, two- or four-byte big-endian unsigned integer,
  converted to JSON number.

For example, bool `true` for DP 1 is `01 01 00 01 01`, producing bare DP JSON
`{"1":true}`. `tuya_ble_dp_to_json(tlv, len, out, capacity, &written)` writes into a
caller-owned bounded buffer. It returns `0` on success and reports the JSON length
excluding the NUL terminator through `*written`; it returns `-1` on failure.

BLE validates the wire representation. The application still checks schema types, ranges
and product authorization policy.

## Reusing IoT DP state {#integration}

BLE single-point applications call `iot_client_init_local()` with the device ID and credentials
from Pairing and, when available, the firmware schema and saved DP snapshot. Initialization performs no
IoT DNS, ATOP, or MQTT operations. A product with BLE and MQTT control can route both
inputs to the same IoT client returned by Token or QR code Activation.

The application connects the two owner contexts as follows:

1. The BLE callback copies the whole TLV batch or query IDs and the current
   `connection_generation` into an application queue.
2. The IoT owner checks the TLV type and read-only mode with `iot_dp_get_schema_info()`.
   It pairs each DP ID with a decoded `iot_dp_value_t` in an `iot_dp_write_t` array
   and calls `iot_dp_apply_local_batch(client, writes, count)`. Queries read
   the same product DP state.
3. The application builds state TLVs from the actual result and queues a copied report
   with the original generation back to the BLE owner.
4. The BLE owner discards results with stale generations and explicitly reports to the
   current connection.

These queues belong to the application; the SDK adds no worker. Do not read BLE state
directly from another task. Carry the generation through queues or maintain application
validity markers in their respective owner contexts. Port stop, reinitialization and
credential replacement must also cancel or discard old requests and reports.

`iot_dp_apply_local_batch()` validates the complete batch against the schema, stages
the write, then marks accepted state dirty and invokes the persistence and DP callbacks.
The application explicitly calls `iot_dp_report_all_dirty()`
on the IoT owner for cloud reports and still calls `iot_dp_report_all()` after cloud
reconnection. The application encodes query state TLVs using its product types; there
is no automatic JSON-to-TLV conversion or automatic state reply.

## Explicit state reports {#reporting}

Use `tuya_ble_dp_report_to()` or `tuya_ble_dp_report_with_time_to()` with
`TUYA_BLE_DP_REPORT_PANEL_ONLY` to update only the App panel. The existing
report functions request both cloud and panel forwarding.

`tuya_ble_dp_report(state, tlv, len, query_response)` sends `0x8006`.
`tuya_ble_dp_report_with_time(state, tlv, len, utc_seconds, query_response)` sends
`0x8007`, using application-supplied Unix UTC seconds. Both require a bound connection
with successful Pairing and use the same TLV validation and bounded TX queue. They return
`0` once queued, `TUYA_BLE_SEND_BUSY` while the TX queue is full (retry later) and `-1`
on any other failure.

`query_response = true` marks query results; `false` marks unsolicited status. Write ACKs,
query ACKs and actual state reports are separate steps. The module does not generate
reports after writes or queries. Successful queueing does not prove that the phone
received a report; handle errors and port backpressure. BLE reports neither publish
MQTT nor clear MQTT dirty bits.

## Tuya data passthrough {#passthrough}

Protocol section 8.34 defines `0x001D` as a bidirectional Tuya data passthrough
channel. The SDK preserves up to `TUYA_BLE_PASSTHROUGH_MAX_LEN` (258) bytes;
the App defines the payload format. Empty and oversized payloads are rejected.
Embedded NUL and non-UTF-8 bytes are preserved.

Configure `passthrough` and `passthrough_ctx` to receive data on the BLE owner
context. The buffer is borrowed only during the callback and is not guaranteed
to be NUL-terminated; copy any retained bytes. The callback must not block,
reenter BLE state or call MQTT. Without a callback, incoming data is dropped;
the send API can still be used independently.

Call the send API on the BLE owner context:

```c
static const uint8_t payload[] = {0x01, 0x00, 0xff};
int rc = tuya_ble_send_passthrough(&ble_state, payload, sizeof(payload));
```

A return value of `0` means the payload was copied into the bounded TX queue,
so the caller may reuse its buffer; it does not mean the App received it.
A full queue returns `TUYA_BLE_SEND_BUSY`: retain the payload and retry after
TX-ready/tick makes progress. Negative values indicate invalid arguments,
session state or a send failure. The SDK sends no automatic response to
passthrough data; applications explicitly send business replies. Outgoing
Frames use `ACK_SN=0`.

Both directions require cryptographic Pairing in the current session: KEY_12
while unbound, or a bound-form handshake and KEY_15 after binding. Pair again
after GATT disconnect or a new device-info exchange. Carry the originating
`connection_generation` with asynchronous replies and discard stale results
before sending.

This API handles `0x001D`. For general data passthrough (`0x0023`,
`FRM_DATA_PASSTHROUGH_REQ`), configure `general_passthrough` and
`general_passthrough_ctx` for receive and call
`tuya_ble_send_general_passthrough(&ble_state, payload, sizeof(payload))` to
send; it shares the same authentication gate, 258-byte length ceiling,
no-automatic-ACK receive contract, `ACK_SN=0` outgoing frames and backpressure
behavior while remaining a distinct channel. The transparent DP channel
(`0x801E`/`0x801F`) and WiFi credential delivery (`0x801B`/`0x801C`) keep their
separate processing paths; this API does not parse JSON or DP TLV.

## Hey Tuya voice control and bidirectional audio {#voice}

Command `0x0094` carries Hey Tuya voice-mode signaling between the device and the App as a 3-byte `[Version][Type][Opcode]` payload:

- When `voice_control(opcode, version, type, voice_ctx)` is registered, inbound App opcodes (`TUYA_BLE_VOICE_OP_START_RECORD`, `TUYA_BLE_VOICE_OP_STOP_RECORD`, `TUYA_BLE_VOICE_OP_HEARTBEAT`, and error notifications with `type == TUYA_BLE_VOICE_TYPE_ERROR` or legacy `TUYA_BLE_VOICE_OP_ERROR_NOTIFY`) fire on the BLE owner context. Check `type` before interpreting `opcode`. When no callback is registered, `0x0094` is ignored.
- On a paired session, the device calls `tuya_ble_send_voice_control(state, opcode)` with `TUYA_BLE_VOICE_OP_REQUEST_START` or `TUYA_BLE_VOICE_OP_REQUEST_STOP`. Returns `0` when queued, or negative on invalid input, unauthorized session, or send failure.

After receiving `START_RECORD`, send AI voice frames on `0x0091` from the BLE owner context over the bound KEY_15 session:

```c
int rc = tuya_ble_send_voice_frame(
    &ble_state, sn, TUYA_BLE_VOICE_FORMAT_OPUS, audio, audio_len, false);
```

- `format` selects `TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS` (aliased as `TUYA_BLE_VOICE_FORMAT_OPUS`) or `TUYA_BLE_VOICE_FORMAT_OPUS_16KBPS`. Setting `need_response = false` sets `Type` bit 7 so the App skips per-frame replies.
- Rides the shared bounded TX queue with `ACK_SN=0`: returns `0` when queued, `TUYA_BLE_SEND_BUSY` when the queue is full (retain the payload and retry after TX-ready/tick), or negative on invalid input, no bound session, or send failure.

For live audio that can be discarded on stop, use `tuya_ble_try_send_voice_frame()` with the same arguments. A nonempty queue or busy first notification returns `TUYA_BLE_SEND_BUSY` without retaining the new frame. Retry the same audio sequence number only while recording. Once the port accepts the first fragment, the SDK completes the Packet. See [AI earphone recording control](../tutorials/ble-only/ai-earphones.md#record-control).

The App sends AI playback audio down to the device on `0x0093` over the bound KEY_15 session using the same `[Version=0][Sn:2 BE][Type][Flag][Length:2 BE][audio]` framing:

- When `voice_data(sn, format, audio, len, voice_data_ctx)` is registered, the SDK invokes it on the BLE owner context with the sequence number, `Flag` low-nibble format (`TUYA_BLE_VOICE_FORMAT_*`), and borrowed `audio` slice. Copy retained bytes and return `0` when accepted or nonzero to reject; do not block, reenter BLE state or call MQTT.
- When `Type` bit 7 is clear (response requested), the SDK sends the 6-byte status reply `[Version=0][Sn:2 BE][Type][Flag][Status]` on `0x0093` (`Status=0` accepted, `1` rejected or unhooked). When `Type` bit 7 is set, no per-frame reply is sent.

Downlink format `0` (`TUYA_BLE_VOICE_FORMAT_OPUS_DEFAULT`) carries packed Opus frames. Formats `1` and `2` select 32 and 16 kbps respectively. The application checks format support, splits the payload and decodes it. See the [earphones playback queue](../tutorials/ble-only/ai-earphones.md#playback).

## Lifecycle and ports {#lifecycle}

See the [BLE porting guide](../guides/ble-porting.md) for a runnable host example and the GATT event mapping.

Before JSON Provisioning, call `iot_init()` or `iot_init_default()` once to bind the shared PAL, RNG and cJSON allocator. The optional `tuya_ble_prov_cfg_ext_t.random_fn` supplies a CSPRNG that reports the number of bytes written. Short output fails the handshake. If omitted, `tuya_ble_hal_random()` must fill the entire buffer.

Call `tuya_ble_prov_on_data()`, `tuya_ble_prov_tx_ready()`, `tuya_ble_prov_tick()` and `tuya_ble_prov_close()` on the same BLE execution context. Pass monotonic milliseconds to `tick` periodically. The NimBLE example drives retries and timeouts on its event queue.

Call `tuya_ble_prov_close()` on GATT disconnect or BLE host reset. It wipes session data,
keys and queued Packets while retaining borrowed configuration for reconnect. Historical
`reset_conn()` preserves Pairing and keys and cannot replace close. Close and an accepted
device-info re-query change `connection_generation`, so asynchronous results from an
old Pairing exchange must not reach a new connection or handshake.

Completing WiFi Provisioning does not automatically switch to Bound control; the
single-mode switch during extended Pairing is described above. On an application-driven
rebind or credential rotation, stop the port, discard old queue items and reinitialize
with current Activation credentials. Credentials installed in-session survive `close()`
on the same state but can only be restored after a reboot through configuration
injection. Never mutate borrowed credential strings while running.

Trsmitr fragments notifications using a default GATT payload of 20 bytes. After MTU negotiation, call `tuya_ble_prov_set_gatt_payload(state, mtu - 3)`. Copy accepted data before returning from the send callback. Return `0` for acceptance or `TUYA_BLE_SEND_BUSY` to retry an unaccepted fragment on TX-ready or tick. Other values signal permanent failure.

After 10 seconds, the SDK discards an incomplete incoming transfer or closes the session for a stalled outgoing transfer. The SDK logs out-of-order fragments and timeouts.

## WiFi Provisioning {#wifi-provisioning}

The SDK delivers WiFi credentials to the callback once the transport accepts the reply. While waiting, it retains the original credentials and ignores new credential requests without sending another ACK.

Configuring a scan provider enables the WiFi-list and status-query capability declarations; the NimBLE example has a provider configured. The port's worker task performs the WiFi scan, copying the original scan token and results through queues, and the BLE execution context delivers them to the SDK. Cancellation does not immediately interrupt the radio scan; until the old task has finished and been handled, no new scan is accepted, so stale results cannot misappropriate a new token. The status query returns only a fixed CFG status; there is no active stage reporting or a complete PSK3.0 activation exchange.

The SDK receives WiFi credentials through the `0x801B` transparent channel or the `0x0021` direct command used by pure-HarmonyOS apps. The direct command carries a bare JSON string whose trailing NUL is optional (senders vary; the SDK accepts it either way) and returns a single `0` byte on success. BLE protocol logs omit credential contents. After receiving the credentials, the application uses the provisioning token to complete cloud Activation.

## Verification and boundaries {#verification}

Run these commands from the repository root to test the BLE protocol and example logic on the host without a board.

```sh
git submodule update --init --recursive
cmake -S . -B build -DAGENTIC_KIT_BUILD_TESTS=ON -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build --target tuya_ble_test -j 4
ctest --test-dir build -R '^tuya_ble_test$' --output-on-failure --no-tests=error
```

Regression tests use an independent encrypted peer for Provisioning and local-control
Frames without cloud credentials. Keep the complete ctest suite serial. Validate target
radio behavior, the real Tuya App and the product panel separately on hardware.
