# BLE-only Activation on ESP-IDF

`ble_only_activate` is a flashable NimBLE example. The Tuya App handles cloud Activation and delivers the Activation credentials through extended Pairing (`0x0001`). After binding, the device answers DP queries and reports switch changes to the App panel over BLE.

## Prerequisites

- An ESP32-S3 board connected by USB and a shell with ESP-IDF activated. The example was built with ESP-IDF 5.5.2.
- The Tuya App with Bluetooth enabled and the Tuya BLE-only product (product ID `judaytxe`). The firmware uses the [product schema](../../../common/ble-only-activate/ble_only_product.h) with `iot_client_init_local()`. Use boolean DP 7 to verify writes, queries, and panel reports.
- An authorized device UUID and its Auth Key for that product. [Device authorization guide](../../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/get-authkey.md)

## Configure and flash

Start from the repository root and select the target before entering the device identity.

```sh
git submodule update --init --recursive
cd examples/esp-idf/pair/ble-only-activate
idf.py set-target esp32s3
idf.py menuconfig
```

Open **BLE-only activation example** in `menuconfig`, fill in the three fields, and save.

- **Product identifier** (`CONFIG_BLE_ONLY_PRODUCT_KEY`) defaults to `judaytxe`. Keep it set to `judaytxe` when using this product schema.
- **Device UUID** (`CONFIG_BLE_ONLY_DEVICE_UUID`) accepts a 16-byte UUID or a 20-character alphanumeric UUID.
- **Device Auth Key** (`CONFIG_BLE_ONLY_AUTH_KEY`) takes the 32-byte Auth Key issued for that UUID.

```sh
idf.py build
idf.py flash monitor
```

To select a specific serial port, add `-p <port>` before `flash`. On a fresh board the serial monitor shows `Started BLE-only activation example (unbound)`. The example advertises the BLE name `AKBLE`.

## Bind and verify

1. Bring the phone near the board and add the device in the Tuya App. The device logs `Accepted BLE Activation credentials` after saving the credentials and firmware schema identity.
2. Toggle boolean DP 7 and verify the reported state in the App. The example checks the original wire type and access mode, applies the batch to the SDK DP registry, and saves a DP snapshot to NVS.
3. Reboot the board. Look for `Started BLE-only activation example (bound)`. Reconnect from the App and query the switch to verify its saved state. An upgrade from the credential-only example starts with schema defaults.
4. Unbind or reset the device from the connected App. The example stores a removal marker before the ACK and logs `Unbound and cleared local DP state` when it clears the local state. After disconnecting, the board resumes unbound advertising. The next reboot should report `(unbound)`.

The application retries a failed DP snapshot write or removal-marker erase after one second, including while the App is disconnected. The DP write ACK confirms the in-memory commit. A reboot restores the latest snapshot successfully saved to NVS.

## App panel audio validation

The `judaytxe` panel also provides AI Translation and AI Notes features, including live recording and transcription. In a hardware recording trace, the App controls recording by writing string DP 63 (`record_control`) with `0x0027`. Use firmware that handles DP 63 and sends encoded Opus frames via `tuya_ble_send_voice_frame()` (`0x0091`) to exercise this flow. The **Validate with the App panel** section lists the device-side checks and the SDK protocol test command. [BLE-only Activation tutorial](../../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/tutorials/ble-only-activate.md)

## Troubleshooting

- If the monitor asks you to set the device identity, fill all three fields in `menuconfig`, then rebuild and flash.
- If the App sees the device but binding fails, check that the product supports single-mode BLE binding and that the product identifier, UUID, and Auth Key match the device authorization.
- If the device binds but the switch does not respond, verify that the App panel writes boolean DPID `7`. DP 1 is an enum with the values `interrupt`, `drop`, and `off`.

For the Pairing protocol, see the **Single-mode binding** section. [Tuya BLE SDK reference](../../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/reference/tuya-ble.md)
