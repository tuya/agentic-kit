---
title: OpenAPI 配网
sidebar_label: OpenAPI 配网
sidebar_position: 7
---

# OpenAPI 配网

:::tip
需要订阅云激活设备服务，创建云项目并将设备注册方式勾选支持云激活。请先参考 [创建 App 和云项目](../guides/create-cloud-project.md) 仅需完成前 4 步即可：订阅云激活设备服务、进入云项目管理、创建云项目时设备注册方式勾选 **支持云激活**、获取 Client ID 和 Client Secret，不需要创建 App。
:::

本文介绍两种通过涂鸦 OpenAPI 完成设备配网和激活的方式。两种方式均适用于希望保留现有 App、用户体系和配网体验的场景；开发者可通过自有 App、蓝牙、局域网或其他既有通道与设备交互，无需依赖涂鸦 App 或涂鸦用户体系。

可根据产测流程和服务端承担的职责，选择以下方式：

- **方式一：获取配网 Token**——适用于产测流程支持烧录涂鸦设备授权码的场景。开发者服务端调用 OpenAPI 获取配网 Token，并通过既有通道下发给设备；设备使用已烧录的授权码携带 Token 向涂鸦云完成激活。
- **方式二：云端直接激活**——适用于已有成熟 IoT 设备认证体系和自有服务端，希望保持现有产测流程的场景。设备无需额外烧录涂鸦设备授权码；开发者服务端维护设备身份与涂鸦授权信息的映射关系。设备请求激活时，服务端调用 OpenAPI 完成激活，并将设备凭证等相关信息返回给设备。

## 方式一：获取配网 Token {#方式一获取配网token}

### 典型流程 {#方式一流程}

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户
    participant App as 开发者 App
    participant Cloud as 开发者云
    participant Device as 设备
    participant Tuya as 涂鸦云

    User->>App: 发起设备激活
    App->>Cloud: 请求激活 Token
    Cloud->>Tuya: 调用 POST /v2.0/cloud/thing/device/open-sdk/token
    Tuya-->>Cloud: 返回 Token
    Cloud-->>App: 返回 Token
    App->>Device: 下发 Token

    Device->>Tuya: Token + 授权码，完成激活
    Tuya-->>Device: 返回设备凭证
    Device->>Tuya: 设备上线
```

### 关键说明

- **设备身份信息烧录**：设备需在产测阶段烧录设备 UUID 和授权码（Auth Key）。这些信息用于设备向涂鸦云发起激活请求，开发者服务端无需维护每台设备对应的涂鸦授权信息。

- **配网 Token 下发**：用户在开发者 App 中发起激活后，开发者服务端调用目标涂鸦数据中心的 OpenAPI 获取配网 Token。所调用的 OpenAPI 数据中心决定设备最终激活和连接的涂鸦数据中心。服务端将返回的 `region`、`token` 和 `secret` 按 `{region}{token}{secret}` 拼接为完整 Token，再由 App 通过既有通道下发给设备。

- **设备完成激活**：设备收到完整 Token 并联网后，调用 `iot_client_init_on_boarding_with_token()` 完成激活。SDK 使用设备中已烧录的设备 UUID 和授权码与涂鸦云交互，激活成功后获得连接涂鸦云所需的设备凭证。

### API 参数与返回 {#方式一api参数与返回}

接口：`POST /v2.0/cloud/thing/device/open-sdk/token`

请求参数（body）：

| 参数 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `time_zone_id` | string | 否 | 设备时区 ID，IANA 格式，如 `Asia/Shanghai` |

返回参数（`result`）：

| 参数 | 类型 | 说明 |
|------|------|------|
| `token` | string | 设备配网 Token |
| `secret` | string | 配网密钥 |
| `expire_time` | number | 配网 Token 有效期（秒），当前为 300 |
| `region` | string | 分配的数据中心，如中国区 `AY` |

返回示例：

```json
{
  "success": true,
  "result": {
    "expire_time": 300,
    "region": "AY",
    "secret": "**_0",
    "token": "O3F**CID"
  }
}
```

> 参考文档：[OpenSDK设备获取激活令牌token](https://developer.tuya.com/cn/docs/cloud/026dc1f98c?id=Kg6wii0ipiltz)

### Token 格式 {#方式一token格式}

设备端接收的配网 Token 由三部分拼接而成：

```
{region}{token}{secret}
```

例如 `region="AY"`、`token="H73H8u7A"`、`secret="p4pX"` → 完整 Token 为 `AYH73H8u7Ap4pX`。

设备端 `iot_client_init_on_boarding_with_token()` 会自动从 Token 前两个字符解析数据中心 Region 信息。

## 方式二：云端直接激活 {#方式二云端直接激活}

### 典型流程 {#方式二流程}

```mermaid
sequenceDiagram
    autonumber
    actor User as 用户
    participant App as 开发者 App
    participant Device as 设备
    participant Cloud as 开发者云
    participant Tuya as 涂鸦云

    User->>App: 发起设备激活
    App->>Device: 下发激活指令
    Device->>Cloud: 请求激活
    Cloud->>Tuya: 调用 POST /v2.0/cloud/thing/device/open-sdk/active
    Tuya-->>Cloud: 返回设备凭证
    Cloud-->>Device: 下发设备凭证
    Device->>Tuya: 使用设备凭证上线
