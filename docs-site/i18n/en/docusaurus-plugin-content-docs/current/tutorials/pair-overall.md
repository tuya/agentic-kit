---
title: Provisioning Methods Overview
sidebar_label: Provisioning Methods Overview
sidebar_position: 1
---

# Provisioning Methods Overview

The Tuya App can deliver WiFi credentials over BLE or handle cloud Activation on behalf of a BLE single-point device. Choose the flow that matches the device's network connection.

| | Device scans the App's QR code | Device shows a QR code for the App to scan | OpenAPI Token Activation | WiFi Provisioning over BLE | BLE Single-Point Provisioning |
|---|---|---|---|---|---|
| Requires App | Yes | Yes | **No** | Yes | Yes |
| Device hardware requirements | Camera | Screen | No special requirements | BLE | BLE |
| Token source | In the App's QR code | Pushed by the cloud over MQTT | Returned by OpenAPI | Passed by the App over BLE | App handles cloud Activation |
| Network information delivery | The QR code contains WiFi credentials | The device must connect to the network itself | The device must connect to the network itself | WiFi credentials passed over BLE | App sends Activation credentials over BLE |
| Use cases | Devices with a camera | Devices with a screen | No App / Apps that do not use the Tuya App SDK | WiFi and BLE devices | BLE single-point devices |
| Corresponding tutorial | [Device QR Code Provisioning](./scan-by-device.md) | [App QR Code Provisioning](./scan-by-app.md) | [OpenAPI Provisioning](./openapi-activate-new.md) | [WiFi Provisioning over BLE](./pair-by-ble.md) | [BLE Single-Point Provisioning](./ble-only-activate.md) |

For an OpenSDK device that already has network access, an authorized cloud project can activate it directly or issue a device Activation token. See [OpenAPI Provisioning](./openapi-activate-new.md).

After Activation succeeds, the cloud assigns the device a `devid`, `secret_key`, and `local_key`; all three fields are required when using the AI SDK later.

## Confirm Provisioning {#mqtt}

For both QR flows and WiFi Provisioning over BLE, the App waits for the device to connect to Tuya Cloud over MQTT. The App can time out even after Token Activation succeeds. With the default `.mqtt_disable_auto_connect = false`, the SDK attempts to connect after Activation. If you set it to `true`, call `iot_client_connect()` promptly after Activation succeeds.

For BLE single-point devices, the App handles Activation and the device needs no MQTT connection. Choose an example from [BLE single-point provisioning](./ble-only-activate.md#panel-validation) to verify that the device saved its credentials.

Note: The App referred to above can be any of the following:

* Tuya App (or Smart Life App)
* An App OEM'd by the customer from the Tuya App (zero development)
* An App developed based on the Tuya App SDK (strong development capability, with differentiation needs)
