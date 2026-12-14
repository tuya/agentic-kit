# ESP-IDF OpenSDK Activation without a provisioning token

The example receives Wi-Fi credentials over an ESP32 SoftAP using the ESP-IDF
provisioning manager. After joining Wi-Fi and synchronizing UTC, it calls
`iot_client_init_on_boarding_without_token()` using the factory credentials.
The setup password belongs to the local SoftAP and is also its proof of
possession. The SDK supplies `open_sdk` to ATOP.

## Configure and flash

Use an ESP32-S3 board and a shell with ESP-IDF 5.5 activated. From the repository
root, initialize the submodules and enter the example directory.

```sh
git submodule update --init --recursive
cd examples/esp-idf/pair/tokenless-activate
idf.py set-target esp32s3
idf.py menuconfig
```

In **Tokenless activation example**, enter the authorized device UUID, Auth Key,
and product identifier. Select the Tuya data centre (`0` for `AY`), then set a
setup password of 8 to 63 characters.

Set **Device time zone ID** (`CONFIG_TOKENLESS_TIME_ZONE_ID`) to an IANA ID such
as `Asia/Shanghai` to send `timeZoneId` in the Activation `options`. Leave the
setting blank to omit the field.

```sh
idf.py build flash monitor
```

## Provision the device

Join the `AKPROV_…` hotspot printed in the serial monitor using the setup password.
In a separate ESP-IDF shell, submit your network credentials. Replace the shell
variables with the configured setup password, the target SSID, and its Wi-Fi password.

```sh
python "$IDF_PATH/tools/esp_prov/esp_prov.py" \
    --transport softap --sec_ver 1 --pop "$SETUP_PASSWORD" \
    --ssid "$WIFI_SSID" --passphrase "$WIFI_PASSWORD"
```

The serial monitor shows `OpenSDK Activation saved` followed by
`Device MQTT connected`. The example saves the Activation credentials and schema
together in NVS before connecting MQTT. On later boots it uses the saved Wi-Fi
and Activation credentials. To repeat first-boot provisioning on a test board,
`idf.py erase-flash` clears both records along with the rest of the board's flash.
Build and flash the example again after erasing.

The provisioning tool reports the Wi-Fi join result. The board's serial monitor
reports the subsequent Tuya Activation and MQTT connection results.
