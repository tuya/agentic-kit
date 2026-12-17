# Activation installation is shared

Token and QR code Activation return device credentials and optional schema metadata.
Single-mode BLE receives the same device credentials through Pairing and uses a
firmware schema. Both use the IoT Client to install the Activation artefact and
initialize the DP registry.

`iot_client_init_local()` installs an Activation artefact without starting any
network operations. It requires a usable schema, restores a matching DP snapshot,
and initializes values absent from the snapshot. Cloud Activation remains able to
initialize in loose mode when the cloud provides no schema. A product with both
BLE and MQTT control routes both inputs to the same IoT Client and serializes DP
admission, state access, and schema upgrades on its application owner context.

Cloud Activation installs the Activation artefact before trying the device MQTT
connection. Token and QR code entry points return the activated client even when
that connection fails. Applications that need durable credentials before the
first device MQTT attempt opt out of automatic connection, save the artefact,
and call `iot_client_connect()` themselves.

The application owns persistence. The ESP-IDF BLE-only example saves a single NVS
record with the device identity, credentials, firmware schema identity, and DP
snapshot. The record records local acceptance before the Pairing ACK; it can be
restored after a reset even when the App did not receive the ACK. The application
also saves a removal marker before accepting an App Unbind. It can complete
cleanup after disconnect or restart. A DP write ACK indicates local admission;
the NVS snapshot is saved by the application after handling the request. A
monotonic application tick retries failed snapshot writes and removal-marker
cleanup while the BLE link is down. A new accepted binding replaces any pending
removal marker and cancels its erase. The ESP-IDF NVS adapter and host fault
tests exercise the same application recovery logic.
