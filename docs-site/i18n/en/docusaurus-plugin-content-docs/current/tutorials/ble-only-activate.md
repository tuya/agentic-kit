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

### POSIX no-hardware example {#posix-offline}

The source is in `examples/posix/pair/ble-only-activate/`. The offline run defaults to product `judaytxe` and synthetic Activation credentials. It simulates the App and device in one process, runs extended Pairing and reconnects in the bound form. The offline run needs no phone, BLE hardware or network. The first CMake configuration may need network access to download dependencies.

Run these commands from the repository root. Both `ble_only_activate` and the directory name `ble-only-activate` are valid build targets. Both produce the executable `ble_only_activate`.

```sh
git submodule update --init --recursive
cmake -S examples/posix -B build-examples -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build-examples --target ble_only_activate -j 4
(cd build-examples && ./ble_only_activate)
```

Omit the arguments or pass `-` first to run offline. Look for `bound reconnect verified without WiFi`. The demo saves the credentials in `ble-only-device-state.json` in the working directory. Each run binds again and overwrites the file.

### ESP-IDF hardware example {#panel-validation}

| Example | Project path | Description |
| --- | --- | --- |
| BLE single-point starter (`9ss6zuxt`) | `examples/esp-idf/pair/pair-by-ble-only` | Demonstrates persistent BLE single-point binding, 8-DP panel control and queries, and `0x001D`/`0x0023` data passthrough echo |
| [SmartCurtain](./ble-only/curtain.md) | `examples/esp-idf/ble-only/curtain` | Demonstrates panel control, queries and state reports for 19 curtain DPs, including range, read-only and whole-batch validation; the example has no motor driver |
| [AI earphones](./ble-only/ai-earphones.md) | `examples/esp-idf/ble-only/ai-earphones` | Demonstrates 35 DPs, recording control DP 63 and BLE audio uplink/downlink; on-board ES7210/ES8311 audio is enabled by default and `CONFIG_BLE_ONLY_AUDIO` can be disabled in menuconfig |

## Integrate a custom product {#custom-device}

Follow [Integrate a custom product](./ble-only/custom-product.md) to create your own BLE single-point product from the example project and add DP control, state reporting, binding persistence and the schema.

See the [Tuya BLE SDK reference](../reference/tuya-ble.md#单模绑定) for the protocol and integration APIs.
