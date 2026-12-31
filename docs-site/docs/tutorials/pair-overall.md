---
title: 配网方式总览
sidebar_label: 配网方式总览
sidebar_position: 1
---

# 配网方式总览

涂鸦 App 可通过 BLE 给设备传递 WiFi 凭据，也可以代 BLE 单点设备完成云端激活。请按设备的联网方式选择教程。

| | 设备扫 App 二维码 | 设备展示二维码 App 扫 | OpenAPI Token 激活 | BLE 辅助 WiFi 配网 | BLE 单点配网 |
|---|---|---|---|---|---|
| 依赖 App | 是 | 是 | **否** | 是 | 是 |
| 设备硬件要求 | 摄像头 | 屏幕 | 无特殊要求 | BLE | BLE |
| Token 来源 | App 二维码中 | 云端 MQTT 推送 | OpenAPI 返回 | App BLE 传递 | App 完成云端激活 |
| 网络信息传递 | 二维码含 WiFi 凭据 | 设备需自行联网 | 设备需自行联网 | BLE 传递 WiFi 凭据 | App 经 BLE 下发激活凭据 |
| 适用场景 | 带摄像头的设备 | 带屏设备 | 无 App / 不用 Tuya App SDK 的 App | 支持 WiFi 和 BLE 的设备 | 仅使用 BLE 的设备 |
| 对应教程 | [设备扫码配网](./scan-by-device.md) | [App 扫码配网](./scan-by-app.md) | [OpenAPI 配网](./openapi-activate-new.md) | [BLE 辅助 WiFi 配网](./pair-by-ble.md) | [BLE 单点配网](./ble-only-activate.md) |

对于已联网的 OpenSDK 设备，获得云激活服务授权的云项目也可以直接激活设备，或为设备签发激活 Token。参见 [OpenAPI 配网](./openapi-activate-new.md)。

激活成功后，云端会为设备分配 `devid`、`secret_key`、`local_key`，后续使用 AI SDK 时均需使用这三个字段。

## 配网成功条件 {#mqtt}

设备扫码、App 扫码和 BLE 辅助 WiFi 配网都需要设备连接涂鸦云 MQTT。只完成 Token 激活时，App 仍可能提示配网超时。默认 `.mqtt_disable_auto_connect = false`，SDK 在激活后自动尝试连接。若设为 `true`，应用需在激活成功后及时调用 `iot_client_connect()`。

BLE 单点设备由 App 代为激活，无需连接 MQTT。请从[BLE 单点配网示例](./ble-only-activate.md#panel-validation)进入对应示例，检查设备是否已保存凭据。

注：以上说的 App，可以是以下任意一种：

* Tuya App（或 Smart Life App）
* 客户基于 Tuya App 进行 OEM 的 App（零开发）
* 基于 Tuya App SDK 开发的 App（开发能力强，有差异化需求）