```

### 关键说明

- **保持现有产测流程**：设备无需额外烧录涂鸦设备授权码，可继续使用既有的设备身份信息、认证机制和产测流程。

- **服务端完成激活**：开发者服务端维护设备身份与涂鸦授权信息的映射关系。设备请求激活时，服务端先按既有机制验证设备身份，再调用目标涂鸦数据中心的 OpenAPI 完成激活；涂鸦授权信息和 OpenAPI 签名计算均保留在服务端。

- **设备加载和保存激活凭证**：服务端将激活返回的 `device_id`、`local_key`、`sec_key`、`region`、`schema_id` 和 `schema` 等信息下发给设备。设备应持久化保存这些激活信息；后续启动时，使用保存的信息调用 `iot_client_init()` 初始化并直接连接涂鸦云，无需再次激活。

### API 参数与返回 {#方式二api参数与返回}

接口：`POST /v2.0/cloud/thing/device/open-sdk/active`

请求参数（body）：

| 参数 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `uuid` | string | 是 | 设备 UUID |
| `product_key` | string | 是 | 产品 ID（PID） |
| `sdk_full_ver` | string | 是 | 设备 SDK 版本，如 `agentic-kit_0.5.0` |
| `sign` | string | 是 | 签名：参考[签名算法示例](../guides/sign-algorithm-demo.md) |
| `time` | long | 是 | 毫秒级的系统时间戳，即 sign 签名中使用的 time |
| `device_id` | string | 否 | 上次激活的设备ID ⚠️ 注意：设备 UUID 已成功激活过设备，且之前的设备尚未被重置的情况下，再次重新激活必须传入，否则返回“已激活”错误(错误码：2605) |
| `soft_ver` | string | 否 | 固件版本，默认 `1.0.0` |
| `time_zone_id` | string | 否 | 设备时区 ID，IANA 格式，如 `Asia/Shanghai` |
| `ip` | string | 否 | 设备 IP 地址，用于设备定位 |

返回参数（`result`）：

| 参数 | 类型 | 说明 |
|------|------|------|
| `device_id` | string | 激活后的设备 ID，对应 SDK 的 `devid` |
| `local_key` | string | 局域网控制加密密钥，对应 SDK 的 `local_key` |
| `sec_key` | string | 设备密钥，对应 SDK 的 `secret_key` |
| `schema_id` | string | 物模型 schema ID |
| `schema` | string | 物模型 schema JSON |
| `region` | string | 分配的数据中心，如 `AY` |

请求示例：

```json
{
  "product_key": "pidxxxx",
  "sdk_full_ver": "agentic-kit_0.5.0",
  "sign": "387331E3ACB69915B890BBC8FF6E5074752C000CD3FC0DE8DB5FE8D28D209380",
  "soft_ver": "1.0.0",
  "time": 1796811635182,
  "time_zone_id": "Asia/Shanghai",
  "uuid": "uuidxxxx",
  "device_id": "",
  "ip": "192.168.0.1"
}
```

返回示例：

```json
{
  "success": true,
  "result": {
    "device_id": "dev_idxxxx",
    "sec_key": "|AnpCrj@&uT_q;gf",
    "local_key": "e]*#**d=v|e('7}4",
    "region": "AY",
    "schema": "[{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":1,\"type\":\"obj\"}]",
    "schema_id": "xxxx"
  }
}
```

> 参考文档：[激活OpenSDK设备](https://developer.tuya.com/cn/docs/cloud/4db62e17a7?id=Kg6wiibrgkawz)

### sign 计算示例 {#方式二sign计算示例}

签名方式参考： [签名算法示例](../guides/sign-algorithm-demo.md)。`tuya_openapi.py cloud-activate` 已内置该签名计算，具体使用方式见[运行示例](#方式二运行示例)。实际产品中应在开发者自己的云端完成签名，不要将 `authKey` 下发到设备。

### 重新激活 {#重新激活}

- **重新激活**：如果设备 UUID 之前已成功激活过且未进行设备重置，再次调用激活接口时必须传入之前的 `device_id`，否则接口会返回“已激活”错误(错误码：2605)。设备重置后再次激活视为首次激活，不需要传 `device_id`。

## 设备重置（恢复出厂设置） {#设备重置恢复出厂设置}

根据设备 ID 将设备解绑并恢复出厂设置。重置后设备与原用户的绑定关系被清除，
设备需要重新走配网激活流程才能再次使用。

接口：`POST /v2.0/cloud/thing/{device_id}/reset`

| 参数 | 类型 | 位置 | 必填 | 说明 |
|------|------|------|------|------|
| `device_id` | string | path | 是 | 设备 ID |

返回示例：

```json
{
    "tid": "b8a2b49abbbc11eda71e169efc83a172",
    "result": true,
    "t": 1678065474602,
    "success": true
}
```

设备端收到云端下发的重置通知后，应清除本地保存的激活信息（uuid、authkey，以及方式二保存的
device_id、local_key、sec_key、schema 等），重新进入待配网状态。

> 参考文档：[恢复出厂设置](https://developer.tuya.com/cn/docs/cloud/187da401c3?id=Kcp5pqcrmyo21)

## 环境配置 {#环境配置}

| 环境变量 | 说明 | 示例 |
|----------|------|------|
| `TUYA_CLIENT_ID` | 涂鸦 IoT 平台的 Access ID | `xwm........` |
| `TUYA_CLIENT_SECRET` | 涂鸦 IoT 平台的 Access Secret | `95f13d4a616d407a...` |
| `TUYA_BASE_URL` | OpenAPI 地址 | `https://openapi.tuyacn.com` |
| `TUYA_DEVICE_AUTH_KEY` | 设备出厂 Auth Key（可选，未设置时脚本会提示输入） | `<authkey>` |

