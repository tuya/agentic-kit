---
title: OpenAPI 配网（新版）
sidebar_label: OpenAPI 配网（新版）
sidebar_position: 7
---

# OpenAPI 配网（新版）

:::tip
需要订阅云激活设备服务，创建云项目并勾选支持云激活。请先参考 [创建 App 和云项目](../guides/create-cloud-project.md) 仅需完成前 4 步即可：订阅云激活设备服务、进入云项目管理、创建云项目时勾选 **支持云激活**、获取 Client ID 和 Client Secret，不需要创建 App。
:::

本文介绍两种通过涂鸦 OpenAPI 完成设备配网的方式，**不需要创建 App，也不需要将 App 关联到云项目**。
前两种配网方式都需要用户安装并使用涂鸦 App 来完成扫码配网。但在某些场景下，
设备厂商可能：

- 拥有自己的 App 或后台系统，不希望依赖涂鸦 App
- 设备没有屏幕也没有摄像头

此时可以通过涂鸦 OpenAPI 完成设备配网：

- **方式一：获取配网 Token** —— 适合没有成熟 IoT 平台、设备已烧录涂鸦授权码的开发者。服务端调用 OpenAPI 获取配网 Token 并交给设备，设备调用 `iot_client_init_on_boarding_with_token()` 完成激活。
- **方式二：云端直接激活** —— 适合已有 IoT 平台和设备连接认证体系、授权码由自己平台管理的开发者，设备无需烧录涂鸦授权码。服务端调用 OpenAPI 直接激活设备，将返回的 `device_id`、`local_key`、`sec_key` 等凭证下发给设备，设备直接连接涂鸦云。

## 方式一：获取配网 Token {#方式一获取配网token}

### 适用选型场景 {#方式一适用选型场景}

- 客户没有成熟的 IoT 平台和用户体系，不想在涂鸦云中创建和管理用户；
- 设备在产线已烧录涂鸦授权码，设备端已经接入本 SDK；
- 服务端只需一次 OpenAPI 调用即可获取配网 Token，然后通过任意方式（串口、蓝牙、HTTP 等）将 Token 传递给设备，设备调用 `iot_client_init_on_boarding_with_token()` 即可完成激活。

### 流程 {#方式一流程}

```
[服务端 / 脚本]                                     [设备端]
    |  1. POST /v2.0/cloud/thing/device/open-sdk/token  |
    |     (获取 token, secret, region, expire_time)     |
    |                                                   |
    |  2. 拼接 {region}{token}{secret}                  |
    |     通过串口 / BLE / HTTP 等传给设备 ------------>|
    |                                                   |
    |                          3. iot_client_init_on_boarding_with_token()
    |                             (用 token 激活设备)
```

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

### 适用选型场景 {#方式二适用选型场景}

- 客户已有成熟的 IoT 平台和设备连接认证体系，设备身份与授权码由自己的平台管理，设备无需烧录涂鸦授权码。
- 设备激活的时机、重试、重新激活和业务逻辑希望完全由客户控制。
- 设备只需要从自己的平台拿到 `device_id`、`local_key`、`sec_key` 等凭证，直接连接涂鸦云，不需要在设备端额外发起激活请求。

### 流程 {#方式二流程}

```
[服务端 / 脚本]                                       [设备端]
    |  1. 使用平台保存的 uuid / authKey 计算 sign         |
    |                                                     |
    |  2. POST /v2.0/cloud/thing/device/open-sdk/active   |
    |     (获取 device_id, local_key, sec_key, schema, region)
    |                                                     |
    |     3. 通过平台自有通道下发凭证 ------------------->|
    |                                                     |
    |                          4. iot_client_init() 直接连接涂鸦云（TODO-TODO这个运行示例脚本后续补充）
```

### API 参数与返回 {#方式二api参数与返回}

接口：`POST /v2.0/cloud/thing/device/open-sdk/active`

请求参数（body）：

| 参数 | 类型 | 必填 | 说明 |
|------|------|------|------|
| `uuid` | string | 是 | 设备 UUID |
| `product_key` | string | 是 | 产品 ID（PID） |
| `sdk_full_ver` | string | 是 | 设备 SDK 版本，如 `agentic-kit_0.5.0` |
| `sign` | string | 是 | 签名：`HMAC_SHA256(uuid + "|" + time, authKey).toUpperCase()`，结果转为大写 |
| `time` | long | 是 | 13 位毫秒时间戳，即 sign 签名中使用的 time |
| `device_id` | string | 否 | ⚠️注意：设备UUID已成功激活过且未调用设备重置，再次重新激活必须传入，否则返回“已激活”错误(错误码：2605) |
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

