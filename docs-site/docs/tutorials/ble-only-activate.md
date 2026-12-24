---
title: 纯 BLE 激活
sidebar_label: 纯 BLE 激活
---

# 纯 BLE 激活

ESP-IDF 示例 `examples/esp-idf/pair/pair-by-ble-only/` 使用 NimBLE 在真机上演示单模绑定。涂鸦 App 与云端完成激活，并通过扩展 Pairing（`0x0001`）把激活凭据交给设备。固件只启用 BLE 传输。

## ESP-IDF 产品与设备配置 {#configuration}

准备通过 USB 连接的 ESP32-S3 开发板，并在终端中启用 ESP-IDF 环境。示例已用 ESP-IDF 5.5.2 编译验证。

配网示例不加载产品 schema，只处理激活凭据、重连和解绑。需要 DP 控制或录音时，请使用下方的[完整产品示例](#panel-validation)。设备 UUID 和 Auth Key 的获取方法见 [获取设备授权](../get-authkey.md)。

首次配置时从仓库根目录执行以下命令。`set-target` 会重新生成 `sdkconfig`，已配置好 ESP32-S3 的工程请跳过这一步。

```sh
git submodule update --init --recursive
cd examples/esp-idf/pair/pair-by-ble-only
idf.py set-target esp32s3
idf.py menuconfig
```

在 `menuconfig` 中打开 **BLE-only activation example**，填写三项并保存。

- **Product identifier**（`CONFIG_BLE_ONLY_PRODUCT_KEY`）默认为 `judaytxe`。请按设备授权填写对应的产品标识。
- **Device UUID**（`CONFIG_BLE_ONLY_DEVICE_UUID`）填写 16 字节的设备 UUID，或由字母和数字组成的 20 字符 UUID。
- **Device Auth Key**（`CONFIG_BLE_ONLY_AUTH_KEY`）填写与该 UUID 配套的 32 字节 Auth Key。

## ESP-IDF 编译与烧录 {#esp-idf-build}

如果目录改名后 ESP-IDF 提示构建目录仍指向旧工程，请在新工程目录中执行 `idf.py fullclean` 后重新编译。此操作会保留 `sdkconfig`。

```sh
idf.py build
idf.py flash monitor
```

开发板尚未绑定时，串口日志显示 `Started BLE-only activation example (unbound)`，固件使用 `AKBLE` 作为 BLE 广播名称。

## ESP-IDF 绑定与重连 {#binding}

1. 打开手机蓝牙并确保手机联网，在涂鸦 App 中扫描并添加设备。看到 `Accepted BLE Activation credentials` 表示设备已保存激活凭据。
2. 重启后应显示 `Started BLE-only activation example (bound)`。从 App 重新连接，确认绑定仍有效。此示例不处理 DP 写入和查询。
3. 如需验证解绑，在设备保持连接时从 App 移除设备。若要在产品示例中沿用绑定，请跳过这一步。设备先写入解绑标记再应答，之后清除本地记录，断开后恢复未绑定广播。清除失败时，设备会在断开后继续重试。

## 选择纯 BLE 产品示例 {#panel-validation}

要使用 App 面板，可直接编译[AI 耳机（`judaytxe`）](./ble-only/ai-earphones.md)或[窗帘（`b9pa4ubn`）](./ble-only/curtain.md)。两个工程都包含绑定流程。若已在本示例完成绑定，请在新工程中使用相同的产品 ID、Device UUID 和 Auth Key，保留 NVS 后即可重连。

## ESP-IDF 常见问题 {#troubleshooting}

| 现象 | 处理方法 |
| --- | --- |
| 找不到设备 | 串口若显示 `Set the product and device identity in menuconfig`，请进入实际烧录的工程目录，运行 `idf.py menuconfig` 填好授权信息后重新编译烧录。若显示 `(bound)`，请在 App 中打开已有设备重连。 |
| 串口被占用 | 在原来的监视器中按 `Ctrl+]` 退出。多个串口时，可用 `idf.py -p PORT flash monitor` 指定开发板端口，将 `PORT` 替换为实际端口名。 |
| 绑定成功但没有 DP 日志 | `pair/pair-by-ble-only` 只演示绑定、重连和解绑。请烧录对应的[产品示例](#panel-validation)。 |
| CMake 提示找不到目标 | `build-examples` 用于 POSIX 主机示例。ESP32-S3 固件需在对应的 ESP-IDF 工程目录中执行 `idf.py build`。 |

## POSIX 离线回环示例 {#posix-offline}

源码位于 `examples/posix/pair/ble-only-activate/`。离线模式默认使用产品 `judaytxe` 和模拟激活凭据，在同一进程内模拟 App 和设备两端，依次执行扩展 Pairing 和已绑定重连。运行时无需手机、BLE 硬件或网络。首次配置主机构建时，CMake 可能需要联网下载依赖。

在仓库根目录执行以下命令。构建目标可写成 `ble_only_activate` 或目录名 `ble-only-activate`，生成的可执行文件名均为 `ble_only_activate`。

```sh
git submodule update --init --recursive
cmake -S examples/posix -B build-examples -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build-examples --target ble_only_activate -j 4
(cd build-examples && ./ble_only_activate)
```

不传参数或将首参设为 `-` 即可离线运行。看到 `bound reconnect verified without WiFi` 表示已验证绑定和重连。程序在当前工作目录生成 `ble-only-device-state.json`，每次运行都会重新绑定并覆盖该文件。

## POSIX 云端激活 {#posix-cloud}

使用有效的配网 Token 和已授权的测试设备。传入 Token 时，若省略第四个参数 `product_key`，默认产品 ID 为 `5gkeobhit9sd6odu`。请显式传入与设备授权匹配的产品 ID。Token 格式为 `{region}{token}{secret}`，获取方法见 [OpenAPI 配网教程](./openapi-activate.md#token-格式)。参数顺序为 `token`、`uuid`、`authkey`、`product_key`。

将 `TOKEN`、`DEVICE_UUID`、`AUTH_KEY` 和 `PRODUCT_KEY` 设为对应的值，然后在仓库根目录运行。

```sh
demo="$PWD/build-examples/ble_only_activate"
state_dir="$(mktemp -d)"
(cd "$state_dir" && "$demo" "$TOKEN" "$DEVICE_UUID" "$AUTH_KEY" "$PRODUCT_KEY")
```

程序先访问生产环境完成真实云端激活，再使用返回的凭据运行同一套 BLE 回环。`$state_dir/ble-only-device-state.json` 保存真实的 `localKey` 和 `secKey`，请将文件保留在私有目录。

协议与接入接口见 [Tuya BLE SDK 参考](../reference/tuya-ble.md#单模绑定)。
