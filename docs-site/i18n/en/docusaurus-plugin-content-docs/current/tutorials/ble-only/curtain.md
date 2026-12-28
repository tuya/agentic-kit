---
title: Curtain (b9pa4ubn)
sidebar_label: Curtain
---

# Curtain (`b9pa4ubn`)

Use the Tuya App to test curtain commands, target position and status queries. The example supports 19 DPs and logs accepted commands. Moving a physical curtain requires a motor driver and sensors.

## Configure and flash {#setup}

Follow the [shared ESP-IDF setup](../ble-only-activate.md#panel-validation) for **Curtain (b9pa4ubn)**. Enter the credentials issued for this product.

After [building and flashing](../ble-only-activate.md#esp-idf-build), add the curtain using the [`(unbound)` steps](../ble-only-activate.md#binding). Every boot clears its local binding. See [troubleshooting](../ble-only-activate.md#troubleshooting) if needed.

## Verify panel control {#panel}

1. On a fresh binding, query DP 1 and DP 109. Both start at `stop`.
2. Send an open command and set DP 2 to 75%. Look for `Target position 75%` on the monitor. Query DP 1 and DP 2 and verify the panel receives the current values via `0x8006`.
3. Disconnect Bluetooth and reconnect from the App without rebooting the board to query the target again. A read-only, out-of-range or mistyped write rejects the entire batch. Rebooting clears the local binding for repeated pairing; switch `ble_only_start_unbound()` to `ble_only_start()` in `main/main.c` to persist bindings and matching non-RAW snapshots across reboots.

At the default INFO level, filter the serial monitor for `ble_only: DP` to see `DP write accepted id=2 type=VALUE len=4 value=75`. Querying the target logs `DP query reply queued id=2` when the reply enters the BLE queue. Querying the actual position before the first measurement logs `DP query skipped id=3 (no measurement)`. For rejected batches, check the error code and reason after `DP write batch rejected`.

## Curtain DPs {#dps}

The SDK validates all 19 entries in product schema `000002c84v`, including the read-only three-bit fault bitmap (DP 12).

| DP | Access | Values |
| --- | --- | --- |
| 1 | Read/write | `open`, `stop`, `close`, `continue` |
| 2 | Read/write | Target position, 0–100 |
| 3 | Read-only | Measured position, 0–100 |
| 7 | Read-only | `opening`, `closing`, `finish` |
| 10, 111 | Read-only | 0–120000 |
| 12 | Read-only | Fault bitmap, 0–7 |
| 101, 105, 106, 108, 112 | Read/write | Boolean |
| 102 | Read/write | RAW bytes |
| 103 | Read/write | `left`, `right` |
| 104 | Read/write | `none`, `start`, `end`, `continue` |
| 107 | Read/write | 0–1440 |
| 109 | Read/write | `left`, `stop`, `right` |
| 110 | Read-only | `full`, `medial`, `poor` |
| 120 | Read/write | 0–600 |

## Connect hardware feedback {#hardware}

In `main/main.c`, forward validated commands from `on_dp_write()` to the motor driver. Drain the hardware queue in `process_ble()` on the NimBLE owner and call `ble_only_reports_set_status(&s_reports, s_persistence.client, id, value)` to update and report measurements. Queries omit DP 3 until a measurement arrives. Writing DP 2 leaves DP 3 unchanged.

DP 12 carries three fault bits in one byte. For example, fault value 5 produces `0C 05 00 01 05`. The adapter rejects 8. See [BLE state reports](../../reference/tuya-ble.md#reporting).

## Host protocol tests {#host-tests}

Run the [BLE host tests](../../reference/tuya-ble.md#verification) without a board to verify curtain panel commands and status reports.
