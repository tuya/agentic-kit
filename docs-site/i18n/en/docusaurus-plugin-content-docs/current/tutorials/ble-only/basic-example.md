---
title: BLE single-point starter
sidebar_label: BLE single-point starter
---

# BLE single-point starter

This ESP-IDF + NimBLE example demonstrates the complete BLE single-point baseline: Activation, persistent binding and restore on reboot, downlink/query/report for 8 DPs, and bidirectional App-device data passthrough echo. It does not include audio, a motor, or other hardware drivers.

## Configure and flash {#setup}

Run from the repository root:

```sh
git submodule update --init --recursive
cd examples/esp-idf/pair/pair-by-ble-only
idf.py set-target esp32s3
idf.py build flash monitor
```

`set-target` is needed only on first setup; after that, run `idf.py build flash monitor` in the project directory. For multiple serial ports, use `idf.py -p PORT build flash monitor`.

The `menuconfig` menu is **BLE-only (9ss6zuxt)**, and the default Product ID is `9ss6zuxt`. The example pre-populates demonstration Device UUID and Device Auth Key values, so it can be built and flashed directly; use `idf.py menuconfig` to replace the Product ID, Device UUID and Device Auth Key for your own device. If NVS initialization returns `ESP_ERR_NVS_NO_FREE_PAGES` or `ESP_ERR_NVS_NEW_VERSION_FOUND`, the firmware erases the entire default NVS partition and retries.

## Add device {#binding}

After flashing and starting the serial monitor, if the log shows `(unbound)`, add the device in the Tuya App:

<div className="app-screenshots">

1. Tap **Add Device** on the Tuya App home page.

   ![Tap Add Device in the Tuya App](../../images/ble_only_add_device.jpg)

2. Select the **BLE-only-DEBUG** device icon. The device starts activation.

   ![Select the BLE-only-DEBUG device icon](../../images/ble_only_basic_select.jpg)

3. When activation succeeds, tap **Done** to enter the device control panel automatically.

   ![BLE-only-DEBUG activation succeeds](../../images/ble_only_basic_success.jpg)

</div>

`Accepted BLE Activation credentials` in the serial log means the credentials were saved. Reboot the board; when the log shows `(bound)`, open the existing device in the App and reconnect. The device restores the binding and the non-RAW DP snapshot.

To pair again, remove the device in the App. The device clears its local credentials and restores unbound advertising; a failed erase is retried after disconnect.

## Verify panel control {#panel}

The example uses the following 8 DPs. Filter the serial monitor for `ble_only` to inspect writes and queries.

| DP | Code | Access | Type | Range / Values | Initial / demo value |
| --- | --- | --- | --- | --- | --- |
| 1 | `switch` | Read/write | `bool` | `true`, `false` | `true` |
| 2 | `battery_percentage` | Read-only | `value` | 0–100 | `100` (seeded measurement) |
| 3 | `volume_set` | Read/write | `value` | 0–100 | `50` |
| 5 | `charge_status` | Read-only | `enum` | `none`, `charging`, `charge_done` | `none` (seeded measurement) |
| 101 | `audio_control` | Read/write | `string` | Up to 255 bytes | Empty |
| 105 | `basic_private` | Read/write | `bool` | `true`, `false` | `false` |
| 116 | `ptz_stop` | Read/write | `bool` | `true`, `false` | `false` |
| 119 | `ptz_control` | Read/write | `enum` | `0`, `2`, `4`, `6` | `0` |

Toggle DP 1, change the DP 3 volume, write a string to DP 101, and query the panel to verify the state. A write containing read-only DP 2 or DP 5 rejects the entire batch.

## Data passthrough echo {#passthrough}

After Pairing, subscribe to notifications and send 1–258 bytes on `0x001D` (Tuya data passthrough) or `0x0023` (general data passthrough). The device echoes the same bytes in order on the matching command, including zero bytes and without a DP write. Try `00 BA 01 FF` to verify.

When the transport is busy, the example buffers four packets and drops new packets when full. Disconnecting or disabling notifications clears pending echoes. Filter the serial monitor for `ble_only` to see passthrough logs.
