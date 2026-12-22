---
title: 配网方式总览
sidebar_label: 配网方式总览
sidebar_position: 1
---

# 配网方式总览

新设备需要联网并激活出厂授权码，才能接入涂鸦云。通过 App 配网时，设备还会绑定到对应的 App 账号。下表列出常用配网方式。

| | 设备扫 App 二维码 | 设备展示二维码 App 扫 | OpenAPI Token 激活 | BLE 蓝牙配网 |
|---|---|---|---|---|
| 依赖 App | 是 | 是 | **否** | 是 |
| 设备硬件要求 | 摄像头 | 屏幕 | 无特殊要求 | BLE |
| Token 来源 | App 二维码中 | 云端 MQTT 推送 | OpenAPI 返回 | App BLE 传递 |
| 网络信息传递 | 二维码含 WiFi 凭据 | 设备需自行联网 | 设备需自行联网 | BLE 传递 WiFi 凭据 |
| 适用场景 | 带摄像头的设备 | 带屏设备 | 无 App / 不用 Tuya App SDK 的 App | 支持 BLE 的设备 |
| 对应教程 | [设备扫码配网](./scan-by-device.md) | [App 扫码配网](./scan-by-app.md) | [OpenAPI 配网](./openapi-activate-new.md) | [BLE 配网](./pair-by-ble.md) |

对于已联网的 OpenSDK 设备，获得云激活服务授权的云项目也可以直接激活设备，或为设备签发激活 Token。参见 [OpenAPI 配网](./openapi-activate-new.md)。

激活成功后，云端会为设备分配 `devid`、`secret_key`、`local_key`，后续使用 AI SDK 时均需使用这三个字段。

:::warning App 配网的成功判定：设备必须上线 MQTT
对于依赖 App 的配网方式（设备扫码、App 扫码、BLE 配网），**App 只有在检测到设备成功连接涂鸦云 MQTT 通道（设备上线）后，才会判定配网成功**。仅完成激活、拿到 `devid` 等凭据但不连接 MQTT，App 端会显示配网失败/超时——即使设备侧的激活请求本身已经返回成功。

配网依赖这一点，而自动连接是默认行为，无需额外配置；若你显式设了 `.mqtt_disable_auto_connect = true`，则需在激活成功后立即手动调用 `iot_client_connect()`。
:::

注：以上说的 App，可以是以下任意一种：

* Tuya App（或 Smart Life App）
* 客户基于 Tuya App 进行 OEM 的 App（零开发）
* 基于 Tuya App SDK 开发的 App（开发能力强，有差异化需求）
