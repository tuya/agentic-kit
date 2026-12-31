# Activation installation is shared

Token, tokenless and QR code Activation return credentials and optional schema metadata.
Single-mode BLE receives the same device credentials through Pairing and uses an
optional firmware schema. Both use the IoT Client to install the Activation artefact and
initialize the DP registry.

`iot_client_init_local()` installs an Activation artefact without starting any
network operations. A device using only BLE data passthrough can omit the schema
and keep its credentials across reconnects. The client skips snapshot restoration
and disables DP operations in that case. With a nonempty schema, Local Activation
requires the entire schema and any saved snapshot to be valid, restores saved
values and initializes missing values from defaults.

Cloud Activation and restart also validate the entire schema. With a missing or invalid schema the client
retains credentials and any schema ID, skips DP state restoration and passes
DP sets to the raw message callback. A later valid upgrade enables DP control.
This lets devices use MQTT, OTA and AI without a DP registry. A product with both
BLE and MQTT control routes both inputs to the same IoT Client and serializes DP
admission, state access, and schema upgrades on its application owner context.

Cloud Activation installs the Activation artefact before trying the device MQTT
connection. Token and QR code entry points return the activated client even when
that connection fails. Applications that need durable credentials before the
first device MQTT attempt opt out of automatic connection, save the artefact,
and call `iot_client_connect()` themselves.

The application owns persistence. The ESP-IDF BLE-only examples save the
device identity and credentials in one NVS record. The product examples also
store the firmware schema identity and a non-RAW DP snapshot in that record.
The application commits local acceptance before the Pairing ACK so a reset
can restore the binding even if the App missed the ACK. The application
also saves a removal marker before accepting an App Unbind. It can complete
cleanup after disconnect or restart. A DP write ACK indicates local admission;
the NVS snapshot is saved by the application after handling the request. A
monotonic application tick retries failed snapshot writes and removal-marker
cleanup while the BLE link is down. A new accepted binding replaces any pending
removal marker and cancels its erase. The ESP-IDF NVS adapter and host fault
tests exercise the same application recovery logic.
