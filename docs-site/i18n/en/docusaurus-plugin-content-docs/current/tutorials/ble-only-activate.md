---
title: BLE-only activation
sidebar_label: BLE-only activation
---

# BLE-only activation

The Tuya App handles cloud Activation and delivers credentials through extended Pairing (`0x0001`). All three ESP-IDF projects include single-mode binding. Flash the project you want to test directly.

## Choose a project {#panel-validation}

[Compare BLE integrations](../reference/tuya-ble.md#overview). For a different product ID and DP set, follow the [custom product tutorial](./ble-only/custom-product.md).

| Project | Run from the repository root | `menuconfig` menu | On reboot |
| --- | --- | --- | --- |
| Activation only, without DP control | `cd examples/esp-idf/pair/pair-by-ble-only` | **BLE-only activation example** | Restores the binding |
| [Curtain](./ble-only/curtain.md) | `cd examples/esp-idf/ble-only/curtain` | **Curtain (b9pa4ubn)** | Clears the local binding. Add the device again. |
| [AI earphones](./ble-only/ai-earphones.md) | `cd examples/esp-idf/ble-only/ai-earphones` | **AI earphones (judaytxe)** | Clears the local binding. Add the device again. |

## ESP-IDF product and device configuration {#configuration}

Connect an ESP32-S3 over USB and activate ESP-IDF in your shell. The examples use ESP-IDF 5.5.2. Run `git submodule update --init --recursive` from the repository root, then use the `cd` command for [your project](#panel-validation).

Each project has its own `sdkconfig`. Run the following commands on first use. Skip `set-target` if the project already targets ESP32-S3 because it regenerates the configuration.

```sh
idf.py set-target esp32s3
idf.py menuconfig
```

Open the menu listed above, enter the values from your [device authorization](../get-authkey.md) and save.

- **Product identifier** (`CONFIG_BLE_ONLY_PRODUCT_KEY`) is configurable only in the Activation project and defaults to `judaytxe`. Product projects use the fixed ID in the menu name.
- **Device UUID** (`CONFIG_BLE_ONLY_DEVICE_UUID`) accepts a 16-byte device UUID or a 20-character alphanumeric UUID.
- **Device Auth Key** (`CONFIG_BLE_ONLY_AUTH_KEY`) takes the 32-byte Auth Key issued for that UUID.

## ESP-IDF build and flash {#esp-idf-build}

If ESP-IDF reports that the build directory was configured for another project after a directory rename, run `idf.py fullclean` in the renamed project and rebuild. This preserves `sdkconfig`.

BLE-only Activation, the curtain and the AI earphones share the same startup code. If NVS initialization returns `ESP_ERR_NVS_NO_FREE_PAGES` or `ESP_ERR_NVS_NEW_VERSION_FOUND`, the shared startup code erases the entire default NVS partition before retrying. This also removes data from other namespaces in that partition.

```sh
idf.py build
idf.py flash monitor
```

For subsequent builds, run `idf.py build flash monitor` in the configured project directory.

## ESP-IDF binding and reconnect {#binding}

Check the state after `Started BLE-only activation example` in the serial monitor.

- `(unbound)` — Enable Bluetooth and network access on the phone and add `AKBLE` in the Tuya App. The board logs `Accepted BLE Activation credentials` after saving the credentials.
- `(bound)` — Open the existing device in the App and reconnect. Use the Activation project (`pair/pair-by-ble-only`) or a [custom product project](./ble-only/custom-product.md) calling `ble_only_start()` to verify binding across reboots; the curtain and AI earphones examples clear their local binding on every boot.

To test Unbind, remove the connected device in the App. The firmware writes a removal marker before the ACK, clears local state and resumes unbound advertising on disconnect. It retries a failed erase even while disconnected. Skip Unbind if you intend to reuse the binding.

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

Use a valid Provisioning token and an authorized test device. With a token, the product ID defaults to `5gkeobhit9sd6odu` if you omit the fourth argument (`product_key`). Pass the product ID matching your device authorization explicitly. The token format is `{region}{token}{secret}`. See the [OpenAPI Provisioning tutorial](./openapi-activate-new.md#方式一获取配网token) for how to obtain it. The positional arguments are `token`, `uuid`, `authkey`, and `product_key`.

Set `TOKEN`, `DEVICE_UUID`, `AUTH_KEY`, and `PRODUCT_KEY`, then run from the repository root.

```sh
demo="$PWD/build-examples/ble_only_activate"
state_dir="$(mktemp -d)"
(cd "$state_dir" && "$demo" "$TOKEN" "$DEVICE_UUID" "$AUTH_KEY" "$PRODUCT_KEY")
```

The program first activates the device in the production cloud, then runs the same BLE loopback with the returned credentials. Keep `$state_dir/ble-only-device-state.json` in the private directory because it contains the real `localKey` and `secKey`.

See the [Tuya BLE SDK reference](../reference/tuya-ble.md#单模绑定) for the protocol and integration APIs.
