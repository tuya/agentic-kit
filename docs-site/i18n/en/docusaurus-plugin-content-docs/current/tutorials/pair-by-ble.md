---
title: WiFi Provisioning over BLE
sidebar_label: WiFi Provisioning over BLE
sidebar_position: 7
---

# WiFi Provisioning over BLE

> Corresponding example: `examples/esp-idf/pair/pair-by-ble/`

For BLE single-point products, use the [BLE Single-Point Provisioning example](./ble-only-activate.md).

This chapter explains how to Provision a device over BLE (Bluetooth Low Energy) on an embedded device. The Tuya App passes the WiFi credentials and Provisioning token to the device over a BLE connection, so the device can complete Provisioning without a camera or a screen.

## Applicable scenarios {#适用场景}

- The device supports Bluetooth (BLE 4.2+, NimBLE stack)
- The device has no camera or screen but needs to be Provisioned through the Tuya App
- The device is not yet connected to WiFi (the core purpose of BLE Provisioning is to deliver WiFi credentials)

:::note Platform note
The current example is based on ESP-IDF + the NimBLE stack; other platforms must adapt the BLE layer themselves.
:::

## Overall flow {#整体流程}

```
nvs_flash_init()                    // 1. Initialize NVS (required by BLE)
        |
        v
tuya_ble_nimble_start(&prov_cfg)    // 2. Start BLE advertising and wait for the App to connect
        |
        v
(The App sends the WiFi SSID/password/Token over BLE)
        |
        v
on_tuya_ble_prov_complete(creds)    // 3. Callback: WiFi credentials and Token received
        |
        v
tuya_ble_nimble_stop()              // 4. Stop BLE advertising
        |
        v
(Connect to the network using the WiFi credentials)  // 5. Connect to WiFi
        |
        v
iot_client_init_on_boarding_with_token(token)  // 6. Activate the device with the Token
```

The App confirms Provisioning once the device connects to MQTT. See [Confirm Provisioning](./pair-overall.md#mqtt) for automatic and manual connection settings.

## Key code {#关键代码}

### Configuration and startup {#配置与启动}

```c
#include "tuya_ble_nimble.h"
#include "app_config.h"

static void on_tuya_ble_prov_complete(const tuya_ble_wifi_creds_t *creds)
{
    // WiFi credentials received from the App
    // creds is valid only during the callback, so copy it into an application-owned buffer
    s_wifi_creds = *creds;
    // Notify the main thread to continue
    xEventGroupSetBits(s_prov_event_group, PROV_DONE_BIT);
}

void app_main(void)
{
    // Initialize NVS (required by NimBLE)
    nvs_flash_init();
    iot_init_default(); // Initialize the PAL/cJSON allocator before BLE JSON parsing

    tuya_ble_prov_cfg_t prov_cfg = {
        .device_name = "TYBLE",         // BLE advertising name (max 5 bytes; longer names are truncated)
        .product_key = PRODUCT_KEY,     // Product PID
        .uuid        = DEVICE_UUID,     // Device UUID
        .auth_key    = AUTH_KEY,        // Device Auth Key
        .cb          = on_tuya_ble_prov_complete,
    };

    tuya_ble_nimble_start(&prov_cfg);

    // Wait for Provisioning to complete
    xEventGroupWaitBits(s_prov_event_group, PROV_DONE_BIT,
                        pdTRUE, pdFALSE, portMAX_DELAY);

    tuya_ble_nimble_stop();

    // Next: connect to WiFi using creds->ssid/password
    // Then call iot_client_init_on_boarding_with_token() with creds->token
}
```

### Configuration file `app_config.h` {#配置文件-app_configh}

```c
#define TUYA_BLE_DEVICE_NAME  "TYBLE"   // max 5 bytes (TUYA_BLE_NAME_MAX_LEN); longer values are truncated
#define PRODUCT_KEY           "your_product_key"
#define DEVICE_UUID           "your_uuid"
#define AUTH_KEY              "your_auth_key"
```

> Note: the current example reads these configuration items directly from `main/app_config.h`; refer to the actual example file in the repository.

## API reference {#api-参考}

### `tuya_ble_nimble_start` {#tuya_ble_nimble_start}

```c
int tuya_ble_nimble_start(const tuya_ble_prov_cfg_t *cfg);
```

Starts BLE advertising and the GATT service, and waits for the Tuya App to connect and deliver Provisioning information.

**Return value:** `0` on success; nonzero indicates an error.

**`tuya_ble_prov_cfg_t` fields:**

| Field | Type | Description |
|------|------|------|
| `device_name` | `const char *` | BLE advertising device name (max 5 bytes, `TUYA_BLE_NAME_MAX_LEN`; truncation can split a multibyte UTF-8 character) |
| `product_key` | `const char *` | Product PID |
| `uuid` | `const char *` | Device UUID |
| `auth_key` | `const char *` | Device Auth Key |
| `cb` | callback | Provisioning-complete callback |

### `tuya_ble_nimble_stop` {#tuya_ble_nimble_stop}

```c
int tuya_ble_nimble_stop(void);
```

Stops BLE advertising and services, waits for any already-accepted WiFi scan task to finish, then releases the queues and NimBLE resources. Start/stop must be called serially by the application task; stop must not be called from a BLE callback or the ESP event loop. Scans are cancelled logically, so if the driver does not return for a long time, stop also waits.

**Return value:** `0` means stopped (calling stop again also returns `0`); nonzero means `nimble_port_stop()` failed and resources are kept so it can be retried; a failure of `nimble_port_deinit()` (which is almost impossible after a clean stop) aborts the program through `ESP_ERROR_CHECK`. After a successful stop, the example first stops the WiFi started during the scan phase, then configures the credentials and restarts STA, without relying on calling start again on an already-started STA to produce a connection event.

### `tuya_ble_wifi_creds_t` {#tuya_ble_wifi_creds_t}

The struct received in the callback:

| Field | Type | Description |
|------|------|------|
| `ssid` | `char[]` | WiFi SSID |
| `password` | `char[]` | WiFi password |
| `token` | `char[]` | Provisioning token (used for subsequent device Activation) |

## Build and run {#编译与运行}

```sh
cd examples/esp-idf/pair/pair-by-ble
idf.py set-target esp32s3   # Choose according to your chip
idf.py build
idf.py flash monitor
```

## sdkconfig highlights {#sdkconfig-要点}

Key settings currently present in `sdkconfig.defaults`:

- `CONFIG_BT_ENABLED=y` — Enable Bluetooth
- `CONFIG_BT_NIMBLE_ENABLED=y` — Use the NimBLE stack
- `CONFIG_BTDM_CTRL_MODE_BLE_ONLY=y` — Enable BLE controller mode only

## Notes {#注意事项}

- After BLE Provisioning completes, stop BLE advertising (`tuya_ble_nimble_stop`) as soon as possible to avoid RF conflicts when coexisting with WiFi.
- The token format is the same as for the other Provisioning methods: the first two characters are the Region code.
- The device Activation flow after Provisioning completes is the same as in [Device QR-code Provisioning](./scan-by-device.md), using `iot_client_init_on_boarding_with_token()`.
- Make sure the project correctly references the `modules/tuya-ble/` and `modules/iot-client/` components.

## BLE core porting conventions {#ble-核心移植约定}

To connect your GATT service, see the [BLE port example](../guides/ble-porting.md#gatt).

For other BLE stacks, follow the [SDK porting requirements](../reference/tuya-ble.md#lifecycle) for transport, retries and session cleanup. See [WiFi Provisioning](../reference/tuya-ble.md#wifi-provisioning) for scans and credential delivery.
