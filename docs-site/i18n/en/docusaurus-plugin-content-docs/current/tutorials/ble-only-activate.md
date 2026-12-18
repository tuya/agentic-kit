---
title: BLE-only activation
sidebar_label: BLE-only activation
---

# BLE-only activation

The ESP-IDF example in `examples/esp-idf/pair/ble-only-activate/` demonstrates single-mode binding on hardware with NimBLE. The Tuya App handles cloud Activation and delivers the Activation credentials to the device in extended Pairing (`0x0001`). The firmware uses BLE transport for binding and local control.

## ESP-IDF product and device configuration {#configuration}

Connect an ESP32-S3 board over USB and activate ESP-IDF in your shell. The example was built with ESP-IDF 5.5.2.

This tutorial uses the Tuya BLE-only product named **蓝牙**, with product ID `judaytxe`. The ESP-IDF and POSIX examples share its product schema in `examples/common/ble-only-activate/ble_only_product.h` and initialize local DP state with `iot_client_init_local()`. Use boolean DP 7 to verify writes, queries, and panel reports. See the [device authorization guide](../get-authkey.md) for the device UUID and Auth Key.

Start from the repository root. Initialize the submodules and select the target before opening the configuration menu.

```sh
git submodule update --init --recursive
cd examples/esp-idf/pair/ble-only-activate
idf.py set-target esp32s3
idf.py menuconfig
```

In `menuconfig`, open **BLE-only activation example**, fill in the three fields, and save.

- **Product identifier** (`CONFIG_BLE_ONLY_PRODUCT_KEY`) defaults to `judaytxe`. Keep it set to `judaytxe` when using this product schema.
- **Device UUID** (`CONFIG_BLE_ONLY_DEVICE_UUID`) accepts a 16-byte device UUID or a 20-character alphanumeric UUID.
- **Device Auth Key** (`CONFIG_BLE_ONLY_AUTH_KEY`) takes the 32-byte Auth Key issued for that UUID.

## ESP-IDF build and flash {#esp-idf-build}

```sh
idf.py build
idf.py flash monitor
```

If multiple serial ports are present, add `-p <port>` before `flash` to select the board. On first boot, the serial monitor shows `Started BLE-only activation example (unbound)`. The firmware advertises the BLE name `AKBLE`.

## ESP-IDF binding and local control {#binding}

1. Scan for the device and add it in the Tuya App. The device logs `Accepted BLE Activation credentials` after saving the credentials and firmware schema identity. The App completes binding when it receives the Pairing ACK.
2. Toggle the panel control for boolean DP 7. The firmware checks the schema, commits the write, and calls `tuya_ble_dp_report_to()` with `TUYA_BLE_DP_REPORT_PANEL_ONLY` to update only the App panel. Check for `[DP] write ACK: ret=0` in SDK logs. A read-only write, out-of-range enum, or mismatched wire type rejects the entire batch.
3. Reboot the device and look for `Started BLE-only activation example (bound)`. Reconnect and query DP 7 to verify the saved switch state. An upgrade from the credential-only example starts with schema defaults.
4. Unbind or reset the device in the connected App. The firmware saves a removal marker before sending the ACK and logs `Unbound and cleared local DP state` when it clears the local state. The device resumes unbound advertising after disconnect and shows `(unbound)` on the next boot. It finishes clearing any removal marker found on boot.

The device accepts a retry with the same credentials if it could not send the Pairing ACK. After a reboot, it restores a durably accepted binding. Verify the outcome on the App side by reconnecting. A DP write ACK confirms the local commit, and the application saves the NVS snapshot afterward. On firmware schema changes, the example retains the binding and uses the new schema defaults.

The device retries failed DP snapshot writes and removal-marker erases after about one second, including while BLE is disconnected. On reboot, it restores the latest DP snapshot successfully saved to NVS.

Both examples share the application code for DP queries and reports. On a query (`0x0003`), the application checks the requested DP IDs against the local DP state. An empty list selects all available, encodable values. After accepting the query, the device sends the ACK followed by a panel reply (`0x8006`). A successful write (`0x0027`) also produces a `0x8006` panel report, with the query-response flag set to 0. Large results are sent in batches. When the BLE transmit queue fills, the application retries on a later poll and discards pending reports when the session changes. The App can query the current values again after reconnecting.

