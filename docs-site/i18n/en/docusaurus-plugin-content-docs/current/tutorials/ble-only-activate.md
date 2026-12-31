---
title: BLE Single-Point Provisioning
sidebar_label: BLE Single-Point Provisioning
---

# BLE Single-Point Provisioning

A BLE single-point device communicates one-to-one with the phone only over Bluetooth LE (BLE), without joining Wi-Fi or connecting to the cloud directly. The device handles advertising, pairing, local control, and state reporting, while the Tuya App on the phone completes cloud Activation and stores the device binding. Because the device needs no Wi-Fi network configuration and maintains no persistent MQTT connection, this form suits near-field interaction products such as light controls, curtains, and earphones.

## Overall flow {#flow-overview}

```mermaid
sequenceDiagram
    participant App as Tuya App
    participant Device as BLE single-point device
    participant Cloud as Tuya Cloud

    Device-->>App: Advertising (unbound)
    Note over App: Scan and discover device
    App->>Cloud: Cloud Activation
    Cloud-->>App: Return Activation credentials
    App->>Device: Connect and Pair (with Activation credentials)
    Device->>Device: Validate and save credentials
    Device-->>App: Pair result

    Note over Device: Restore binding after reboot
    Device-->>App: Advertising (bound)
    Note over App: Scan and discover device
    App->>Device: Reconnect and handshake
    App->>Device: DP / voice / passthrough (as needed)
    Device-->>App: ACK / query result / report

    App->>Device: Unbind
    Device-->>App: Unbind ACK
    Note over Device: Clear credentials and restore unbound advertising
```

## Run examples {#run-examples}

With an ESP32-S3 board, follow the ESP-IDF hardware example. Without hardware, use the POSIX offline loopback to verify Activation and reconnect.

### POSIX no-hardware example

#### Offline loopback example {#posix-offline}

The source is in `examples/posix/pair/ble-only-activate/`. The offline run defaults to product `judaytxe` and synthetic Activation credentials. It simulates the App and device in one process, runs extended Pairing and reconnects in the bound form. The offline run needs no phone, BLE hardware or network. The first CMake configuration may need network access to download dependencies.

Run these commands from the repository root. Both `ble_only_activate` and the directory name `ble-only-activate` are valid build targets. Both produce the executable `ble_only_activate`.

```sh
git submodule update --init --recursive
cmake -S examples/posix -B build-examples -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build-examples --target ble_only_activate -j 4
(cd build-examples && ./ble_only_activate)
```

Omit the arguments or pass `-` first to run offline. Look for `bound reconnect verified without WiFi`. The demo saves the credentials in `ble-only-device-state.json` in the working directory. Each run binds again and overwrites the file.

### ESP-IDF hardware example

#### Choose a project {#panel-validation}

[Compare BLE integrations](../reference/tuya-ble.md#overview). For a different product ID and DP set, follow the [custom product tutorial](./ble-only/custom-product.md).

| Example | Project path | Description |
| --- | --- | --- |
| Activation only | `examples/esp-idf/pair/pair-by-ble-only` | Demonstrates BLE single-point binding, credential storage, restart recovery, reconnect and unbind; DP control is disabled and no product schema is required |
| [Curtain](./ble-only/curtain.md) | `examples/esp-idf/ble-only/curtain` | Demonstrates panel control, queries and state reports for 19 curtain DPs, including range, read-only and whole-batch validation; the example has no motor driver |
| [AI earphones](./ble-only/ai-earphones.md) | `examples/esp-idf/ble-only/ai-earphones` | Demonstrates 35 DPs, recording control DP 63 and BLE audio uplink/downlink; on-board ES7210/ES8311 audio is enabled by default and `CONFIG_BLE_ONLY_AUDIO` can be disabled in menuconfig |

#### Configuration {#configuration}

Connect an ESP32-S3 over USB and activate ESP-IDF in your shell. The examples use ESP-IDF 5.5.2. Run `git submodule update --init --recursive` from the repository root, then use the `cd` command for [your project](#panel-validation).

Each project has its own `sdkconfig`. Run the following commands on first use. Skip `set-target` if the project already targets ESP32-S3 because it regenerates the configuration.

```sh
idf.py set-target esp32s3
idf.py menuconfig
```

Open the matching menu in `menuconfig`:

- Activation only: **BLE-only activation example**
- Curtain: **Curtain (b9pa4ubn)**
- AI earphones: **AI earphones (judaytxe)**

Enter the values from your [device authorization](../get-authkey.md) and save.

- **Product identifier** (`CONFIG_BLE_ONLY_PRODUCT_KEY`) is configurable only in the Activation project and defaults to `judaytxe`. Product projects use the fixed ID in the menu name.
- **Device UUID** (`CONFIG_BLE_ONLY_DEVICE_UUID`) accepts a 16-byte device UUID or a 20-character alphanumeric UUID.
- **Device Auth Key** (`CONFIG_BLE_ONLY_AUTH_KEY`) takes the 32-byte Auth Key issued for that UUID.

#### Build and flash {#esp-idf-build}

If ESP-IDF reports that the build directory was configured for another project after a directory rename, run `idf.py fullclean` in the renamed project and rebuild. This preserves `sdkconfig`.

BLE Single-Point Provisioning, the curtain and the AI earphones share the same startup code. If NVS initialization returns `ESP_ERR_NVS_NO_FREE_PAGES` or `ESP_ERR_NVS_NEW_VERSION_FOUND`, the shared startup code erases the entire default NVS partition before retrying. This also removes data from other namespaces in that partition.

```sh
idf.py build
idf.py flash monitor
```

For subsequent builds, run `idf.py build flash monitor` in the configured project directory.

#### Binding, reconnect and unbind {#binding}

Check the binding state in the serial monitor. The firmware reads NVS and logs the state before starting Bluetooth.

- `(unbound)` — Enable Bluetooth and network access on the phone and add `AKBLE` in the Tuya App. The board logs `Accepted BLE Activation credentials` after saving the credentials.
- `(bound)` — Open the existing device in the App and reconnect. Reboot after Pairing to verify that the binding survives.

To test Unbind, remove the connected device in the App. The firmware writes a removal marker before the ACK, clears local state and resumes unbound advertising on disconnect. It retries a failed erase even while disconnected. Skip Unbind if you intend to reuse the binding.

## ESP-IDF troubleshooting {#troubleshooting}

| Symptom | What to check |
| --- | --- |
| Device missing from scans | If the monitor shows `Set the product and device identity in menuconfig`, run `idf.py menuconfig` in the project you are flashing. Save the credentials, rebuild and flash again. If the monitor shows `(bound)`, reconnect to the existing device in the App. |
| Serial port busy | Press `Ctrl+]` in the previous monitor to release the port. With multiple ports, use `idf.py -p PORT flash monitor` and replace `PORT` with your board's serial port. |
| Binding succeeds without DP logs | The `pair/pair-by-ble-only` example handles binding, reconnect and Unbind only. Flash the matching [product project](#panel-validation). |
| CMake reports a missing target | The `build-examples` directory holds POSIX host examples. Run `idf.py build` in the corresponding ESP-IDF project directory to build ESP32-S3 firmware. |

See the [Tuya BLE SDK reference](../reference/tuya-ble.md#单模绑定) for the protocol and integration APIs.
