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

### POSIX 无硬件示例 {#posix-offline}

源码位于 `examples/posix/pair/ble-only-activate/`。离线模式默认使用产品 `judaytxe` 和模拟激活凭据，在同一进程内模拟 App 和设备两端，依次执行扩展 Pairing 和已绑定重连。运行时无需手机、BLE 硬件或网络。首次配置主机构建时，CMake 可能需要联网下载依赖。

在仓库根目录执行以下命令。构建目标可写成 `ble_only_activate` 或目录名 `ble-only-activate`，生成的可执行文件名均为 `ble_only_activate`。

```sh
git submodule update --init --recursive
cmake -S examples/posix -B build-examples -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build-examples --target ble_only_activate -j 4
(cd build-examples && ./ble_only_activate)
```

不传参数或将首参设为 `-` 即可离线运行。看到 `bound reconnect verified without WiFi` 表示已验证绑定和重连。程序在当前工作目录生成 `ble-only-device-state.json`，每次运行都会重新绑定并覆盖该文件。

### ESP-IDF 真机示例 {#panel-validation}

| 示例 | 工程路径 | 说明 |
| --- | --- | --- |
| BLE 单点基础示例（`9ss6zuxt`） | `examples/esp-idf/pair/pair-by-ble-only` | 演示 BLE 单点绑定持久化、8 个 DP 的面板控制与查询，以及 `0x001D`/`0x0023` 数据透传回显 |
| [智能窗帘](./ble-only/curtain.md) | `examples/esp-idf/ble-only/curtain` | 演示 19 个窗帘 DP 的面板控制、查询和状态上报，包含范围、只读和整批校验；示例不含电机驱动 |
| [AI 耳机](./ble-only/ai-earphones.md) | `examples/esp-idf/ble-only/ai-earphones` | 演示 35 个 DP 控制、录音控制 DP 63 和 BLE 音频收发；默认启用板载 ES7210/ES8311 音频，可在 menuconfig 中关闭 `CONFIG_BLE_ONLY_AUDIO` |

## 接入自定义产品 {#custom-device}

参考[接入自定义产品](./ble-only/custom-product.md)，从示例工程创建自己的 BLE 单点产品，接入 DP 控制、状态反馈、绑定持久化和 schema。

协议与接入接口见 [Tuya BLE SDK 参考](../reference/tuya-ble.md#单模绑定)。
