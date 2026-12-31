# BLE single-point provisioning on ESP-IDF (9ss6zuxt)

ESP-IDF NimBLE example covering BLE single-point Activation, persistent binding and Unbind, 8-DP panel control for product `9ss6zuxt`, and `0x001D` / `0x0023` data passthrough echo. The Tuya App handles cloud Activation and delivers credentials via extended Pairing (`0x0001`). The device saves credentials and non-RAW DP snapshots in NVS and restores the `(bound)` state on reboot. For audio and SmartCurtain product examples, see [BLE single-point product examples](../../ble-only/README.md).

## Configure and flash

Use an ESP32-S3 board and a shell with ESP-IDF activated (built with ESP-IDF 5.5.2). From the repository root, enter this project and configure the device credentials:

```sh
git submodule update --init --recursive
cd examples/esp-idf/pair/pair-by-ble-only
idf.py set-target esp32s3
idf.py menuconfig
```

Open **BLE-only (9ss6zuxt)**, verify **Product identifier** is `9ss6zuxt`, fill in **Device UUID** (16 bytes or 20 alphanumeric characters) and **Device Auth Key** (32 bytes) issued for this product (see the [device authorization guide](../../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/get-authkey.md)), save, and run:

```sh
idf.py build flash monitor
```

If ESP-IDF reports that the build directory was configured for another project after a directory rename, run `idf.py fullclean` in this directory and rebuild. This preserves `sdkconfig`.

If NVS initialization returns `ESP_ERR_NVS_NO_FREE_PAGES` or `ESP_ERR_NVS_NEW_VERSION_FOUND`, the shared startup code erases the entire default NVS partition before retrying. This also removes data from other namespaces in that partition.

## Verify binding

1. Look for `No saved BLE Activation, ready for Pairing (unbound)` on a fresh board. The advertised name is `AKBLE`.
2. Enable Bluetooth and network access on the phone and add the device in the Tuya App. The board logs `Accepted BLE Activation credentials` after committing the verified credentials.
3. Reboot and look for `Device already bound, restored BLE Activation from NVS (bound)`. Reconnect from the App to control DPs or send passthrough payloads.
4. To test Unbind, remove the device from the connected App. The firmware saves a removal marker before the ACK, logs `Unbound and cleared local state`, and retries a failed erase even after disconnect. Verify that the next boot reports `(unbound)`.

## Data passthrough echo

After Pairing, subscribe to notifications and send 1–258 bytes on command
`0x001D` (Tuya data passthrough) or `0x0023` (general data passthrough). The
example returns the same bytes in order on the matching command, including zero
bytes, without a DP write. Try `00 BA 01 FF` and compare the received bytes. If
the transport is busy, the example buffers four packets and drops new packets
when full. Disconnecting or disabling notifications clears pending echoes.

## DP table

The schema header [product_schema.h](main/product_schema.h) is generated with `tools/extract_dp_schema.py`.

| DP | Code | Mode | Type | Range / Values | Initial / Demo Value |
| --- | --- | --- | --- | --- | --- |
| 1 | `switch` | `rw` | `bool` | `true`, `false` | `true` |
| 2 | `battery_percentage` | `ro` | `value` | `0–100` | `100` (seeded measurement) |
| 3 | `volume_set` | `rw` | `value` | `0–100` | `50` |
| 5 | `charge_status` | `ro` | `enum` | `none`, `charging`, `charge_done` | `none` (seeded measurement) |
| 101 | `audio_control` | `rw` | `string` | Up to 255 bytes | Empty |
| 105 | `basic_private` | `rw` | `bool` | `true`, `false` | `false` |
| 116 | `ptz_stop` | `rw` | `bool` | `true`, `false` | `false` |
| 119 | `ptz_control` | `rw` | `enum` | `0`, `2`, `4`, `6` | `0` |

Filter the serial monitor for `ble_only` to inspect binding state, accepted/rejected DP writes, queries, queued panel reports, and passthrough logs.