签名原文为 `<uuid> + "|" + <time>`，密钥为设备的 `authKey`，算法为 HMAC-SHA256，输出大写；`time` 为 13 位毫秒时间戳。`tuya_openapi.py open-sdk-active` 已内置该签名计算，具体使用方式见[运行示例](#方式二运行示例)。实际产品中应在客户云端完成签名，不要将 `authKey` 下发到设备。

### 重新激活 {#重新激活}

- **重新激活**：如果设备 UUID 之前已经激活过且未进行设备重置，再次调用激活接口时必须传入之前的 `device_id`，否则接口会返回“已激活”错误。设备重置后再次激活视为首次激活，不需要传 `device_id`。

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

不同数据中心对应的 `TUYA_BASE_URL`：

| 数据中心 | URL |
|----------|-----|
| 中国 | `https://openapi.tuyacn.com` |
| 美西 | `https://openapi.tuyaus.com` |
| 欧洲 | `https://openapi.tuyaeu.com` |
| 印度 | `https://openapi.tuyain.com` |

## 运行示例 {#运行示例}

`tuya_openapi.py` 位于 `examples/posix/pair/api-activate/`，构建后拷贝到 `activate_demo` 同目录。

### 方式一：获取配网 Token {#方式一运行示例}

```sh
export TUYA_CLIENT_ID="your_client_id"
export TUYA_CLIENT_SECRET="your_secret"
export TUYA_BASE_URL="https://openapi.tuyacn.com"

# 一键脚本
./build/activate-cloud-token-demo.sh

# 或分步执行
# 1. 获取配网 Token（输出 token / secret / region / expire_time）
python3 ./build/tuya_openapi.py open-sdk-token --time-zone-id "Asia/Shanghai"

# 2. 设备端使用配网 Token 激活，拼接完整 $PAIRING_TOKEN：{region}{token}{secret}
#    例如 region=AY、token=H73H8u7A、secret=p4pX -> AYH73H8u7Ap4pX
./build/activate_demo "$PAIRING_TOKEN" <uuid> <authkey> <product_key>

# 激活后主动解绑，并查询、输出解绑前后的绑定状态
./build/activate_demo "$PAIRING_TOKEN" <uuid> <authkey> <product_key> --release
```

`--release` 会在调用 `iot_client_reset()` 前后各查询一次云端绑定状态，输出
`enable`（仍绑定）、`reset`（已解绑）或 `reset_factory`（恢复出厂请求）。
查询失败时输出实际错误码；解绑后云端可能已不再接受旧设备凭证，此时也会如实输出查询失败。
解绑后的查询使用提前保存的设备凭证调用 `iot_get_binding_status()`，原 client 已被 reset 释放，
无需重新创建 client。

### 方式二：云端直接激活 {#方式二运行示例}

```sh
export TUYA_CLIENT_ID="your_client_id"
export TUYA_CLIENT_SECRET="your_secret"
export TUYA_BASE_URL="https://openapi.tuyacn.com"

# 一键脚本
#    TODO-TODO这个运行示例脚本后续补充 ./build/activate-cloud-active-demo.sh

# 或分步执行
# 1. 客户云端调用云激活接口，脚本内部按 HMAC_SHA256(uuid|time, authKey) 计算 sign
python3 ./build/tuya_openapi.py open-sdk-active \
    --uuid <uuid> --authkey <authkey> \
    --product-key <product_key> --sdk-full-ver <sdk_full_ver> \
    --time-zone-id "Asia/Shanghai"

# 2. 将返回的 device_id / local_key / sec_key / region / schema / schema_id
#    下发并持久化到设备，设备端用 iot_client_init() 直连
#    设备侧参考
#    TODO-TODO这个运行示例脚本后续补充  ./build/dp_management_demo <device_id> <sec_key> <local_key> <schema_id>
```

## 注意事项 {#注意事项}
- OpenAPI 配网方式要求开发者必须先完成订阅 **云激活设备服务** 且云项目勾选 **支持云激活**。
- 配网 Token 有有效期，需在有效期内完成设备激活；可用 `tuya_openapi.py pairing-result --poll` 轮询确认结果（`--timeout` 默认 100 秒）。
- `tuya_openapi.py` 使用 Python 标准库实现，无需安装额外依赖。
- 实际产品中，OpenAPI 调用应在厂商自己的后台服务中完成，**不应将 Access
  Secret 暴露在客户端或设备端**。
