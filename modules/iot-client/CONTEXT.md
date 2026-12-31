# IoT Client (Device ↔ Tuya Cloud)

The device-side context that authenticates a device with the Tuya cloud and exchanges
device state over MQTT: activation, the Data Point model, and DP reporting/downlink.

## Language

**Monotonic time**:
An elapsed-time clock exposed by `pal_t.time_ms`, used for deadlines and retry
intervals. Its epoch is local to the platform's current run; it does not name a
calendar date and must not be substituted for a UTC timestamp in a cloud request.
The FreeRTOS PAL's monotonic clock resolution follows the kernel tick frequency.
_Avoid_: wall-clock time, UTC timestamp (when referring to this elapsed-time clock).

**UTC timestamp**:
Wall-clock time exposed by `pal_t.wal_clock_time` as milliseconds since the Unix epoch,
with no timezone offset. Cloud signing/reporting converts it to seconds; it may
step forwards or backwards when the application synchronizes the clock. The
application establishes UTC before cloud requests; the SDK never synchronizes
it in the background. The FreeRTOS default reads libc `gettimeofday()`; a platform
whose UTC source is not exposed there can replace the PAL callback before
initialization. See [ADR 0003](docs/adr/0003-pal-separates-utc-and-monotonic-time.md).
_Avoid_: uptime, monotonic time (when referring to a cloud timestamp).

**Data Point (DP)**:
A single addressable unit of device state or capability, identified by a numeric id
(1–255) and typed by the product schema.
_Avoid_: attribute, property, point, tag.

**Schema**:
A product's complete, versioned set of DP definitions — each DP's id, type, access mode,
and value constraints — carried as a nonempty JSON array. Every DP must
be valid for the registry to be installed. Cloud Activation and restart can
continue without DP operations. Local Activation accepts an omitted schema
but rejects a nonempty invalid schema.
_Avoid_: model, profile, template.

**Schema ID**:
The stable identifier for a product's DP-set; it survives schema-version upgrades and is
the key used to fetch the newest schema.
_Avoid_: product key (a different credential).

**DP type**:
The data kind of a DP: one of `bool`, `value` (integer), `string`, `enum`, `raw`, `bitmap`.

**Access mode**:
A DP's read/write direction from the cloud/app's point of view: `ro` (report-only —
device→cloud), `wr` (write-only — cloud→device), or `rw` (both). The device may report
`ro` and `rw` DPs but not `wr`; the cloud may set any DP on downlink, so the access mode
only restricts device-initiated writes (to `wr` DPs).
_Avoid_: permission.

**DP state**:
The device's current values for its DPs, serialisable as a `{"dps":{...}}` document for
persistence and restore.
_Avoid_: snapshot (reserve that for the serialised form), payload.

**Report** (uplink):
A device→cloud push of current DP values.
_Avoid_: publish (that is the transport verb), sync, send.

**Publish confirmation**:
The broker's MQTT QoS 1 PUBACK, matched to the Packet ID on the same connection.
Publish calls enqueue the message. The application's MQTT processing thread
owns the connection and sends queued messages in order. Confirmation arrives on
that thread, and the deadline starts when local sending succeeds.
_Avoid_: delivery confirmation (the broker does not confirm subscriber processing).

**Downlink** (DP set):
A cloud→device message that sets DP values.
_Avoid_: command, control, write.

**AI control notice**:
An authenticated MQTT protocol-9000 business message delivered through
`ai_ctrl_callback_t`, independently of the RTC TCP Connection. The IoT Client
validates and exposes the notice; the application owns playback interruption,
Event correlation, and any TAI action.
_Avoid_: DP set, TAI Event, injected callback.

**Local DP control**:
An application-authenticated BLE request applied as an array of
`iot_dp_write_t` entries through `iot_dp_apply_local_batch()`.
It shares the schema, DP state and application
DP callback with cloud downlink, but marks its writes dirty for a later cloud
report. The complete batch and notification snapshots are prepared before
commit; failures leave state unchanged. Persistence fires before DP callbacks,
outside the lock. The application owns authentication and channel reporting.
Each DP ID must be unique within the batch.
Transport adapters can read a registered DP's type and read-only metadata with
`iot_dp_get_schema_info()` before normalizing their input.
_Avoid_: cloud downlink (its writes remain clean), Report (an outbound action).

