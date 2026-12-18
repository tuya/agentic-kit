---
title: OpenAPI Provisioning
sidebar_label: OpenAPI Provisioning
sidebar_position: 7
---

# OpenAPI Provisioning

:::tip
You need to subscribe to the Cloud-based Device Activation Service and create a cloud project with the Device enrollment method set to **Support cloud activation**. First follow [Create an App and Cloud Project](../guides/create-cloud-project.md) and complete only the first 4 steps: subscribe to the Cloud-based Device Activation Service, open Cloud Project Management, select **Support cloud activation** as the Device enrollment method when creating the cloud project, and obtain the Client ID and Client Secret. You do not need to create an App.
:::

This page introduces two ways to provision devices through the Tuya OpenAPI, **neither of which depends on the Tuya App**.
The first two provisioning methods both require users to install and use the Tuya App to complete QR-code provisioning. However, in some scenarios,
device manufacturers may:

- Have their own App or backend system and do not want to depend on the Tuya App
- Have devices with neither a screen nor a camera

In these cases, you can provision devices through the Tuya OpenAPI:

- **Method 1: Get a Provisioning Token** — devices are already flashed with an authorization code. The server calls the OpenAPI to obtain a Provisioning Token and passes it to the device, which completes Activation with the Tuya cloud.
- **Method 2: Direct Cloud Activation** — devices need no flashed authorization code; this suits developers who already have an IoT platform and device connection/authentication system, with authorization codes managed by their own platform. The server calls the OpenAPI to activate the device directly and delivers the returned `device_id`, `local_key`, `sec_key`, and other credentials to the device, which connects to the Tuya cloud directly.

## Method 1: Get a Provisioning Token {#方式一获取配网token}

### Suitable scenarios {#方式一适用选型场景}

- Devices are already flashed with an authorization code at the factory;
- No need to create and manage users in the Tuya cloud;
- The developer's server only needs one OpenAPI call to obtain a Provisioning Token, then passes the Token to the device by any means (serial port, Bluetooth, HTTP, etc.); the device calls `iot_client_init_on_boarding_with_token()` to complete Activation.

### Flow {#方式一流程}

```
[Server / script]                                     [Device]
    |  1. POST /v2.0/cloud/thing/device/open-sdk/token   |
    |     (obtain token, secret, region, expire_time)    |
    |                                                    |
    |  2. Concatenate {region}{token}{secret}            |
    |     Pass to device ------------------------------->|
    |                                                    |
    |                              3. iot_client_init_on_boarding_with_token()
    |                                 (activate the device with the token)
```

### API parameters and response {#方式一api参数与返回}

Endpoint: `POST /v2.0/cloud/thing/device/open-sdk/token`

Request parameters (body):

| Parameter | Type | Required | Description |
|------|------|------|------|
| `time_zone_id` | string | No | Device time zone ID in IANA format, e.g. `Asia/Shanghai` |

Response parameters (`result`):

| Parameter | Type | Description |
|------|------|------|
| `token` | string | Device Provisioning Token |
| `secret` | string | Provisioning secret |
| `expire_time` | number | Provisioning Token validity in seconds; currently 300 |
| `region` | string | Assigned data center, e.g. `AY` for China |

Response example:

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

