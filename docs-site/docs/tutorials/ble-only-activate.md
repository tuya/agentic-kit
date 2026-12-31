---
title: BLE 单点配网
sidebar_label: BLE 单点配网
---

# BLE 单点配网

BLE 单点设备是一种设备侧仅通过 Bluetooth LE（BLE）与手机一对一交互的设备形态，不接入 Wi-Fi，也不直接连接云端。设备负责广播、配对、本地控制和状态上报，手机上的涂鸦 App 负责完成云端激活并保存设备绑定关系；因此设备无需 Wi-Fi 网络配置，也不维持 MQTT 长连接，适用于灯控、窗帘、耳机等近场交互产品。

## 整体流程 {#flow-overview}

```mermaid
sequenceDiagram
    participant App as 涂鸦 App
    participant Device as BLE 单点设备
    participant Cloud as 涂鸦云

    Device-->>App: 广播（未绑定）
    Note over App: 扫描发现设备
    App->>Cloud: 云端激活
    Cloud-->>App: 返回激活凭据
    App->>Device: 连接与 Pairing（携带激活凭据）
    Device->>Device: 校验并保存凭据
    Device-->>App: Pairing 结果

    Note over Device: 重启后恢复绑定
    Device-->>App: 广播（已绑定）
    Note over App: 扫描发现设备
    App->>Device: 重连并握手
    App->>Device: DP / 语音 / 透传（按需）
    Device-->>App: ACK / 查询结果 / 上报

    App->>Device: 解绑
    Device-->>App: 解绑 ACK
    Note over Device: 清除凭据并恢复未绑定广播
```

## 运行示例 {#run-examples}

有 ESP32-S3 开发板时，按 ESP-IDF 真机示例运行；没有硬件时，可直接使用 POSIX 离线回环验证激活与重连流程。

### POSIX 无硬件示例

#### 离线回环示例 {#posix-offline}

源码位于 `examples/posix/pair/ble-only-activate/`。离线模式默认使用产品 `judaytxe` 和模拟激活凭据，在同一进程内模拟 App 和设备两端，依次执行扩展 Pairing 和已绑定重连。运行时无需手机、BLE 硬件或网络。首次配置主机构建时，CMake 可能需要联网下载依赖。

在仓库根目录执行以下命令。构建目标可写成 `ble_only_activate` 或目录名 `ble-only-activate`，生成的可执行文件名均为 `ble_only_activate`。

```sh
git submodule update --init --recursive
cmake -S examples/posix -B build-examples -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build-examples --target ble_only_activate -j 4
(cd build-examples && ./ble_only_activate)
```

不传参数或将首参设为 `-` 即可离线运行。看到 `bound reconnect verified without WiFi` 表示已验证绑定和重连。程序在当前工作目录生成 `ble-only-device-state.json`，每次运行都会重新绑定并覆盖该文件。

### ESP-IDF 真机示例

#### 选择工程 {#panel-validation}

