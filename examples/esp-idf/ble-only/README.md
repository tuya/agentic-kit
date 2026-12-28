# BLE-only products on ESP-IDF

Choose one ESP-IDF project. Both products support single-mode binding and Unbind. The curtain restores its binding on reboot. The earphones clear their local record on every boot and require pairing again. You can flash either product directly.

| Project | Product ID | Capabilities |
| --- | --- | --- |
| [AI earphones](ai-earphones/README.md) | `judaytxe` | 35 DPs, ES7210 capture and Opus uplink, ES8311 playback of Opus downlink audio |
| [Curtain](curtain/README.md) | `b9pa4ubn` | 19 DPs, including the read-only fault bitmap |
| [Activation only](../pair/pair-by-ble-only/README.md) | Configurable | Credential delivery, persistence and reconnect without a DP schema |

## Build and run

Use an ESP32-S3 and a shell with ESP-IDF 5.5.2 activated. From the repository root, run `git submodule update --init --recursive`, then enter one project. The first build may need network access to fetch dependencies.

- AI earphones — `cd examples/esp-idf/ble-only/ai-earphones`
- Curtain — `cd examples/esp-idf/ble-only/curtain`

Run the following once per project. `set-target` creates a new `sdkconfig`. If the project is already configured for ESP32-S3, skip that command and use `idf.py menuconfig` only to change settings.

```sh
idf.py set-target esp32s3
idf.py menuconfig
```

Open **AI earphones (judaytxe)** or **Curtain (b9pa4ubn)**. Enter the **Device UUID** (16 bytes or 20 alphanumeric characters) and **Device Auth Key** (32 bytes) [issued for that product](../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/get-authkey.md). Save and exit. The product ID is fixed to match the schema. Keep each project's `sdkconfig` private.

For earphones, check the [ES7210 and ES8311 wiring](ai-earphones/README.md#record-and-play-audio-with-the-app) before flashing. Disable `CONFIG_BLE_ONLY_AUDIO` for panel-only tests on other boards.

If NVS initialization returns `ESP_ERR_NVS_NO_FREE_PAGES` or `ESP_ERR_NVS_NEW_VERSION_FOUND`, the shared startup code erases the entire default NVS partition before retrying. This also removes data from other namespaces in that partition.

To build for another BLE-only product, download its DP function-point file from the IoT platform and generate the function-point header from the repository root with `python3 tools/extract_dp_schema.py <downloaded.json> <schema.h>`. Include the generated header in a project like `ai-earphones` and pass the array it defines as the schema. See [Generate a product function-point header](../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/tutorials/ble-only/extract-schema.md).

```sh
idf.py build
idf.py flash monitor
```

For subsequent builds, run `idf.py build flash monitor` in the configured project. To select a serial port, use `idf.py -p PORT flash monitor` with your board's port. Press `Ctrl+]` to exit the monitor before using that port again.

## Bind or reconnect

Check the serial log for `Started BLE-only activation example`.

- `(unbound)` — Enable Bluetooth, connect the phone to the network and add `AKBLE` in the Tuya App. Look for `Accepted BLE Activation credentials`.
- `(bound)` — Open the existing device in the App and reconnect. To reuse a curtain binding from the Activation example, keep the same product ID, Device UUID and Auth Key and preserve NVS.

Before changing the device identity, remove the connected device in the App and wait for `Unbound and cleared local state`. The earphones use the original `ble_only` NVS namespace. Other products use a namespace derived from the product ID and UUID.

## Troubleshooting

| Symptom | What to check |
| --- | --- |
| `Set the product and device identity in menuconfig` | Open `idf.py menuconfig` in the project you are flashing. Save both credentials, rebuild and flash again. |
| `Build directory ... configured for project ...` | After a directory rename, run `idf.py fullclean` in the new directory, then `idf.py build`. This keeps `sdkconfig`. |
| Binding succeeds but panel writes produce no DP logs | Check the project directory. `pair/pair-by-ble-only` handles Activation only. Flash the matching product project. |
| `No rule to make target` in `build-examples` | Build ESP-IDF firmware from the product directory with `idf.py`. The [POSIX loopback](../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/tutorials/ble-only-activate.md#posix-offline) runs on a host. |

## Local control

The BLE owner validates each write batch against the schema and rejects writes to read-only DPs. A successful write ACK confirms acceptance. For recording commands, check the separate DP 63 result. Queries and changes are reported to the panel via `0x8006`. Reconnect and query to refresh the panel after a disconnect.

The curtain restores the most recent matching non-RAW DP snapshot and retries failed NVS writes. A schema change retains the credentials and starts with new defaults. The earphones initialize battery levels (DPs 2–4) to 100% and Bluetooth status (DP 33) to `connected` for demonstration. Recording commands and audio are transient.

## DP logs

Filter the serial monitor for `ble_only: DP` at the default INFO level. Setting the curtain target to 75% and querying it produces lines like these.

```text
DP write accepted id=2 type=VALUE len=4 value=75
DP report queued id=2 type=VALUE len=4 value=75
DP query id=2
DP query reply queued id=2 type=VALUE len=4 value=75
```

`queued` means the BLE transport accepted the report. Check the panel for delivery. A rejected write logs every item as rejected and emits one warning with the batch error code and reason. `DP query all` requests all available values. A targeted query for an unmeasured status logs `DP query skipped`.

`len` counts the original value bytes. STRING and hexadecimal RAW previews show up to 32 bytes, with `...` for truncation. Treat these logs as product data when sharing a trace.
