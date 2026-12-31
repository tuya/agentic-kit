---
title: SmartCurtain
sidebar_label: SmartCurtain
---

# SmartCurtain

Use the Tuya App to test curtain commands, target position and status queries. The example supports 19 DPs and logs accepted commands. Moving a physical curtain requires a motor driver and sensors.

## Configure and flash {#setup}

Run from the repository root:

```sh
git submodule update --init --recursive
cd examples/esp-idf/ble-only/curtain
idf.py set-target esp32s3
idf.py build flash monitor
```

`set-target` is needed only on first setup; after that, run `idf.py build flash monitor` in the project directory. For multiple serial ports, use `idf.py -p PORT build flash monitor`.

The `menuconfig` menu is **Curtain (b9pa4ubn)**. The example pre-populates demonstration Device UUID and Device Auth Key values, so it can be built and flashed directly; use `idf.py menuconfig` to replace them when using your own device. The product ID is fixed to `b9pa4ubn`.

## Add device {#binding}

After flashing and starting the serial monitor, if the log shows `(unbound)`, add the device in the Tuya App:

<div className="app-screenshots">

1. Tap **Add Device** on the Tuya App home page.

   ![Tap Add Device in the Tuya App](../../images/ble_only_add_device.jpg)

2. Select the **SmartCurtain** device icon. The device starts activation.

   ![Select the SmartCurtain device icon](../../images/ble_only_curtain_select.jpg)

3. The device shows activation success. Tap **Done** to enter the device control panel automatically.

   ![SmartCurtain activation succeeds](../../images/ble_only_curtain_success.jpg)

</div>

`Accepted BLE Activation credentials` in the serial log means the credentials were saved. Reboot the board; when the log shows `(bound)`, open the existing device in the App and reconnect. The device restores the binding and saved DP snapshot.

To pair again, remove the device in the App. The device clears its local credentials and restores unbound advertising.

## Verify panel control {#panel}

1. On a fresh binding, query DP 1 and DP 109. Both start at `stop`.
2. Send an open command and set DP 2 to 75%. Look for `Target position 75%` on the monitor. Query DP 1 and DP 2 and verify the panel receives the current values via `0x8006`.
3. After the device saves the target, reboot the board, reconnect from the App and query DP 2 to verify that the target was restored. A read-only, out-of-range or mistyped write rejects the entire batch.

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
