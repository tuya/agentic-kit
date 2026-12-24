---
title: BLE-only activation
sidebar_label: BLE-only activation
---

# BLE-only activation

The ESP-IDF example in `examples/esp-idf/pair/pair-by-ble-only/` demonstrates single-mode binding on hardware with NimBLE. The Tuya App handles cloud Activation and delivers the Activation credentials to the device in extended Pairing (`0x0001`). The firmware uses BLE transport for binding.

## ESP-IDF product and device configuration {#configuration}

Connect an ESP32-S3 board over USB and activate ESP-IDF in your shell. The example was built with ESP-IDF 5.5.2.

The Activation project runs without a product schema. It covers credentials, reconnect and Unbind. For DP control or recording, choose a [product example](#panel-validation). See the [device authorization guide](../get-authkey.md) for the UUID and Auth Key.

For the first setup, run these commands from the repository root. Skip `set-target` if this project is already configured for ESP32-S3. It creates a new `sdkconfig`.

```sh
git submodule update --init --recursive
cd examples/esp-idf/pair/pair-by-ble-only
idf.py set-target esp32s3
idf.py menuconfig
```

In `menuconfig`, open **BLE-only activation example**, fill in the three fields, and save.

- **Product identifier** (`CONFIG_BLE_ONLY_PRODUCT_KEY`) defaults to `judaytxe`. Use the ID on the device authorization.
- **Device UUID** (`CONFIG_BLE_ONLY_DEVICE_UUID`) accepts a 16-byte device UUID or a 20-character alphanumeric UUID.
- **Device Auth Key** (`CONFIG_BLE_ONLY_AUTH_KEY`) takes the 32-byte Auth Key issued for that UUID.

## ESP-IDF build and flash {#esp-idf-build}

If ESP-IDF reports that the build directory was configured for another project after a directory rename, run `idf.py fullclean` in the renamed project and rebuild. This preserves `sdkconfig`.

```sh
idf.py build
idf.py flash monitor
```

On an unbound board, the serial monitor shows `Started BLE-only activation example (unbound)`. The firmware advertises the BLE name `AKBLE`.

## ESP-IDF binding and reconnect {#binding}

1. Enable Bluetooth and network access on the phone. Add the device in the Tuya App. The board logs `Accepted BLE Activation credentials` after committing the credentials.
2. Reboot and look for `Started BLE-only activation example (bound)`. Reconnect in the App. DP writes and queries are disabled in this project.
3. To test Unbind, remove the connected device in the App. Skip this step to reuse the binding in a product example. The board writes a removal marker before the ACK and clears local state. It resumes unbound advertising on disconnect and retries a failed erase even while disconnected.

## Choose a BLE-only product {#panel-validation}

For panel controls, build the [AI earphones (`judaytxe`)](./ble-only/ai-earphones.md) or [curtain (`b9pa4ubn`)](./ble-only/curtain.md) project directly. Each includes binding. To reuse a binding saved by this example, use the same product ID, Device UUID and Auth Key in the product project and preserve NVS when flashing.

## ESP-IDF troubleshooting {#troubleshooting}

| Symptom | What to check |
| --- | --- |
| Device missing from scans | If the monitor shows `Set the product and device identity in menuconfig`, run `idf.py menuconfig` in the project you are flashing. Save the credentials, rebuild and flash again. If the monitor shows `(bound)`, reconnect to the existing device in the App. |
| Serial port busy | Press `Ctrl+]` in the previous monitor to release the port. With multiple ports, use `idf.py -p PORT flash monitor` and replace `PORT` with your board's serial port. |
| Binding succeeds without DP logs | The `pair/pair-by-ble-only` example handles binding, reconnect and Unbind only. Flash the matching [product project](#panel-validation). |
| CMake reports a missing target | The `build-examples` directory holds POSIX host examples. Run `idf.py build` in the corresponding ESP-IDF project directory to build ESP32-S3 firmware. |

## POSIX offline loopback example {#posix-offline}

The source is in `examples/posix/pair/ble-only-activate/`. The offline run defaults to product `judaytxe` and synthetic Activation credentials. It simulates the App and device in one process, runs extended Pairing and reconnects in the bound form. The offline run needs no phone, BLE hardware or network. The first CMake configuration may need network access to download dependencies.

Run these commands from the repository root. Both `ble_only_activate` and the directory name `ble-only-activate` are valid build targets. Both produce the executable `ble_only_activate`.

```sh
git submodule update --init --recursive
cmake -S examples/posix -B build-examples -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build-examples --target ble_only_activate -j 4
(cd build-examples && ./ble_only_activate)
```

Omit the arguments or pass `-` first to run offline. Look for `bound reconnect verified without WiFi`. The demo saves the credentials in `ble-only-device-state.json` in the working directory. Each run binds again and overwrites the file.

## POSIX cloud Activation {#posix-cloud}

Use a valid Provisioning token and an authorized test device. With a token, the product ID defaults to `5gkeobhit9sd6odu` if you omit the fourth argument (`product_key`). Pass the product ID matching your device authorization explicitly. The token format is `{region}{token}{secret}`. See the [OpenAPI Provisioning tutorial](./openapi-activate.md#token-格式) for how to obtain it. The positional arguments are `token`, `uuid`, `authkey`, and `product_key`.

Set `TOKEN`, `DEVICE_UUID`, `AUTH_KEY`, and `PRODUCT_KEY`, then run from the repository root.

```sh
demo="$PWD/build-examples/ble_only_activate"
state_dir="$(mktemp -d)"
(cd "$state_dir" && "$demo" "$TOKEN" "$DEVICE_UUID" "$AUTH_KEY" "$PRODUCT_KEY")
```

The program first activates the device in the production cloud, then runs the same BLE loopback with the returned credentials. Keep `$state_dir/ble-only-device-state.json` in the private directory because it contains the real `localKey` and `secKey`.

See the [Tuya BLE SDK reference](../reference/tuya-ble.md#单模绑定) for the protocol and integration APIs.
