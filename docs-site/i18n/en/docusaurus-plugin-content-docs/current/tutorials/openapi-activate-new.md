---
title: OpenAPI Provisioning
sidebar_label: OpenAPI Provisioning
sidebar_position: 7
---

# OpenAPI Provisioning

:::tip
You need to subscribe to the Cloud-based Device Activation Service and create a cloud project with the Device enrollment method set to **Support cloud activation**. First follow [Create an App and Cloud Project](../guides/create-cloud-project.md) and complete only the first 4 steps: subscribe to the Cloud-based Device Activation Service, open Cloud Project Management, select **Support cloud activation** as the Device enrollment method when creating the cloud project, and obtain the Client ID and Client Secret. You do not need to create an App.
:::

This page introduces two ways to provision and activate devices through the Tuya OpenAPI. Both approaches let you retain your existing App, user system, and provisioning experience. Developers can interact with devices through their own App, Bluetooth, a LAN, or another established channel, without depending on the Tuya App or Tuya user system.

Choose an approach based on the manufacturing process and the server responsibilities:

- **Method 1: Get a Provisioning Token**—suitable when the manufacturing process supports flashing Tuya device authorization codes. The developer's server calls the OpenAPI to obtain a Provisioning Token and delivers it to the device through an established channel. The device uses its flashed authorization code and the Token to activate with the Tuya cloud.
- **Method 2: Direct Cloud Activation**—suitable when devices have a mature IoT authentication system and an existing backend, and the existing manufacturing process should be retained. Devices do not need an additional flashed Tuya device authorization code. The developer's server maintains the mapping between device identities and Tuya authorization information; when a device requests Activation, the server calls the OpenAPI to activate it and returns the device credentials and related information to the device.

## Method 1: Get a Provisioning Token {#方式一获取配网token}

### Typical flow {#方式一流程}

```mermaid
sequenceDiagram
    autonumber
    actor User as User
    participant App as Developer App
    participant Cloud as Developer cloud
    participant Device as Device
    participant Tuya as Tuya cloud

    User->>App: Initiate device Activation
    App->>Cloud: Request the Activation token
    Cloud->>Tuya: POST /v2.0/cloud/thing/device/open-sdk/token
    Tuya-->>Cloud: Returns the token
    Cloud-->>App: Returns the token
    App->>Device: Deliver the token

    Device->>Tuya: Token + authorization code, completes Activation
    Tuya-->>Device: Returns device credentials
    Device->>Tuya: Device comes online
```

### Key considerations

- **Flashing device identity information**: During manufacturing, devices must be flashed with a device UUID and authorization code (Auth Key). This information enables a device to initiate Activation with the Tuya cloud; the developer's server does not need to maintain Tuya authorization information for each device.

- **Delivering the Provisioning Token**: After a user initiates Activation in the developer App, the developer's server calls the OpenAPI for the target Tuya data center to obtain a Provisioning Token. The selected OpenAPI data center determines the Tuya data center where the device is ultimately activated and connected. The server concatenates the returned `region`, `token`, and `secret` as `{region}{token}{secret}`, then the App delivers the complete Token to the device through an established channel.

- **Completing Activation on the device**: After receiving the complete Token and connecting to the network, the device calls `iot_client_init_on_boarding_with_token()` to complete Activation. The SDK uses the flashed device UUID and authorization code to communicate with the Tuya cloud. After successful Activation, the device receives the credentials required to connect to the Tuya cloud.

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

### Typical flow {#方式二流程}

```mermaid
sequenceDiagram
    autonumber
    actor User as User
    participant App as Developer App
    participant Device as Device
    participant Cloud as Developer cloud
    participant Tuya as Tuya cloud

    User->>App: Initiate device Activation
    App->>Device: Send activation instruction
    Device->>Cloud: Request Activation
    Cloud->>Tuya: POST /v2.0/cloud/thing/device/open-sdk/active
    Tuya-->>Cloud: Returns device credentials
    Cloud-->>Device: Deliver device credentials
    Device->>Tuya: Connect using device credentials
```

### Key considerations

- **Retaining the existing manufacturing process**: Devices do not need an additional flashed Tuya device authorization code. They can continue to use their existing device identity information, authentication mechanism, and manufacturing process.

- **Server-side Activation**: The developer's server maintains the mapping between device identities and Tuya authorization information. When a device requests Activation, the server first verifies its identity through the existing mechanism, then calls the OpenAPI for the target Tuya data center to activate the device. Tuya authorization information and OpenAPI signature calculation remain on the server.

