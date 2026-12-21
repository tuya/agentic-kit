---
title: OpenSDK 设备云激活
sidebar_label: OpenSDK 设备云激活
---

# OpenSDK 设备云激活

POSIX 示例 `cloud_activation_demo` 演示两条流程。开发者可以直接在云端激活设备，再用返回的凭据初始化设备。也可以先申请设备激活 token，由设备通过 ATOP 完成激活。示例运行在已联网的设备或主机上。已有激活 JSON 时，可以直接[加载凭据并连接 MQTT](#use-saved-credentials)。

## 涂鸦 IoT 平台配置 {#cloud-project-setup}

1. 登录 [涂鸦开发者平台](https://platform.tuya.com/)。在 **云开发 → 云服务 → 我的服务** 中选择对应的数据中心，搜索 **云激活设备服务**，进入服务详情并选择 **订阅资源包**。[云激活设备服务详情](https://platform.tuya.com/cloud/products/detail?abilityId=2130959549123797082)
2. 在 **云开发 → 项目管理** 中创建或编辑云项目。如果目标项目的 **设备注册方式** 中提供 **支持云激活**，勾选后保存。
3. 在服务详情的 **已授权项目** 中确认目标项目已获得授权。也可以在项目的 **服务 API → 新增 API 授权** 中授权该服务。[授予云项目 API 调用权限](https://developer.tuya.com/cn/docs/iot/applying-for-api-group-permissions?id=Ka6vf012u6q76)
4. 进入同一个已授权的云项目，在 **概况 → 授权密钥** 中查看 **Access ID（Client ID）** 和 **Access Secret（Client Secret）**。从设备授权码清单的同一行取出出厂 UUID 和 Auth Key，并准备对应产品的 PID。OpenAPI 域名和设备区域应对应同一数据中心。[查看云项目授权密钥](https://developer.tuya.com/cn/docs/iot/manage-projects?id=Ka49p0n8vkzm6) · [领取设备授权码](../get-authkey.md)

## 构建和配置示例 {#build-the-example}

在仓库根目录运行以下命令。C 示例和配套的 Python 脚本都位于 `build-examples/`。

```sh
cmake -S examples/posix -B build-examples
cmake --build build-examples --target cloud_activation_demo
```

### 输入激活所需的凭据 {#openapi-credentials}

在开发者主机的终端运行下文的命令，按提示粘贴对应的值并按回车。终端会显示 Access ID，每输入一个密钥字符会显示一个 `*`。

| 提示 | 填写的值 | 自动化环境变量 |
|---|---|---|
| `Cloud project Access ID` | 已授权云项目的 Access ID | `TUYA_CLIENT_ID` |
| `Cloud project Access Secret` | 同一个云项目的 Access Secret | `TUYA_CLIENT_SECRET` |
| `Device factory Auth Key` | 授权码清单中与命令里 UUID 同一行的 Auth Key | `TUYA_DEVICE_AUTH_KEY` |

Python 用云项目密钥获取 OpenAPI 的 `access_token`。出厂 Auth Key 用来给设备激活请求签名，直接激活时由 Python 使用，设备端激活时由 C 示例使用。

脚本默认使用中国数据中心的 `https://openapi.tuyacn.com`。其他数据中心请在子命令前添加 `--base-url` 和对应的 OpenAPI 地址，或为 Python 进程设置 `TUYA_BASE_URL`。将示例中的 `DEVICE_UUID`、`PRODUCT_PID` 和 `Asia/Shanghai` 换成设备 UUID、产品 PID 和设备所在地的时区 ID。`SDK_FULL_VERSION` 填设备使用的完整 SDK 版本，例如 `agentic-kit_0.5.0-dev`。可以运行 `tools/bump_version show` 查看当前仓库的版本。

`CA_PEM_PATH` 填用于验证涂鸦服务 TLS 证书的 PEM CA 文件路径。运行 C 示例时需要提供可读的 CA 文件。[TLS 证书验证](../guides/tls-cert-verification.md)

## 方式一：开发者在云端直接激活 {#direct-cloud-activation}

`cloud-activate` 调用 `POST /v2.0/cloud/thing/device/open-sdk/active`。脚本使用设备 Auth Key 对 `uuid|time` 做 HMAC-SHA256，签名转为大写十六进制，`time` 为 Unix 毫秒时间戳。[激活 OpenSDK 设备](https://developer.tuya.com/cn/docs/cloud/4db62e17a7?id=Kg6wiibrgkawz)

`--output` 在激活成功后创建仅文件所有者可访问的凭据文件，并输出保存路径。重新激活已激活且尚未重置的设备时，在命令中添加 `--device-id "上次激活的设备 ID"`。保存成功后，用该文件[加载凭据并连接 MQTT](#use-saved-credentials)。

```sh
python3 build-examples/tuya_openapi.py cloud-activate --uuid "DEVICE_UUID" --product-key "PRODUCT_PID" --sdk-full-ver "SDK_FULL_VERSION" --time-zone-id "Asia/Shanghai" --output build-examples/activation.json
```

## 方式二：开发者发 token，设备发起激活 {#device-activation-with-token}

`activation-token` 调用 `POST /v2.0/cloud/thing/device/open-sdk/token`，输出 SDK 所需的 `{region}{token}{secret}`。令牌有效期为 300 秒。[获取 OpenSDK 设备激活令牌](https://developer.tuya.com/cn/docs/cloud/026dc1f98c?id=Kg6wii0ipiltz)

整行运行以下命令。交互运行时，Python 先提示输入尚未提供的云项目凭据，C 示例收到令牌后再提示输入出厂 Auth Key。自动化运行时，将 `TUYA_DEVICE_AUTH_KEY` 提供给 C 示例进程。设备在尝试连接 MQTT 前保存凭据和 schema，并打印文件对应的区域码。

```sh
python3 build-examples/tuya_openapi.py activation-token --time-zone-id "Asia/Shanghai" | ./build-examples/cloud_activation_demo token "CA_PEM_PATH" "DEVICE_UUID" "PRODUCT_PID" build-examples/token-activation.json
```

## 加载凭据并连接 MQTT {#use-saved-credentials}

激活 JSON 的 `result` 包含 `device_id`、`sec_key`、`local_key` 和可选的 `schema_id`、`schema`。`init` 读取这些字段并连接 MQTT。将下例的 `AY` 换成设备实际区域码。使用 token 激活时，可以从 `Saved Activation result for region …` 获取该值，并将文件路径改为 `build-examples/token-activation.json`。

```sh
./build-examples/cloud_activation_demo init AY "CA_PEM_PATH" build-examples/activation.json
```

看到 `MQTT connected for device …` 表示连接和订阅成功，示例随后关闭连接并退出。首次连接 MQTT 失败时，若凭据已保存，可以用 `init` 和同一个文件重试。示例把凭据保存在 Git 忽略的 `build-examples/` 目录。请通过安全渠道传输凭据文件，并将需要长期使用的文件转存到受保护的位置。

## 排查常见错误 {#troubleshooting}

- **显示 `Usage`，随后出现 `BrokenPipeError`**。检查管道右侧是否传齐 `token <ca.pem> <uuid> <product_key> <new_activation.json>`。C 示例参数不足时会先退出，Python 写入令牌时管道已关闭。
- **显示 `No device Activation token received on standard input`**。查看 Python 在前面打印的错误码、说明和请求 ID。云端拒绝签发令牌时，C 示例会收到空输入。
- **云端返回 `2602` 和 `agentic-kit pairing app not found`**。核对云项目、数据中心和「云激活设备服务」授权，在提供该选项时启用「支持云激活」。配置确认后仍出现该错误，请把请求 ID、云项目和数据中心提供给涂鸦技术支持，请其确认此接口使用的配网 App 如何开通或关联。[提交技术工单](https://developer.tuya.com/cn/docs/iot/troubleshooting?id=K9258orwg9heh)
- **显示 `Activation output file already exists`**。用 `init` 加载已有凭据，或者为本次签发的凭据指定一个新文件名。
