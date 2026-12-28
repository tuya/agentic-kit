---
title: 纯 BLE 激活
sidebar_label: 纯 BLE 激活
---

# 纯 BLE 激活

涂鸦 App 完成云端激活，通过扩展 Pairing（`0x0001`）将凭据交给设备。下面三个 ESP-IDF 工程都包含单模绑定流程，可直接烧录目标工程。

## 选择工程 {#panel-validation}

先[对照 BLE 接入路径](../reference/tuya-ble.md#overview)。如果产品 ID 和 DP 与示例不同，按[自定义产品教程](./ble-only/custom-product.md)创建工程。

| 工程 | 从仓库根目录进入工程 | `menuconfig` 菜单 | 重启行为 |
| --- | --- | --- | --- |
| 仅激活，无 DP 控制 | `cd examples/esp-idf/pair/pair-by-ble-only` | **BLE-only activation example** | 恢复绑定 |
| [窗帘](./ble-only/curtain.md) | `cd examples/esp-idf/ble-only/curtain` | **Curtain (b9pa4ubn)** | 清除本地绑定，需重新添加 |
| [AI 耳机](./ble-only/ai-earphones.md) | `cd examples/esp-idf/ble-only/ai-earphones` | **AI earphones (judaytxe)** | 清除本地绑定，需重新添加 |

## ESP-IDF 产品与设备配置 {#configuration}

用 USB 连接 ESP32-S3 并启用 ESP-IDF 环境（示例使用 5.5.2）。在仓库根目录运行 `git submodule update --init --recursive`，然后执行[目标工程](#panel-validation)对应的 `cd` 命令。

各工程有独立的 `sdkconfig`。首次配置时运行以下命令。若工程已配置为 ESP32-S3，跳过会重新生成配置的 `set-target`。

```sh
idf.py set-target esp32s3
idf.py menuconfig
```

打开表中对应的菜单，按[设备授权](../get-authkey.md)填写并保存。

- **Product identifier**（`CONFIG_BLE_ONLY_PRODUCT_KEY`）仅在激活工程中可改，默认 `judaytxe`。产品工程使用菜单名中的固定 ID。
- **Device UUID**（`CONFIG_BLE_ONLY_DEVICE_UUID`）填写 16 字节的设备 UUID，或由字母和数字组成的 20 字符 UUID。
- **Device Auth Key**（`CONFIG_BLE_ONLY_AUTH_KEY`）填写与该 UUID 配套的 32 字节 Auth Key。

## ESP-IDF 编译与烧录 {#esp-idf-build}

如果目录改名后 ESP-IDF 提示构建目录仍指向旧工程，请在新工程目录中执行 `idf.py fullclean` 后重新编译。此操作会保留 `sdkconfig`。

纯 BLE 激活、窗帘和 AI 耳机示例共用启动逻辑。若 NVS 初始化返回 `ESP_ERR_NVS_NO_FREE_PAGES` 或 `ESP_ERR_NVS_NEW_VERSION_FOUND`，固件会擦除整个默认 NVS 分区后重试。该分区内其他命名空间的数据也会被删除。

```sh
idf.py build
idf.py flash monitor
```

后续在已配置的工程目录运行 `idf.py build flash monitor` 即可。

## ESP-IDF 绑定与重连 {#binding}

根据串口日志 `Started BLE-only activation example` 后的状态操作。

- `(unbound)` — 打开手机蓝牙并确保手机联网，在涂鸦 App 中添加 `AKBLE`。看到 `Accepted BLE Activation credentials` 表示凭据已保存。
- `(bound)` — 在 App 中打开已有设备重连。仅激活工程（`pair/pair-by-ble-only`）以及调用 `ble_only_start()` 的[自定义产品工程](./ble-only/custom-product.md)可通过重启验证绑定恢复；窗帘和 AI 耳机示例每次启动都会清除本地绑定。

验证解绑时，保持连接并从 App 移除设备。固件在应答前写入解绑标记，随后清除本地记录，断开后恢复未绑定广播。清除失败时，断开后仍会重试。若要沿用绑定，请跳过解绑。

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

使用有效的配网 Token 和已授权的测试设备。传入 Token 时，若省略第四个参数 `product_key`，默认产品 ID 为 `5gkeobhit9sd6odu`。请显式传入与设备授权匹配的产品 ID。Token 格式为 `{region}{token}{secret}`，获取方法见 [OpenAPI 配网教程](./openapi-activate-new.md#方式一获取配网token)。参数顺序为 `token`、`uuid`、`authkey`、`product_key`。

将 `TOKEN`、`DEVICE_UUID`、`AUTH_KEY` 和 `PRODUCT_KEY` 设为对应的值，然后在仓库根目录运行。

```sh
demo="$PWD/build-examples/ble_only_activate"
state_dir="$(mktemp -d)"
(cd "$state_dir" && "$demo" "$TOKEN" "$DEVICE_UUID" "$AUTH_KEY" "$PRODUCT_KEY")
```

程序先访问生产环境完成真实云端激活，再使用返回的凭据运行同一套 BLE 回环。`$state_dir/ble-only-device-state.json` 保存真实的 `localKey` 和 `secKey`，请将文件保留在私有目录。

协议与接入接口见 [Tuya BLE SDK 参考](../reference/tuya-ble.md#单模绑定)。
