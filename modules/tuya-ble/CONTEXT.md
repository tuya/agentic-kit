# Tuya BLE (Device ↔ App, Provisioning and Bound Control)

The device-side context that hands a device its WiFi credentials over Bluetooth Low Energy:
the device advertises, the phone app connects, the two run an encrypted pairing handshake,
and the app delivers SSID / password / token. This is the on-boarding transport that runs
*before* the device can reach the cloud — once it has credentials and joins WiFi, the
[IoT Client](../iot-client/CONTEXT.md) takes over for activation.

After Activation, the application may initialize this same context with saved
`local_key` and `secret_key` to enable **Bound control**. That mode advertises an
already activated device, authenticates the phone with different derived keys,
and delivers DP write/query requests to application callbacks. It does not run
the IoT Client or own the DP registry. The application composes BLE, LAN and
MQTT around its existing product state.

## Language

**Provisioning**:
Delivering WiFi credentials to the device over BLE so it can
get onto the network. Succeeds when the provisioning callback fires with valid creds.
_Avoid_: pairing (that is one step inside it), binding, registration (those are cloud-side).

**Pairing**:
The cryptographic handshake that establishes the shared encryption keys and confirms the
device identity; on success the device sets `paired = true`. A prerequisite for, not a
synonym of, provisioning.
_Avoid_: provisioning (the goal), bonding, the BLE-stack sense of "pair".

**WiFi credentials** (creds):
The bundle the device is provisioned with — `ssid`, `password`, and `token` — extracted
from the app's downlink JSON and passed to the callback.
_Avoid_: config, payload, network info.

**Token**:
The short (≤16-char) one-time provisioning token inside the creds, used later by the cloud
to bind the device to the user's account.
_Avoid_: key, secret, auth_key (a different credential — see ambiguities).

**Advertising data** (adv_data):
The ≤31-byte BLE advertisement the device broadcasts unsolicited: flags, the Tuya service
UUID (`0xFD50`), and the `product_key` during Provisioning. Bound control replaces
the product field with a credential-derived encrypted identifier and sets bound flags.
_Avoid_: scan response (the on-demand reply), beacon, broadcast payload.

**Scan response data** (rsp_data):
The separate ≤31-byte payload the device returns when a scanner asks for more: the
encrypted BLE ID, the device name, and the Tuya company ID (`0x07D0`).
_Avoid_: advertising data (the unsolicited broadcast), response packet.

**BLE ID**:
The 16-byte device identifier derived from the `uuid` (used directly when short, compressed
when long) that the app must match during Pairing.
_Avoid_: uuid (the input string), device id, MAC address.

**product_key**:
The static Tuya vendor identifier for the product *family*, embedded in Provisioning
advertising data so the app knows what kind of device this is. Initialization copies
the NUL-terminated identifier and advertises its actual length of 8 to 16 bytes.
_Avoid_: uuid (per-device), auth_key (the secret), schema id (an IoT-Client term).

**uuid**:
The per-device identifier string supplied in config: exactly 16 bytes, or 20 alphanumeric
bytes compressed into a BLE ID. The source identifier, not the derived BLE ID.
_Avoid_: BLE ID (the derived 16-byte value), product_key.

**auth_key**:
The 32-byte per-device shared secret, the root from which Provisioning keys are derived
via MD5; its first 16 bytes also key the AES block returned in the device-info response.
Validated as a 32-byte NUL-terminated string at initialization.
_Avoid_: key (unqualified), token, local_key (an IoT-Client term).