先[对照 BLE 接入路径](../reference/tuya-ble.md#overview)。如果产品 ID 和 DP 与示例不同，按[自定义产品教程](./ble-only/custom-product.md)创建工程。

| 示例 | 工程路径 | 说明 |
| --- | --- | --- |
| 仅激活 | `examples/esp-idf/pair/pair-by-ble-only` | 演示 BLE 单点绑定、凭据保存、重启恢复、重连和解绑；不启用 DP 控制，无需产品 schema |
| [窗帘](./ble-only/curtain.md) | `examples/esp-idf/ble-only/curtain` | 演示 19 个窗帘 DP 的面板控制、查询和状态上报，包含范围、只读和整批校验；示例不含电机驱动 |
| [AI 耳机](./ble-only/ai-earphones.md) | `examples/esp-idf/ble-only/ai-earphones` | 演示 35 个 DP 控制、录音控制 DP 63 和 BLE 音频收发；默认启用板载 ES7210/ES8311 音频，可在 menuconfig 中关闭 `CONFIG_BLE_ONLY_AUDIO` |

#### 配置 {#configuration}

用 USB 连接 ESP32-S3 并启用 ESP-IDF 环境（示例使用 5.5.2）。在仓库根目录运行 `git submodule update --init --recursive`，然后执行[目标工程](#panel-validation)对应的 `cd` 命令。

各工程有独立的 `sdkconfig`。首次配置时运行以下命令。若工程已配置为 ESP32-S3，跳过会重新生成配置的 `set-target`。

```sh
idf.py set-target esp32s3
idf.py menuconfig
```

在 `menuconfig` 中打开对应菜单：

- 仅激活：**BLE-only activation example**
- 窗帘：**Curtain (b9pa4ubn)**
- AI 耳机：**AI earphones (judaytxe)**

按[设备授权](../get-authkey.md)填写并保存。

- **Product identifier**（`CONFIG_BLE_ONLY_PRODUCT_KEY`）仅在激活工程中可改，默认 `judaytxe`。产品工程使用菜单名中的固定 ID。
- **Device UUID**（`CONFIG_BLE_ONLY_DEVICE_UUID`）填写 16 字节的设备 UUID，或由字母和数字组成的 20 字符 UUID。
- **Device Auth Key**（`CONFIG_BLE_ONLY_AUTH_KEY`）填写与该 UUID 配套的 32 字节 Auth Key。

#### 编译与烧录 {#esp-idf-build}

如果目录改名后 ESP-IDF 提示构建目录仍指向旧工程，请在新工程目录中执行 `idf.py fullclean` 后重新编译。此操作会保留 `sdkconfig`。

BLE 单点配网、窗帘和 AI 耳机示例共用启动逻辑。若 NVS 初始化返回 `ESP_ERR_NVS_NO_FREE_PAGES` 或 `ESP_ERR_NVS_NEW_VERSION_FOUND`，固件会擦除整个默认 NVS 分区后重试。该分区内其他命名空间的数据也会被删除。

```sh
idf.py build
idf.py flash monitor
```

后续在已配置的工程目录运行 `idf.py build flash monitor` 即可。

#### 绑定、重连与解绑 {#binding}

启动时，固件先读取 NVS，再初始化蓝牙。请根据串口日志中的绑定状态操作。

- `(unbound)` — 打开手机蓝牙并确保手机联网，在涂鸦 App 中添加 `AKBLE`。看到 `Accepted BLE Activation credentials` 表示凭据已保存。
- `(bound)` — 在 App 中打开已有设备重连。配网成功后可重启开发板，确认绑定已恢复。

验证解绑时，保持连接并从 App 移除设备。固件在应答前写入解绑标记，随后清除本地记录，断开后恢复未绑定广播。清除失败时，断开后仍会重试。若要沿用绑定，请跳过解绑。

## ESP-IDF 常见问题 {#troubleshooting}

| 现象 | 处理方法 |
| --- | --- |
| 找不到设备 | 串口若显示 `Set the product and device identity in menuconfig`，请进入实际烧录的工程目录，运行 `idf.py menuconfig` 填好授权信息后重新编译烧录。若显示 `(bound)`，请在 App 中打开已有设备重连。 |
| 串口被占用 | 在原来的监视器中按 `Ctrl+]` 退出。多个串口时，可用 `idf.py -p PORT flash monitor` 指定开发板端口，将 `PORT` 替换为实际端口名。 |
| 绑定成功但没有 DP 日志 | `pair/pair-by-ble-only` 只演示绑定、重连和解绑。请烧录对应的[产品示例](#panel-validation)。 |
| CMake 提示找不到目标 | `build-examples` 用于 POSIX 主机示例。ESP32-S3 固件需在对应的 ESP-IDF 工程目录中执行 `idf.py build`。 |

协议与接入接口见 [Tuya BLE SDK 参考](../reference/tuya-ble.md#单模绑定)。
