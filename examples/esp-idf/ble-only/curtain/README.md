# Curtain (b9pa4ubn)

From the repository root, run `cd examples/esp-idf/ble-only/curtain` to enter this project. Follow the [build and binding instructions](../README.md#build-and-run) for first-time setup. Once configured, run `idf.py build flash monitor` here.

This demo implements the BLE panel and device state for schema `000002c84v`. It has no audio dependency or voice control callback. Every boot clears its saved NVS binding record (`ble_only_start_unbound()`) so the board starts in `(unbound)` Pairing state for repeated testing; switch to `ble_only_start()` to persist bindings and matching non-RAW DP snapshots across reboots.

The [product definitions](../../../common/ble-only/curtain.h) put all 19 DPs in the IoT registry, including the read-only three-bit fault bitmap (DP 12). All 19 DPs use their original wire types.

See the [curtain DP table](../../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/tutorials/ble-only/curtain.md#curtain-dps-dps) for access modes and valid values.

## Verify panel control

On a fresh binding, DP 1 and DP 109 start at `stop`. Send an open command and set a target of 75%. Query DP 1 and DP 2 to check the panel response. A write containing a read-only DP or an out-of-range target rejects the entire batch.

Check the [DP logs](../README.md#dp-logs) for `DP write accepted id=2 type=VALUE len=4 value=75`. Querying DP 3 before the first position measurement logs `DP query skipped id=3 (no measurement)`.

## Connect hardware

The demo logs accepted commands. It has no motor driver. In [main.c](main/main.c), forward accepted writes from `on_dp_write` to your actuator. In `process_ble`, pass real measurements from a board queue to `ble_only_reports_set_status(&s_reports, s_persistence.client, id, value)` on the NimBLE owner. The adapter validates and queues the update. Until then, queries omit the corresponding status. Setting DP 2 never changes DP 3.

DP 12 uses the BLE bitmap type and a one-byte value. For example, a hardware fault value of 5 yields the TLV `0C 05 00 01 05`. A value of 8 is rejected.

Run the [BLE host tests](../../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/reference/tuya-ble.md#verification-and-boundaries-verification) to check the protocol without a board.