> Reference: [OpenSDK Device Gets Activation Token](https://developer.tuya.com/en/docs/cloud/026dc1f98c?id=Kg6wii0ipiltz)

### Token format {#方式一token格式}

The Provisioning Token the device receives is concatenated from three parts:

```
{region}{token}{secret}
```

For example: `region="AY"`, `token="H73H8u7A"`, `secret="p4pX"` → the complete Token is `AYH73H8u7Ap4pX`.

The device-side `iot_client_init_on_boarding_with_token()` automatically parses the data center Region from the first two characters of the Token.

## Method 2: Direct Cloud Activation {#方式二云端直接激活}

### Suitable scenarios {#方式二适用选型场景}

- Devices need no flashed authorization code; the developer already has a mature IoT platform and device connection/authentication system, with device identity and authorization codes managed by the developer's own platform.
- Activation timing, retries, reactivation, and business logic should be fully controlled and managed by the developer's own platform.
- Devices only need to receive `device_id`, `local_key`, `sec_key`, and other credentials from their own platform and connect directly to the Tuya cloud; no extra activation request is made from the device.
- No need to create and manage users in the Tuya cloud.

### Flow {#方式二流程}

```
[Server / script]                                     [Device]
    |  1. Compute sign with uuid / authKey stored on the platform
    |                                                    |
    |  2. POST /v2.0/cloud/thing/device/open-sdk/active  |
    |     (obtain device_id, local_key, sec_key, schema, region)
    |                                                    |
    |     3. Deliver credentials via own channel ------->|
    |                                                    |
    |                          4. iot_client_init() connects to the Tuya cloud directly (TODO: this script will be added later)
```

### API parameters and response {#方式二api参数与返回}

Endpoint: `POST /v2.0/cloud/thing/device/open-sdk/active`

Request parameters (body):

| Parameter | Type | Required | Description |
|------|------|------|------|
| `uuid` | string | Yes | Device UUID |
| `product_key` | string | Yes | Product ID (PID) |
| `sdk_full_ver` | string | Yes | Device SDK version, e.g. `agentic-kit_0.5.0` |
| `sign` | string | Yes | Signature: `HMAC_SHA256(uuid\|time, authKey).toUpperCase()`, result in uppercase; see the [signature algorithm examples](../guides/sign-algorithm-demo.md) |
| `time` | long | Yes | 13-digit millisecond timestamp; the `time` used in the `sign` signature |
| `device_id` | string | No | ⚠️ Note: required when the device UUID has already been activated and no device reset has been performed; reactivation must pass it, otherwise the API returns an "already activated" error (error code: 2605) |
| `soft_ver` | string | No | Firmware version; defaults to `1.0.0` |
| `time_zone_id` | string | No | Device time zone ID in IANA format, e.g. `Asia/Shanghai` |
| `ip` | string | No | Device IP address, used for device location |

Response parameters (`result`):

| Parameter | Type | Description |
|------|------|------|
| `device_id` | string | Device ID after activation; maps to the SDK's `devid` |
| `local_key` | string | LAN control encryption key; maps to the SDK's `local_key` |
| `sec_key` | string | Device secret key; maps to the SDK's `secret_key` |
| `schema_id` | string | Thing-model schema ID |
| `schema` | string | Thing-model schema JSON |
| `region` | string | Assigned data center, e.g. `AY` |

Request example:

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

Response example:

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

> Reference: [Activate an OpenSDK Device](https://developer.tuya.com/en/docs/cloud/4db62e17a7?id=Kg6wiibrgkawz)

### Sign calculation example {#方式二sign计算示例}

The signature parameter format is `uuid|time`, keyed by the device's `authKey`, using HMAC-SHA256 and output as uppercase; `time` is a 13-digit millisecond timestamp. See the [signature algorithm examples](../guides/sign-algorithm-demo.md) for runnable samples in Python, Java, Go, and Node.js. `tuya_openapi.py open-sdk-active` already computes this signature internally; see [Running the examples](#方式二运行示例) for usage. In a real product, compute the signature on the developer's own cloud and never deliver `authKey` to devices.

### Reactivation {#重新激活}

- **Reactivation**: if the device UUID was previously activated and has not been reset, calling the activation API again must pass the previous `device_id`, otherwise the API returns an "already activated" error (error code: 2605). After a device reset, activating again counts as first activation and `device_id` is not required.

## Device Reset (Restore Factory Defaults) {#设备重置恢复出厂设置}

Unbind the device and restore it to factory defaults based on the device ID. After a reset, the binding between the device and the original user is cleared,
and the device must go through the Provisioning and Activation flow again before it can be used.

Endpoint: `POST /v2.0/cloud/thing/{device_id}/reset`

| Parameter | Type | Location | Required | Description |
|------|------|------|------|------|
| `device_id` | string | path | Yes | Device ID |

Response example:

```json
{
    "tid": "b8a2b49abbbc11eda71e169efc83a172",
    "result": true,
    "t": 1678065474602,
    "success": true
}
```

After the device receives the reset notification from the cloud, it should clear the locally stored Activation information (uuid, authkey, and the
device_id, local_key, sec_key, schema, etc. saved by Method 2) and return to the pending-Provisioning state.

> Reference: [Restore Factory Defaults](https://developer.tuya.com/en/docs/cloud/187da401c3?id=Kcp5pqcrmyo21)

## Environment configuration {#环境配置}

| Environment variable | Description | Example |
|----------|------|------|
| `TUYA_CLIENT_ID` | Tuya IoT Platform Access ID | `xwm........` |
| `TUYA_CLIENT_SECRET` | Tuya IoT Platform Access Secret | `95f13d4a616d407a...` |
| `TUYA_BASE_URL` | OpenAPI endpoint | `https://openapi.tuyacn.com` |

`TUYA_BASE_URL` for each data center:

| Data center | URL |
|----------|-----|
| China | `https://openapi.tuyacn.com` |
| US West | `https://openapi.tuyaus.com` |
| Europe | `https://openapi.tuyaeu.com` |
| India | `https://openapi.tuyain.com` |

## Running the examples {#运行示例}

`tuya_openapi.py` lives in `examples/posix/pair/api-activate/` and is copied next to the `activate_demo` binary at build time.

### Method 1: Get a Provisioning Token {#方式一运行示例}

```sh
export TUYA_CLIENT_ID="your_client_id"
export TUYA_CLIENT_SECRET="your_secret"
export TUYA_BASE_URL="https://openapi.tuyacn.com"

# One-shot script
./build/activate-cloud-token-demo.sh

# Or run step by step
# 1. Obtain a Provisioning Token (prints token / secret / region / expire_time)
python3 ./build/tuya_openapi.py open-sdk-token --time-zone-id "Asia/Shanghai"

# 2. Device activates with the Provisioning Token; concatenate the complete $PAIRING_TOKEN: {region}{token}{secret}
#    e.g. region=AY, token=H73H8u7A, secret=p4pX -> AYH73H8u7Ap4pX
./build/activate_demo "$PAIRING_TOKEN" <uuid> <authkey> <product_key>

# Unbind after activation and print binding status before and after the reset
./build/activate_demo "$PAIRING_TOKEN" <uuid> <authkey> <product_key> --release
```

`--release` queries cloud binding status before and after `iot_client_reset()`, printing
`enable` (still bound), `reset` (unbound), or `reset_factory` (factory reset requested).
A failed query prints its error code. After unbinding, the cloud may reject the old device
credentials; the demo reports that query failure as returned. The final query calls
`iot_get_binding_status()` with credentials saved before reset destroyed the original client.
It does not create another client.

### Method 2: Direct Cloud Activation {#方式二运行示例}

```sh
export TUYA_CLIENT_ID="your_client_id"
export TUYA_CLIENT_SECRET="your_secret"
export TUYA_BASE_URL="https://openapi.tuyacn.com"

# One-shot script
#    TODO: this script will be added later ./build/activate-cloud-active-demo.sh

# Or run step by step
# 1. The developer's cloud calls the cloud activation API; the script computes
#    sign = HMAC_SHA256(uuid|time, authKey) internally
python3 ./build/tuya_openapi.py open-sdk-active \
    --uuid <uuid> --authkey <authkey> \
    --product-key <product_key> --sdk-full-ver <sdk_full_ver> \
    --time-zone-id "Asia/Shanghai"

# 2. Deliver and persist the returned device_id / local_key / sec_key / region / schema / schema_id
#    to the device, which connects directly with iot_client_init()
#    Device-side reference
#    TODO: this script will be added later ./build/dp_management_demo <device_id> <sec_key> <local_key> <schema_id>
```

## Notes {#注意事项}
- OpenAPI provisioning requires the developer to first subscribe to the **Cloud-based Device Activation Service** and set the project's Device enrollment method to **Support cloud activation**.
- The Provisioning Token has a validity period; complete device Activation before it expires. You can poll for the result with `tuya_openapi.py pairing-result --poll` (`--timeout` defaults to 100 seconds).
- `tuya_openapi.py` is implemented with the Python standard library and requires no extra dependencies.
- In a real product, OpenAPI calls should be made in the manufacturer's own backend service; **do not expose the Access Secret on the client or the device**.