**pair_rand**:
The 6-byte random nonce the *device* generates and sends during device-info exchange; an
input to `key_12` or `key_15` for that exchange.
_Avoid_: server_rand (the app's nonce), IV, salt.

**server_rand**:
The 16-byte random value the *app* sends; cached by the device as the IV and used as an
input to `key_11`.
_Avoid_: pair_rand (the device's nonce), seed.

**key_11**:
The first encryption key, `MD5(auth_key ‖ BLE ID ‖ server_rand)`, used for the early pairing
frames (device-info). The identifier input is the derived 16-byte BLE ID, not the original
20-byte UUID when compression is used. Mode byte `0x0B`.
_Avoid_: key_12 (the later key), session key, auth_key (its input).

**key_12**:
The second encryption key, `MD5(key_11 ‖ pair_rand)`, available after device-info exchange
and used for the pair request/response, net-status, WiFi credentials and big-data channel.
Mode byte `0x0C`; possession of this key alone does not mean Pairing has completed.
_Avoid_: key_11 (the earlier key).

**Encryption mode**:
The one-byte selector at the front of a Packet choosing the cipher: `NONE` (`0x00`),
`KEY_11` (`0x0B`), `KEY_12` (`0x0C`), `KEY_14` (`0x0E`), or `KEY_15` (`0x0F`).
It names *which key*, not the key itself.
_Avoid_: encryption key (the material), cipher suite.

**Bound control**:
Local DP control for an activated device initialized with both `local_key` and
`secret_key`, or entered in-session through Pair binding. Successful Pairing uses
`key_14` / `key_15` and reports pair result 2. The module never activates the device
itself; Unbind drops the form.
_Avoid_: Provisioning, BLE bonding, cloud connection.

**Activation credentials** (`local_key`, `secret_key`):
The saved 16-byte, NUL-terminated strings supplied together for Bound control.
Config-supplied credentials are borrowed for the BLE state's lifetime. Pair binding
installs an internal copy. The names refer to the same
Activation artefact used by the IoT Client, not new BLE-only secrets.
_Avoid_: auth_key, provisioning Token, session key.

**Pair binding** (extended cmd `0x0001`):
The single-mode app delivers Activation credentials in Pairing. The v4.4 payload is 82 bytes without a beacon key or
98 with one: BLE ID, legacy login key, 22-byte virtual device ID, beacon length
and optional key, source, 16-byte login key, 16-byte secret key, and a four-byte
verification prefix of `MD5(login_key || secret_key || auth_key)`. The virtual ID
is a nonempty string with optional zero padding (the real App also sends a
16-byte ID plus six zero bytes). A v4.8 app (the device-info version is now
`4.8`) always appends one AppFlagLength byte — zero counts — plus up to two
AppFlag bytes (bit 0 claims the transparent DP channel, sent only when the
device advertised capability bit 19) and, for mesh-control products
(capability bit 21), a `node_id_len + node_id + net_key_len + net_key` tail
that must consume the frame exactly. Malformed tails reject the binding before
the callback. BLE validates the fields and proof before calling
`activation_info` with equivalent JSON (`appFlag`, `nodeId`, `bleNetKey` ride
along when present) and no schema; the App channel claim also lands in
`app_dp_transport`. Acceptance queues the KEY_12 pair ACK, then installs the bound form
and authorizes the current connection's KEY_15 session using the existing
`pair_rand`. The App can query/control immediately without reconnecting.
`close()` preserves credentials but requires a fresh bound-form handshake. WiFi Pairing and
Pairing with the BLE ID alone retain their existing behavior. Single-mode BLE does not
send the WiFi-only network-status frame `0x001E`. The pair payload carries no schema, and BLE is schema-agnostic: it validates
only wire TLV framing and delegates DP writes/queries to `dp_write` /
`dp_query` when configured (leaving them NULL returns failure ACKs while
binding, reconnects, and data passthrough still work). Product schema
validation and DP state belong to the application or `iot-client`
(`iot_client_init_local()`).
The separate Activation delivery command (`0x001B`) is currently unsupported.
_Avoid_: WiFi credentials, BLE bonding.

**Tuya data passthrough** (cmd `0x001D`):
An opaque, bidirectional payload of up to 258 bytes, defined by the App
(protocol section 8.34). Configure `passthrough` to receive nonempty payloads
and call `tuya_ble_send_passthrough()` explicitly to send them. The SDK does
not interpret these bytes as JSON or DP TLV and sends no automatic response.
Empty and oversized payloads are rejected. Both directions require successful
cryptographic Pairing in the current session form: KEY_12 while unbound or
KEY_15 after a bound-form handshake. Outgoing Frames have `ACK_SN=0` and use
the bounded TX queue; a full queue returns `TUYA_BLE_SEND_BUSY` without
consuming a Frame SN. The receive buffer is borrowed only during the callback.
All access stays on the BLE owner; asynchronous application replies must carry
their originating Connection generation and discard stale results.
_Avoid_: Transparent DP channel (`0x801E`/`0x801F`), legacy WiFi credential
delivery (`0x801B`/`0x801C`), General data passthrough (`0x0023`).

**General data passthrough** (cmd `0x0023`):
An opaque, bidirectional payload of up to `TUYA_BLE_PASSTHROUGH_MAX_LEN` (258)
bytes (`FRM_DATA_PASSTHROUGH_REQ`). Configure `general_passthrough` to receive
nonempty payloads and call `tuya_ble_send_general_passthrough()` explicitly to
send them. Shares the same cryptographic Pairing gate (KEY_12 unbound, KEY_15
bound), length bounds, no-automatic-ACK receive contract, `ACK_SN=0` outgoing
Frames, bounded TX queue backpressure (`TUYA_BLE_SEND_BUSY`), and BLE-owner /
Connection generation discipline as Tuya data passthrough (`0x001D`), while
staying a distinct channel so callers can reply on the matching command.
_Avoid_: Tuya data passthrough (`0x001D`), Transparent DP channel
(`0x801E`/`0x801F`), legacy WiFi credential delivery (`0x801B`/`0x801C`).

**Voice control** (cmd `0x0094`, Hey Tuya):
A 3-byte `[Version][Type][Opcode]` payload flowing both directions in the
established session (any paired form — the App source has no Flag2-bit gate
for it). The device asks for a voice turn with
`tuya_ble_send_voice_control()` — `REQUEST_START`/`REQUEST_STOP`, Version and
Type stay 0 — and the App answers with a fresh `0x0094` frame
(`START_RECORD`/`STOP_RECORD`) or `ERROR_NOTIFY`; there is no same-frame
business ACK, so inbound frames get only a 1-byte frame-level ACK.
App-to-device opcodes fire the `voice_control` callback on the BLE owner. Type 1
delivers error reasons 0 through 6. Check Type before interpreting Opcode. Type 0
also accepts the legacy `ERROR_NOTIFY` opcode. A short payload is dropped without
an ACK. Opcode values verified
against TuyaSmartBLEKit (`ThingSmartAssistantVoiceOpcode`): 0x01/0x02 device
to App, 0x03/0x04/0xE0 App to device, plus the protocol doc's `HEARTBEAT`
(0x05, App to device). The device-info response sets Flag2 bit5 — the
protocol's Hey Tuya capability marker for PV >= 4.8 — whenever a
`voice_control` callback is registered; the observed App does not gate on
it. Audio data itself rides a different
channel (the `0x0090` family); this command only carries the turn control.
_Avoid_: Provisioning, DP TLV, the `0x0090` audio data channel.

**AI voice data** (cmd `0x0091` uplink, cmd `0x0093` downlink):
KEY_15 audio frames carrying `[Version=0][Sn:2 BE][Type][Flag][Length:2 BE][audio]`.
Uplink `0x0091` is unsolicited with Frame `ACK_SN=0`; the App dispatches `0x0091`
to its AI audio consumer and `0x0031` to Alexa. Downlink `0x0093` delivers
App-originated playback frames to `voice_data` on the BLE owner; when Type bit 7
is clear, the SDK answers on `0x0093` with `[Version=0][Sn:2 BE][Type][Flag][Status]`
(`Status=0` accepted, `1` rejected or unhooked), and skips the reply when Type
bit 7 is set. Flag uses the App's `ThingAudioAudioFormat` codes: 1 is 16 kHz
Opus at 32 kbps, 2 is 16 kHz Opus at 16 kbps, both 20 ms CBR. These codes are
distinct from a product's `record_control` DP profile codes (0 for 32 kbps,
1 for 16 kbps). The application owns capture, encoding, decoding and playback;
the downlink buffer is borrowed only during `voice_data`.
`tuya_ble_try_send_voice_frame()` leaves unsent uplink audio with the application
when the TX queue is occupied or the first notification is busy. The
application can then discard it on stop. Once the first fragment is accepted,
the SDK owns the Packet through completion or session close.
_Avoid_: Voice control, DP TLV, Alexa audio (`0x0031`).

**Unbind** (`0x0005`) and **Device reset** (`0x0006`):
App-initiated requests enabled by registering the `unbound` callback. After the
port accepts the `0x00` ACK, the SDK drops Activation credentials, restores the
unbound form and calls the application to wipe persistence. The port owns
disconnecting after the callback.
`prepare_unbind` optionally commits a removal marker before the success ACK.
The application can then finish clearing persistence after a lost link or reboot.
_Avoid_: close (session teardown), deactivation, hardware factory reset.

**key_14**:
The Bound-control device-info key, `MD5(local_key ‖ secret_key)`, mode `0x0E`.
_Avoid_: key_11 (the Provisioning key), local_key (one input).

**key_15**:
The Bound-control Pairing and DP key,
`MD5(local_key ‖ secret_key ‖ pair_rand)`, mode `0x0F`.
Possession alone does not bypass successful Pairing and Frame authorization.
_Avoid_: key_12 (the Provisioning key), key_14 (the device-info key).

**DP TLV**:
A batch of Data Points encoded as DPID (one byte), type (one byte), length
(two bytes, big-endian) and value. Types are raw (0), bool (1), signed value
(2), UTF-8 string (3), enum (4) and bitmap (5). IDs are nonzero and unique
within a batch. BLE validates the representation; the application owns schema,
access policy, hardware effects and the authoritative DP state.
_Avoid_: DP JSON (a conversion format), schema (not carried in the TLV).

**DP callback** (`dp_write`, `dp_query`):
The application boundary for a validated write batch or DPID query. Empty query
means all DPs. Buffers are borrowed only during the callback; return 0 after
copying and accepting work, otherwise a failure ACK is sent. Acceptance is not
proof that the IoT registry or hardware applied the request.
_Avoid_: provisioning callback, automatic cloud dispatch.

**DP report**:
An explicit `tuya_ble_dp_report()` (`0x8006`) or
`tuya_ble_dp_report_with_time()` (`0x8007`) call on the BLE owner. A query-response
flag distinguishes requested state from unsolicited status. The application
supplies timestamped reports' UTC seconds. Neither reports nor query ACKs
publish MQTT, clear MQTT dirty bits or automatically generate another report.
_Avoid_: ACK (acceptance only), cloud report.

**Connection generation** (`connection_generation`):
The application-visible fence that changes on session close, unbind, and accepted
device-info re-query. Queued DP work and report completions copy their original
generation; the application discards stale completions before using a newer
Pairing exchange. All BLE state access remains on the BLE owner.
_Avoid_: Frame SN, WiFi scan token, synchronization primitive.

**Frame**:
The plaintext protocol unit: a 12-byte header (`sn`, `ack_sn`, `cmd`, `data_len`) + payload
+ 2-byte CRC16. The unit a `cmd` (`TUYA_BLE_CMD_*`) operates on.
_Avoid_: packet (the encrypted wrapper), segment, message.

**Packet**:
The encrypted wrapper actually sent over BLE: `[encryption mode][IV?][ciphertext-of-Frame]`.
_Avoid_: frame (the plaintext inside), trsmitr segment (the link chunk).

**Trsmitr**:
The BLE link-layer segmentation/reassembly scheme that splits a Packet too large for one
GATT write into sequenced sub-chunks and rebuilds it on the other side.
_Avoid_: fragmentation, MTU chunk (informal), framing.

**Sequence number** (sn / last_rx_sn):
`sn` is the device's outgoing per-Frame counter; `last_rx_sn` is the last incoming SN
accepted by the Frame authorization gates, echoed back as `ack_sn`. Acceptance here does
not guarantee that the command's payload was applied.
_Avoid_: trsmitr seq (the Packet counter), subpacket number (the segment counter), index.

**Provisioning callback** (cb):
The app-supplied function that receives valid WiFi credentials after their acknowledgement
and any queued Packets have been accepted by the port's send callback. This is not proof
that the phone received the acknowledgement, nor that WiFi join or cloud activation succeeded.
_Avoid_: handler, listener, hook.

**Big-data channel**:
The encrypted `0x801E` downlink / `0x801F` uplink carrying a two-byte flag, two-byte
subcommand and subcommand payload. WiFi-list and provisioning-status replies carry JSON.
_Avoid_: legacy transparent channel (`0x801B`/`0x801C`), Trsmitr (the outer transport).

**WiFi list**:
Nearby access points returned for subcommand `0x0003`, each described by `ssid`, `rssi`
and `sec`. Entries are ordered strongest-RSSI first within the retained scan results and
limited by the requested count and response size. This is discovery, not WiFi credentials.
_Avoid_: scan response data (BLE discovery), provisioning result.

**Scan provider** (`wifi_scan_request`):
The port-owned asynchronous WiFi scanner. It receives a requested count, optional country
code and scan token; it later hands results back on the BLE owner context. The SDK does
not drive the WiFi radio itself.
_Avoid_: provisioning callback (credential delivery), BLE scanner.

**Scan token** (`wifi_scan_token`):
The nonzero identifier of one outstanding WiFi scan. A completion must carry the token
issued with its request; it must not borrow the current token from a newer request.
_Avoid_: token (the cloud provisioning credential), Frame SN, connection handle.

**Radio capability** (`comm_ability`):
The capability bits advertised in scan response data and device-info: single-mode BLE
(`TUYA_BLE_COMM_ABILITY_BLE`, `0x0001`) and the bands 2.4 GHz (`0x0004`) and 5 GHz
(`0x0008`). `0x0001` is not a band: it makes the app classify the device as single-mode
BLE, so Pairing installs a Pair binding over BLE and the app never sends WiFi credentials.
Zero selects the 2.4-GHz default; advertising a band does not enable it.
_Avoid_: WiFi-list capability, PSK3.0 support.

**Device capability** (`dev_capability`):
The 3-byte device-capability field of the device-info (`0x0000`) response
(`TUYA_BLE_DEV_CAP_*`). `TUYA_BLE_DEV_CAP_TRANSPORT_DP` (bit 19) makes the app claim the
transparent DP channel through `AppFlag` bit 0 of the pair request and route DP over
`0x801E`/`0x801F`; `TUYA_BLE_DEV_CAP_BLE_MESH_CTRL` (bit 21) makes it append `node_id`
and `ble_net_key` to the pair request. Zero falls back to the legacy default
`TUYA_BLE_DEV_CAP_LEGACY` (bit 8). Set a bit only when the port implements the behaviour.
_Avoid_: radio capability (the `comm_ability` bits), device type.

**Provisioning status**:
The `type`/`stage`/`status` report on big-data subcommand `0x0004`. The current query
response is fixed at `{"type":1,"stage":0,"status":0}` (CFG); it is not live WiFi-join
or activation progress, and there is no active stage-reporting API.
_Avoid_: net-status (`0x001E`, the separate legacy notification), activation result.

**BT device info** (cmd `0x0060`):
A Classic Bluetooth state query answered on any paired session. The reply is
`[Status][mac:6][ctkd:1][paired:1][connection_state:1][name_len:1][name]` — 11 bytes plus
`name_len`. The `bt_info` callback fills `tuya_ble_bt_info_t` on the BLE owner;
`connection_state` is 0 disconnected, 1 connecting, 2 connected, and `name` holds UTF-8
bytes without a required terminator. `Status=0` only when a callback is registered and
returns 0, `name_len` fits `TUYA_BLE_BT_NAME_MAX_LEN`, `connection_state` is at most 2 and
`mac` is not all zeros; otherwise the reply is `Status=1` followed by ten zero bytes.
_Avoid_: device info (the BLE `0x0000` response), BT status.

### Flagged ambiguities

- **"key"** is badly overloaded: *auth_key* (the 32-byte root secret), *product_key* (the
  vendor family id, not secret), the Activation credentials *local_key* / *secret_key*,
  *key_11* / *key_12* / *key_14* / *key_15* (the derived encryption keys), and the creds
  *token*. Never write "key" unqualified.
- **"id"** is overloaded: *BLE ID* (16-byte, derived), *uuid* (the input string), and the
  Tuya *company id* (`0x07D0`). Name which.
- **"rand"** is two different nonces from two different parties: *pair_rand* (6 bytes, from
  the device) and *server_rand* (16 bytes, from the app). They feed different keys.
- **Frame vs Packet vs Trsmitr segment** are three nested layers: a Frame (plaintext, with
  CRC) is encrypted into a Packet (with mode + IV), which Trsmitr may split into segments to
  fit the BLE MTU. Use the precise word for the layer you mean.
- **adv_data vs rsp_data** are both ≤31-byte BLE payloads but for different phases: adv_data
  is the unsolicited broadcast; rsp_data is the on-demand scan response.
- **"len"** is overloaded: *data_len* (a Frame's payload size), *enc_pkt_len* (a Packet's
  size), and *rx_total_len* (the full reassembled length across Trsmitr segments). Qualify
  it.

## Invariants

- In Provisioning, credential delivery and inbound big-data require cryptographic
  Pairing and KEY_12. In Bound control those commands are disabled; DP writes
  (`0x0027`) and queries (`0x0003`) require cryptographic Pairing and KEY_15.
  KEY_11/KEY_12 can never authorize Bound control, and Provisioning cannot accept DP
  control. There is no automatic fallback between these modes.
  The compatibility `set_paired(true)` setter cannot grant authorization. Frame bounds,
  CRC, mode, command authorization and a nonzero increasing SN are checked before
  dispatch. Payload validation follows dispatch, so a rejected JSON payload can still
  consume its Frame SN. While credentials await delivery, further credential requests
  are ignored without replacing the pending credentials or enqueueing another ACK.
- Pair binding requires single-mode BLE capability, the unbound KEY_12 handshake,
  a matching BLE ID and a verified credential pair. Invalid or truncated fields,
  an invalid proof, or a missing/rejecting persistence callback produce a failure
  pair ACK without installing the credentials. Bound Pairing never replaces keys
  from the request. The first successful pair ACK remains encrypted with KEY_12,
  including when notification backpressure delays its delivery past the form flip.
  This verified Pairing authorizes KEY_15 traffic on the existing handshake.
  Session close clears authorization and keeps the in-session credentials.
  Direct `tuya_ble_prov_bind()` copies the credentials as well and requires a fresh
  bound handshake. It refuses an already-bound state.
- Unbind and Device reset require the bound session, cryptographic Pairing and a
  configured `unbound` callback. After the success ACK (`0x00`) drains, they wipe
  installed credentials, restore unbound advertising and fire the callback. A
  successful `prepare_unbind` commits removal across send failure or disconnect.
  Configurations that omit it preserve credentials if the ACK cannot drain.
- Ports must call `tuya_ble_prov_close` on GATT disconnect/host reset. The historical
  `reset_conn` clears transport queues and pending credential/scan delivery but preserves
  Pairing, keys and Frame SN counters; it is not a session close.
- One BLE owner drives RX, TX-ready and monotonic tick. Never call MQTT from this
  context. DP callbacks must not block or reenter BLE state. Copy work to the IoT
  owner before calling `iot_dp_apply_local_batch()`; queue explicit reports back
  to the BLE owner. Send callbacks copy before returning: 0 accepted, 1 busy,
  other failure.
- Trsmitr continuation segments contain only subpacket number and data. Version and
  Packet sequence appear in the first segment only; Frame SN is a separate counter.
- TX adds CBC padding only to non-aligned Frames. RX accepts block-aligned ciphertext
  and locates the Frame/CRC using the declared `data_len`; bytes after the CRC are
  ignored, not validated as padding or stripped. This accepts the real app's extra
  full padding block on an aligned Frame. Never infer Frame length from its last byte.
- Trsmitr uses bounded per-state reassembly and a four-Packet TX queue. Notifications
  fit both the GATT payload budget (default 20 bytes) and the peer's PacketMaxSize.
  The port drives TX-ready/tick retries after busy; tick discards incomplete RX after
  10 seconds and closes session state after a stalled TX reaches 10 seconds.
- Ports supply a full-fill CSPRNG. Optional `random_fn` reports the number of bytes
  filled; partial output fails the exchange. The legacy void HAL cannot report errors.
- Initialization copies the 8- to 16-byte product_key. Other config strings are
  borrowed and NUL-terminated. auth_key is 32 bytes and uuid is 16 bytes or 20
  alphanumeric bytes. Both Activation
  credentials absent means Provisioning; both present and exactly 16 bytes means
  Bound control. A partial or malformed pair fails initialization. Stop the port
  before reinitializing with different Activation credentials, and discard work
  queued for the old state. Close wipes session material while retaining borrowed
  configuration for reconnect. Recompile consumers when
  the public state layout changes. Initialize PAL/cJSON hooks with `iot_init()` before
  JSON parsing; never create a second allocator binding.
- In Provisioning, a configured scan provider enables scan-response flag bit 5 and appends the
  device-info capability tail `00 01 03` (CombosFlag bits 0 and 1: WiFi list and
  provisioning status). Without a provider these additions are absent; `comm_ability`
  alone does not enable them. The NimBLE example configures a provider. These advertised
  bits do not establish support for a complete PSK3.0/fallback activation exchange.
- WiFi credentials arrive through transparent command `0x801B` subcommand `0x0001`
  (two-byte flag + two-byte subcommand + JSON) or direct command `0x0021` used by
  pure-HarmonyOS apps. The direct command carries bare JSON with exactly one
  trailing NUL and returns a single STATE byte (`0` = accepted). Both carry the
  same `{ssid,pwd,token}` object and use the same Pairing gate and pending credential
  state. BLE diagnostics omit credential JSON and plaintext credential Frame dumps.
- Big-data uplinks set flag bit 0 (`0x0001`, response requested). Downlinks with flag
  bit 1 set (big-data segmentation) are rejected; this is separate from supported
  Trsmitr segmentation. Only subcommands `0x0003` and `0x0004` are handled.
- Only one WiFi scan may be outstanding. Missing providers, scan-start failures and
  concurrent queries produce an empty list; a concurrent query leaves the existing
  scan pending. Invalid/missing `cnt` defaults to 10, positive values clamp to 20.
  Completion retains at most the first 20 APs, sorts them by RSSI, then limits the
  count and fits whole entries into a 974-byte JSON budget. SSIDs are JSON-escaped.
- Scan completions must run on the BLE owner context with their original token.
  The SDK rejects mismatched tokens and invalidates pending scans on close,
  transport reset and accepted device-info re-query. Radio cancellation and safe
  cross-task result delivery remain port responsibilities. There is no SDK scan
  deadline; a provider that never completes leaves the scan pending until reset.
- The NimBLE port owns a WiFi scan worker; the SDK itself still has no worker. Request
  and result queues copy the original token with the data. The BLE-owner tick drains
  results; the worker never accesses SDK state or the NimBLE event queue. Cancellation
  discards delivery but occupies the scan slot until the radio operation returns.
  Application-side stop waits for the BLE owner and worker before releasing resources;
  a stalled radio operation can therefore delay stop. Before joining WiFi, the demo
  stops the scan radio and starts STA with credentials to get a fresh STA_START event.
- An accepted device-info re-query clears Pairing/authorization and generates a new
  pair_rand. It still requires an increasing Frame SN and an empty TX queue; it does
  not reset SN counters or cancel the port's radio operation. Session close and
  accepted device-info re-query change `connection_generation`; queued report
  completions must not cross that boundary.
- DP TLV validation rejects a malformed batch before invoking the application.
  The [BLE-only product examples](../../examples/esp-idf/ble-only/README.md)
  and [BLE-only example](../../examples/esp-idf/pair/pair-by-ble-only/README.md)
  submit ordinary DP writes to the IoT Client for schema validation and atomic
  commit. The earphones handle recording commands separately, while leaving
  `dp_write`/`dp_query` unset supports schema-less Activation and passthrough.
  `tuya_ble_dp_to_json()` serializes a validated batch as bare JSON, using Base64
  for raw values. Query requests and writes do not automatically report state.

## Example dialogue

> **Dev:** The bulb is broadcasting — what's actually in that advertisement?
> **Expert:** The adv_data: flags, the Tuya service UUID `0xFD50`, and your product_key, so
> the app recognises the product family. When the app scans for more, it gets the rsp_data —
> the encrypted BLE ID plus the device name.
> **Dev:** Then the app connects and we're paired?
> **Expert:** Not yet. The app sends a device-info request; we reply with our pair_rand,
> encrypted under key_11 — that's `MD5(auth_key ‖ BLE ID ‖ server_rand)`, where server_rand is
> the IV the app just gave us. Only after the app sends a pair request whose BLE ID matches
> ours do we set `paired = true` and answer under key_12.
> **Dev:** And the actual WiFi details?
> **Expert:** The app sends a Frame encrypted with key_12 containing JSON with ssid, pwd,
> and token. It uses either the transparent channel or the direct `0x0021` command.
> The SDK acknowledges the credentials and fires the provisioning callback after the port
> accepts the queued Packets. The application joins WiFi and completes activation.
> **Dev:** Why does a single message sometimes arrive in pieces?
> **Expert:** That's Trsmitr — the link layer splits a Packet bigger than the BLE MTU into
> sequenced segments and reassembles them before we ever see the Frame. Don't confuse its
> per-segment seq with the Frame's `sn`/`ack_sn`, which order whole messages.