If the serial monitor asks you to set the device identity, fill all three fields in `menuconfig`, then rebuild and flash. If the App finds the device but binding fails, check that the product supports single-mode binding and that the product identifier, UUID, and Auth Key belong to the same device authorization.

## Validate with the App panel {#panel-validation}

The App panel for product `judaytxe` can be used to test DP control and audio transport. AI Translation offers conversation translation and simultaneous interpretation. AI Notes offers live recording, live transcription, simultaneous interpretation, and calls or online meetings. Audio Input Settings shows the selected input source.

- **DP control**. Use the current ESP-IDF example to test writes, queries, and panel reports for boolean DP 7. Toggle the control, check for a successful ACK, and verify the state reported in the panel.
- **BLE audio uplink**. In a hardware recording trace for `judaytxe`, the App writes string DP 63 (`record_control`) using `0x0027`. In that trace, the device starts audio capture after receiving `011` or `211` and ends the recording turn after receiving `1`. The device reports DP 63 results via `0x8006` and sends Opus frames via `0x0091` during the recording.

To reproduce this recording flow, use firmware that handles DP 63 and supplies encoded Opus frames to `tuya_ble_send_voice_frame()`. Check the DP 63 write, `Voice turn start`, and sustained `0x0091` uplink on the device, then play the recording in the App to confirm the result. The SDK's `tuya_ble_test` covers audio-uplink Frames and Hey Tuya control command `0x0094`. After configuring a host build, run the following from the repository root.

```sh
cmake --build build --target tuya_ble_test -j 4
ctest --test-dir build -R '^tuya_ble_test$' --output-on-failure
```

## POSIX offline loopback example {#posix-offline}

The source is in `examples/posix/pair/ble-only-activate/`. The offline run defaults to product `judaytxe` and synthetic Activation credentials. It simulates the App and device in one process, runs extended Pairing, reconnects in the bound form, and checks that a write to DP 7 is acknowledged. It needs no phone, BLE hardware, or network.

Build and run from the repository root.

```sh
git submodule update --init --recursive
cmake -S examples/posix -B build-examples -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build-examples --target ble_only_activate -j 4
(cd build-examples && ./ble_only_activate)
```

Omit the arguments or pass `-` as the first argument to run offline. The message `DP write dp7=true committed and ACKed (0x0027, KEY_15)` confirms that the device committed the write locally and the simulated App received the ACK. The subsequent log entries `DP write panel report verified` and `DP query ACK and panel response verified` confirm the write report and query response for DP 7. The demo also checks that out-of-range, read-only, and mistyped writes are rejected. The program writes `ble-only-device-state.json` with the credentials in the working directory. Each run binds again and overwrites the file.

## POSIX cloud Activation {#posix-cloud}

Use a valid Provisioning token and an authorized test device. With a token, the product ID defaults to `5gkeobhit9sd6odu` if you omit the fourth argument (`product_key`). Pass `judaytxe` explicitly for the product in this tutorial. The token format is `{region}{token}{secret}`. See the [OpenAPI Provisioning tutorial](./openapi-activate.md#token-格式) for how to obtain it. The positional arguments are `token`, `uuid`, `authkey`, and `product_key`.

Set `TOKEN`, `DEVICE_UUID`, `AUTH_KEY`, and `PRODUCT_KEY`, then run from the repository root.

```sh
demo="$PWD/build-examples/ble_only_activate"
state_dir="$(mktemp -d)"
(cd "$state_dir" && "$demo" "$TOKEN" "$DEVICE_UUID" "$AUTH_KEY" "$PRODUCT_KEY")
```

The program first activates the device in the production cloud, then runs the same BLE loopback with the returned credentials. Keep `$state_dir/ble-only-device-state.json` in the private directory because it contains the real `localKey` and `secKey`.

See the [Tuya BLE SDK reference](../reference/tuya-ble.md#单模绑定) for the protocol and integration APIs.