不同数据中心对应的 `TUYA_BASE_URL`：

| 数据中心 | URL |
|----------|-----|
| 中国 | `https://openapi.tuyacn.com` |
| 美西 | `https://openapi.tuyaus.com` |
| 欧洲 | `https://openapi.tuyaeu.com` |
| 印度 | `https://openapi.tuyain.com` |

## 运行示例 {#运行示例}

示例位于 `examples/posix/pair/api-activate/`，构建后 `tuya_openapi.py` 和示例二进制都位于 `build-examples/` 目录下：

```sh
cmake -S examples/posix -B build-examples
cmake --build build-examples --target activate_demo cloud_activation_demo
```

`<ca.pem>` 为用于验证涂鸦云 TLS 证书的 CA 证书路径，参见 [TLS 证书验证](../guides/tls-cert-verification.md)。

### 方式一：获取配网 Token {#方式一运行示例}

```sh
export TUYA_CLIENT_ID="your_client_id"
export TUYA_CLIENT_SECRET="your_secret"
export TUYA_BASE_URL="https://openapi.tuyacn.com"

# 1. 获取配网 Token，直接输出拼接好的 {region}{token}{secret}
python3 build-examples/tuya_openapi.py activation-token \
    --time-zone-id "Asia/Shanghai"

# 2. 设备端使用配网 Token 激活（管道传递 Token，
#    出厂 Auth Key 未设置时提示输入，也可用 TUYA_DEVICE_AUTH_KEY）
python3 build-examples/tuya_openapi.py activation-token \
    --time-zone-id "Asia/Shanghai" \
    | ./build-examples/cloud_activation_demo token <ca.pem> <uuid> <product_key> \
        build-examples/token-activation.json
```

### 方式二：云端直接激活 {#方式二运行示例}

```sh
export TUYA_CLIENT_ID="your_client_id"
export TUYA_CLIENT_SECRET="your_secret"
export TUYA_BASE_URL="https://openapi.tuyacn.com"

# 1. 云端直接激活并保存凭据（脚本内部按 HMAC_SHA256(uuid|time, authKey) 计算 sign，
#    出厂 Auth Key 未设置时提示输入，也可用 TUYA_DEVICE_AUTH_KEY）
#    重新激活时，在以下命令中添加：--device-id "<previous_device_id>"
python3 build-examples/tuya_openapi.py cloud-activate \
    --uuid "<uuid>" --product-key "<product_key>" \
    --sdk-full-ver "<sdk_full_ver>" --time-zone-id "Asia/Shanghai" \
    --output build-examples/activation.json
# 成功后输出：Saved Activation result to <absolute_path>

# 2. 设备端加载凭据，用 iot_client_init() 直连
./build-examples/cloud_activation_demo init <region> <ca.pem> build-examples/activation.json
```

## 注意事项 {#注意事项}
- OpenAPI 配网方式要求开发者必须先完成订阅 **云激活设备服务** 且云项目的设备注册方式勾选 **支持云激活**。
- 配网 Token 有有效期，需在有效期内完成设备激活；可用 `tuya_openapi.py pairing-result --poll` 轮询确认结果（`--timeout` 默认 100 秒）。
- `tuya_openapi.py` 使用 Python 标准库实现，无需安装额外依赖。
- 实际产品中，OpenAPI 调用应在厂商自己的后台服务中完成，**不应将 Access
  Secret 暴露在客户端或设备端**。
