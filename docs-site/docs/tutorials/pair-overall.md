---
title: 配网方式总览
sidebar_label: 配网方式总览
sidebar_position: 1
---

# 配网方式总览

涂鸦 App 可通过 BLE 给设备传递 WiFi 凭据，也可以代纯 BLE 设备完成云端激活。请按设备的联网方式选择教程。

| | 设备扫 App 二维码 | 设备展示二维码 App 扫 | OpenAPI Token 激活 | BLE 辅助 WiFi 配网 | 纯 BLE 激活 |
|---|---|---|---|---|---|
| 依赖 App | 是 | 是 | **否** | 是 | 是 |
| 设备硬件要求 | 摄像头 | 屏幕 | 无特殊要求 | BLE | BLE |
| Token 来源 | App 二维码中 | 云端 MQTT 推送 | OpenAPI 返回 | App BLE 传递 | App 完成云端激活 |
| 网络信息传递 | 二维码含 WiFi 凭据 | 设备需自行联网 | 设备需自行联网 | BLE 传递 WiFi 凭据 | App 经 BLE 下发激活凭据 |
| 适用场景 | 带摄像头的设备 | 带屏设备 | 无 App / 不用 Tuya App SDK 的 App | 支持 WiFi 和 BLE 的设备 | 仅使用 BLE 的设备 |
| 对应教程 | [设备扫码配网](./scan-by-device.md) | [App 扫码配网](./scan-by-app.md) | [OpenAPI 配网](./openapi-activate-new.md) | [BLE 配网](./pair-by-ble.md) | [纯 BLE 激活](./ble-only-activate.md) |

对于已联网的 OpenSDK 设备，获得云激活服务授权的云项目也可以直接激活设备，或为设备签发激活 Token。参见 [OpenAPI 配网](./openapi-activate-new.md)。

激活成功后，云端会为设备分配 `devid`、`secret_key`、`local_key`，后续使用 AI SDK 时均需使用这三个字段。

:::warning App 配网与 MQTT 上线
设备扫码、App 扫码和 BLE 辅助 WiFi 配网需要设备连接涂鸦云 MQTT，App 才能确认配网成功。如果设置了 `.mqtt_disable_auto_connect = true`，请在激活成功后调用 `iot_client_connect()`。

纯 BLE 设备无需连接 MQTT。可在 App 中添加设备后，重启并重连以验证绑定。完整面板功能见 [AI 耳机](./ble-only/ai-earphones.md)和[窗帘](./ble-only/curtain.md)。
:::

注：以上说的 App，可以是以下任意一种：

* Tuya App（或 Smart Life App）
* 客户基于 Tuya App 进行 OEM 的 App（零开发）
* 基于 Tuya App SDK 开发的 App（开发能力强，有差异化需求）