- **Loading and saving device credentials**: The server delivers the Activation response's `device_id`, `local_key`, `sec_key`, `region`, `schema_id`, `schema`, and other information to the device. The device must persist this Activation information. On subsequent startups, it uses the saved information to call `iot_client_init()` and connects directly to the Tuya cloud without activating again.

### API parameters and response {#方式二api参数与返回}

Endpoint: `POST /v2.0/cloud/thing/device/open-sdk/active`

Request parameters (body):

| Parameter | Type | Required | Description |
|------|------|------|------|
| `uuid` | string | Yes | Device UUID |
| `product_key` | string | Yes | Product ID (PID) |
| `sdk_full_ver` | string | Yes | Device SDK version, e.g. `agentic-kit_0.5.0` |
| `sign` | string | Yes | Signature: see the [signature algorithm examples](../guides/sign-algorithm-demo.md) |
| `time` | long | Yes | 13-digit millisecond timestamp; the `time` used in the `sign` signature. ⚠️ Note: use the current timestamp — it is valid for 5 minutes |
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

For the signing method, see the [signature algorithm examples](../guides/sign-algorithm-demo.md). `tuya_openapi.py cloud-activate` already computes this signature internally; see [Running the examples](#方式二运行示例) for usage. In a real product, compute the signature on the developer's own cloud and never deliver `authKey` to devices.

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
| `TUYA_DEVICE_AUTH_KEY` | Device factory Auth Key (optional; the script prompts for it when unset) | `<authkey>` |

`TUYA_BASE_URL` for each data center:

| Data center | URL |
|----------|-----|
| China | `https://openapi.tuyacn.com` |
| US West | `https://openapi.tuyaus.com` |
| Europe | `https://openapi.tuyaeu.com` |
| India | `https://openapi.tuyain.com` |

## Running the examples {#运行示例}

The examples live in `examples/posix/pair/api-activate/`; after the build, `tuya_openapi.py` and the example binaries are all in `build-examples/`:

```sh
cmake -S examples/posix -B build-examples
cmake --build build-examples --target activate_demo cloud_activation_demo
```

`<ca.pem>` is the path to the PEM CA file used to verify the Tuya cloud TLS certificate; see [TLS certificate verification](../guides/tls-cert-verification.md).

### Method 1: Get a Provisioning Token {#方式一运行示例}

```sh
export TUYA_CLIENT_ID="your_client_id"
export TUYA_CLIENT_SECRET="your_secret"
export TUYA_BASE_URL="https://openapi.tuyacn.com"

# 1. Obtain a Provisioning Token; prints the concatenated {region}{token}{secret}
python3 build-examples/tuya_openapi.py activation-token \
    --time-zone-id "Asia/Shanghai"

# 2. The device activates with the Provisioning Token (the token is piped in;
#    the factory Auth Key is prompted for when TUYA_DEVICE_AUTH_KEY is unset)
python3 build-examples/tuya_openapi.py activation-token \
    --time-zone-id "Asia/Shanghai" \
    | ./build-examples/cloud_activation_demo token <ca.pem> <uuid> <product_key> \
        build-examples/token-activation.json
```

### Method 2: Direct Cloud Activation {#方式二运行示例}

```sh
export TUYA_CLIENT_ID="your_client_id"
export TUYA_CLIENT_SECRET="your_secret"
export TUYA_BASE_URL="https://openapi.tuyacn.com"

# 1. Activate on the cloud and save the credentials (the script computes
#    sign = HMAC_SHA256(uuid|time, authKey) internally; the factory Auth Key
#    is prompted for when TUYA_DEVICE_AUTH_KEY is unset)
#    For reactivation, add: --device-id "<previous_device_id>"
python3 build-examples/tuya_openapi.py cloud-activate \
    --uuid "<uuid>" --product-key "<product_key>" \
    --sdk-full-ver "<sdk_full_ver>" --time-zone-id "Asia/Shanghai" \
    --output build-examples/activation.json
# On success: Saved Activation result to <absolute_path>

# 2. The device loads the credentials and connects directly with iot_client_init()
./build-examples/cloud_activation_demo init <region> <ca.pem> build-examples/activation.json
```

## Notes {#注意事项}
- OpenAPI provisioning requires the developer to first subscribe to the **Cloud-based Device Activation Service** and set the project's Device enrollment method to **Support cloud activation**.
- The Provisioning Token has a validity period; complete device Activation before it expires. You can poll for the result with `tuya_openapi.py pairing-result --poll` (`--timeout` defaults to 100 seconds).
- `tuya_openapi.py` is implemented with the Python standard library and requires no extra dependencies.
- In a real product, OpenAPI calls should be made in the manufacturer's own backend service; **do not expose the Access Secret on the client or the device**.
