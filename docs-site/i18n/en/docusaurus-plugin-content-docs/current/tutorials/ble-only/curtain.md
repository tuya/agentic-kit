---
title: Curtain (b9pa4ubn)
sidebar_label: Curtain
---

# Curtain (`b9pa4ubn`)

Use the Tuya App to test curtain commands, target position and status queries. The example supports 19 DPs and logs accepted commands. Moving a physical curtain requires a motor driver and sensors.

## Configure and flash {#setup}

This project includes [BLE-only Activation](../ble-only-activate.md). To configure it for the first time, activate ESP-IDF 5.5.2 and run these commands from the repository root.

```sh
git submodule update --init --recursive
cd examples/esp-idf/ble-only/curtain
idf.py set-target esp32s3
idf.py menuconfig
```

Open **Curtain (b9pa4ubn)** and enter the [Device UUID and Device Auth Key](../../get-authkey.md) issued for the fixed product ID `b9pa4ubn`. Each project has its own `sdkconfig`. Save and exit. For subsequent builds, run `idf.py build flash monitor` here. Repeating `set-target` creates a new configuration.

```sh
idf.py build
idf.py flash monitor
```

If the monitor shows `(unbound)`, enable Bluetooth and network access on the phone and add `AKBLE` in the Tuya App. If the monitor shows `Started BLE-only activation example (bound)`, reconnect instead. To reuse a binding, keep the same product ID, Device UUID and Auth Key and preserve NVS. See [troubleshooting](../ble-only-activate.md#troubleshooting) for busy ports or missing devices.

## Verify panel control {#panel}

1. On a fresh binding, query DP 1 and DP 109. Both start at `stop`.
2. Send an open command and set DP 2 to 75%. Look for `Target position 75%` on the monitor. Query DP 1 and DP 2 and verify the panel receives the current values via `0x8006`.
3. Reboot and reconnect to query the saved target. The firmware restores the matching non-RAW snapshot. A read-only, out-of-range or mistyped write rejects the entire batch.

At the default INFO level, filter the serial monitor for `ble_only: DP` to see `DP write accepted id=2 type=VALUE len=4 value=75`. Querying the target logs `DP query reply queued id=2` when the reply enters the BLE queue. Querying the actual position before the first measurement logs `DP query skipped id=3 (no measurement)`. For rejected batches, check the error code and reason after `DP write batch rejected`.

## Curtain DPs {#dps}

The SDK validates 18 entries in product schema `000002c84v`. The BLE adapter handles read-only DP 12 separately to preserve its bitmap type.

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

Run these commands from the repository root to test the BLE protocol and example logic on the host. No board is required.

```sh
git submodule update --init --recursive
cmake -S . -B build -DAGENTIC_KIT_BUILD_TESTS=ON -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build --target tuya_ble_test -j 4
ctest --test-dir build -R '^tuya_ble_test$' --output-on-failure --no-tests=error
```
