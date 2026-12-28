# BLE-only Activation on ESP-IDF

This NimBLE example covers single-mode binding, bound reconnect and Unbind. The Tuya App handles cloud Activation and delivers credentials via extended Pairing (`0x0001`). The device saves them in NVS and starts without a product schema. For panel controls and recording, build the [BLE-only product examples](../../ble-only/README.md).

## Configure and flash

Use an ESP32-S3 board and a shell with ESP-IDF activated. The example was built with ESP-IDF 5.5.2. For the first setup, run these commands from the repository root. Skip `set-target` if this project is already configured for ESP32-S3. It creates a new `sdkconfig`.

```sh
git submodule update --init --recursive
cd examples/esp-idf/pair/pair-by-ble-only
idf.py set-target esp32s3
idf.py menuconfig
```

Open **BLE-only activation example**. Set **Product identifier** to your BLE-only product ID (default `judaytxe`). Enter the matching **Device UUID** (16 bytes or 20 alphanumeric characters) and **Device Auth Key** (32 bytes). Save and exit. See the [device authorization guide](../../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/get-authkey.md).

If ESP-IDF reports that the build directory was configured for another project after a directory rename, run `idf.py fullclean` in the renamed project and rebuild. This preserves `sdkconfig`.

If NVS initialization returns `ESP_ERR_NVS_NO_FREE_PAGES` or `ESP_ERR_NVS_NEW_VERSION_FOUND`, the shared startup code erases the entire default NVS partition before retrying. This also removes data from other namespaces in that partition.

```sh
idf.py build
idf.py flash monitor
```

Use `idf.py -p PORT flash monitor` to select a port. Replace `PORT` with your board's serial port. Press `Ctrl+]` to close the monitor before flashing again. See [troubleshooting](../../ble-only/README.md#troubleshooting) if the device does not advertise.

## Verify binding

1. Look for `Started BLE-only activation example (unbound)` on a fresh board. The advertised name is `AKBLE`.
2. Enable Bluetooth and network access on the phone. Add the device in the Tuya App. The board logs `Accepted BLE Activation credentials` after committing the verified credentials.
3. Reboot and look for `Started BLE-only activation example (bound)`. Reconnect from the App. Panel DP writes and queries are disabled in this project.
4. To test Unbind, remove the device from the connected App. The firmware saves a removal marker before the ACK, logs `Unbound and cleared local state` and retries a failed erase even after disconnect. Verify that the next boot reports `(unbound)`.

Both shipped product examples (`curtain` and `ai-earphones`) clear their local binding on every boot and must be added again in the App. A custom product calling `ble_only_start()` with the same product ID, UUID and Auth Key can reuse a preserved NVS binding if you skip step 4.