**Activation** (on-boarding):
First-time provisioning that authenticates the device and returns its credentials
(devid / secret_key / local_key) and, when available, its schema and schema ID.
Token and QR code Activation retain these credentials even if the first device
MQTT connection fails. The application can persist them and retry the connection.
_Avoid_: pairing, registration, binding (those are app/cloud-side terms).

**OpenSDK Activation**:
Cloud Activation using the factory uuid and authkey without a provisioning token.
The application supplies the region. ATOP carries the fixed `open_sdk` token and
the `opensdk` option. The returned client retains its credentials if the first
device MQTT connection fails. The application can persist them and retry.
**Local Activation**:
Installation of an existing Activation artefact through `iot_client_init_local()`.
It restores DP state against the supplied schema and fills in schema defaults.
With a NULL or empty schema it retains credentials and skips DP restoration.
The device does not need network access for installation or local DP control.
See [ADR 0004](docs/adr/0004-activation-installation-is-shared.md).

**Activation artefact**:
The device ID, secret key, and local key with the corresponding schema and schema ID
when available. The application associates any persisted DP snapshot with that schema.

**OpenSDK Cloud Activation**:
The developer's cloud project activates a factory-authorized device through
OpenAPI and provisions the returned credentials and schema onto the device.
In the two-stage flow, the project issues a device Activation token and the
device completes Activation through ATOP.

**Device binding status**:
The cloud's current verdict for an activated device: `enable` (still bound),
`reset` (binding removed), or `reset_factory` (factory reset requested). Queried
through `tuya.device.info.sync` when an application needs to check after missed
MQTT notices. This is distinct from DP state and MQTT connection state.
The query requires `devid` + `secret_key` from a prior Activation but no IoT client
instance, so it remains available after a client initialization failure or reset.
_Avoid_: device state, sync state.

**Schema upgrade**:
Replacing the device's schema with a newer version for the same Schema ID, fetched by
the application polling the cloud (there is no MQTT schema-change notification).
The IoT Client commits the new schema and DP state together, preserving compatible
values and pending reports. A rejected candidate leaves the active schema and DP state intact.
See [ADR 0005](docs/adr/0005-schema-upgrade-is-atomic.md).
_Avoid_: migration, update (too generic).

**ATOP interface**:
A named device-side HTTP service in the cloud, identified by the pair `api` name and
`version` — e.g. `tuya.device.upgrade.get` v4.4. Nothing else distinguishes one from
another.
_Avoid_: interface (too generic), HTTP request (that is the transport).

**Envelope**:
The outer `{success, result, t, errorCode, errorMsg}` structure wrapping every ATOP
response. A well-formed envelope does not mean the call succeeded: `success` is a
separate verdict, and a rejection carries `errorCode` instead of `result`.
_Avoid_: response, payload.

**Named wrapper**:
A typed SDK function covering one ATOP interface — it builds the request body, parses
the result into a struct, and defines who frees what. E.g. `iot_ota_check_upgrade()`.
_Avoid_: 封装 / wrapping (verb, ambiguous about which layer), packaging.

**Generic call**:
The public entry point (`iot_atop_call()`) that reaches any ATOP interface by `api` +
`version`, JSON in and JSON out, with no typing. Signing and encryption still happen
inside the SDK.
_Avoid_: passthrough (implies unsigned, which it is not), raw call.

### Flagged ambiguities

- **"state"** is overloaded: *DP state* (the values), *schema* (the definitions), and
  *connection state* (MQTT up/down) are three different things — always qualify it.
- **"update"** is overloaded: *DP set* (cloud changes a value) vs *schema upgrade*
  (the DP definitions change). Use the specific term.
- **"封装" / "wrap"** is overloaded when talking about cloud interfaces: adding a
  *named wrapper* to the SDK is a different act from calling an interface through the
  *generic call*. Say which one — "does this need a named wrapper?" is answerable,
  "should we wrap this?" is not.

## Example dialogue

> **Dev:** When the cloud turns the light on, that's a downlink?
> **Expert:** Right — a downlink DP set on DP 1 (a `bool`, `rw`). We update the local DP
> state and call the app's DP callback. We don't report it back; the cloud already knows.
> **Dev:** And when the device itself changes — say a sensor reading?
> **Expert:** The app sets the DP locally, which marks it dirty, then reports it (uplink).
> A report is the only thing that refreshes the cloud's cached DP state.
> **Dev:** What if the product gains a new DP later?
> **Expert:** That's a schema upgrade, not a DP set. Same Schema ID, newer schema; the app
> polls for it, we rebuild the registry, and the app persists the new schema.
