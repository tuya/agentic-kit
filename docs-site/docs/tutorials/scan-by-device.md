---
title: 设备扫码配网
sidebar_label: 设备扫码配网
sidebar_position: 4
---

# 设备扫码配网

> 对应示例：`examples/posix/pair/scan-by-device/`

本章介绍如何通过扫描涂鸦 App 生成的二维码，完成设备的配网激活流程。

:::note 前置条件
在阅读本章之前，请确保你已具备：
- **产品 PID** → 在[Tuya IoT 平台](https://iot.tuya.com)创建产品后获得，
  详见[创建和配置 Agent](../guides/create-agent.md)
- **设备授权码**（uuid + authkey）→ 在 IoT 平台产品页面申请，
  详见[创建 Agent](../guides/create-agent.md)第 4 步
:::

使用这种配网方式时，需要设备带摄像头功能，可以扫描 App 生成的二维码，如果设
备没有摄像头硬件，则无法使用此配网方式。

涂鸦 App 在配网流程中会生成一个包含 Wi-Fi 凭据和激活 Token 的二维码，设备
端用摄像头扫描该二维码即可完成免手动输入的自动激活。

激活成功后，云端会为设备分配 `devid`、`secret_key`、`local_key`，后续使用
`iot_client_init()` 以及 AI SDK 接口时均需使用这三个字段。

## App 侧操作流程 {#app-侧操作流程}

<div className="app-screenshots">

**第一步：** 在涂鸦 App 首页点击右上角 **"+"**，选择 **"添加设备"**。

![添加设备入口](../images/pair_device_start.jpg)

**第二步：** 在设备类别列表中选择对应的产品品类（例如：摄像机 → 智能摄像机
Wi-Fi）。

![选择产品品类](../images/pair_device_product_category.jpg)

**第三步：** App 显示配网二维码，提示用户将二维码对准设备摄像头，保持
15-20cm 距离，等待设备发出提示音。

![配网二维码](../images/pair_device_qrcode.jpg)

</div>

二维码内容是一段固定格式的 JSON 字符串：

```json
{"s":"<SSID>","p":"<password>","t":"<token>"}
```

其中：

| 字段 | 说明 |
|------|------|
| `s`  | Wi-Fi SSID |
| `p`  | Wi-Fi 密码 |
| `t`  | 涂鸦云激活 Token（前两字符编码 Region） |

## 设备侧实现流程 {#设备侧实现流程}

```
stbi_load(jpg_path)                          // 1. 解码 JPEG -> 灰度像素缓冲
        |
        v
quirc_resize / quirc_begin / quirc_end       // 2. quirc 定位并解码二维码
quirc_decode()
        |
        v
json_get_str("s") / ("p") / ("t")           // 3. 解析 JSON，提取 SSID / 密码 / Token
        |
        v
iot_client_init_on_boarding_with_token()     // 4. 用 Token 激活设备，获得 devid 等凭据
        |
        v
iot_client_get_session_token()               // 5. 验证云端连通性，获取 AI 会话令牌
        |
        v
iot_client_deinit()                          // 6. 清理资源
```

## 关键 API {#关键-api}

### `iot_client_init_on_boarding_with_token()` {#iot_client_init_on_boarding_with_token}

```c
iot_client_t *iot_client_init_on_boarding_with_token(
    const iot_on_boarding_config_t *config,
    const char *token);
```

跳过 MQTT 等待，直接使用已知 Token 发起激活请求。Region 由 Token 前两字符自动
推导，无需手动指定。

:::warning 必须连接 MQTT，App 才判定配网成功
**App 只有在检测到设备连接上涂鸦云 MQTT 通道（设备上线）后，才会判定配网成功。**
仅完成 Token 激活、拿到 `devid` 等凭据但不连接 MQTT，App 端会显示配网失败/超时。

因此这一点现在由默认行为保证——自动连接是默认开启的，无需额外配置；只要不设 `.mqtt_disable_auto_connect`，设备就会在激活完成后自动连接 MQTT：

```c
iot_on_boarding_config_t cfg = {
    // ...
    // 不设 .mqtt_disable_auto_connect：默认即自动连接 MQTT，App 才能判定配网成功
};
```

若选择保持 `false`，则必须在激活成功后立即手动调用
`iot_client_connect()`。
:::

**`iot_on_boarding_config_t` 主要字段：**

| 字段 | 说明 |
|------|------|
| `uuid` | 设备 UUID（从涂鸦 IoT 平台申请的授权码） |
| `authkey` | 设备 Auth Key |
| `product_key` | 产品 PID |
| `firmware_key` | 固件 Key（可为空） |
| `timeout_ms` | 激活超时时间（毫秒） |
| `env` | 环境：`PROD` / `PRE` |

**返回值：** 成功返回 `iot_client_t *`，其中包含激活后的 `devid`、
`secret_key`、`local_key`，后续可直接用于初始化 `iot_client_init()`；失败返
回 `NULL`。

## 运行示例 {#运行示例}

```sh
# 使用默认参数（代码内置的测试授权码 + res/qr.jpg）
./build/scan_by_device_pair_demo

# 指定参数
./build/scan_by_device_pair_demo ./res/qr.jpg <uuid> <authkey> <product_key> <firmware_key>
```

> **注意：** 请在 `examples/posix/` 目录下运行，默认路径 `res/qr.jpg` 才能正确解析。
> 测试资源文件位于 `examples/posix/res/` 目录中。

成功输出示例：

```
=== scan-by-device pair demo ===
QR image     : res/qr.jpg
UUID         : tuyaXXXXXXXXXXXX
Product key  : p891xbkosae0dgda

[scan_by_device] Image loaded: res/qr.jpg (400x400)
[scan_by_device] QR payload: {"s":"MyWiFi","p":"password123","t":"AY..."}
[scan_by_device] SSID    : MyWiFi
[scan_by_device] Password: password123
[scan_by_device] Token   : AY...
[scan_by_device] Starting on-boarding with token...
[scan_by_device] Activation successful!
[scan_by_device] devid      : <device_id>
[scan_by_device] secret_key : <secret_key>
[scan_by_device] local_key  : <local_key>
[scan_by_device] Session token acquired (len=1234)
```

激活成功后，请保存设备凭据和已有的 `schema_id`。若 `client->schema` 非空，连同匹配的 [DP 快照](../guides/dp-persistence.md) 一起保存。重启时通过 `iot_client_init()` 恢复。没有可用 schema 时，设备仍可连接 MQTT。

## 注意事项 {#注意事项}

- 本示例使用 `stb_image` 从文件加载图片，实际产品中替换为摄像头实时帧
  即可，只需将像素数据写入 `quirc_begin()` 返回的缓冲区。
- Token 具有时效性，App 显示二维码后需在有效期内完成扫码激活。
- `firmware_key` 在大多数场景下可传空字符串。
