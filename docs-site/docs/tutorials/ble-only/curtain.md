---
title: 窗帘 (b9pa4ubn)
sidebar_label: 窗帘
---

# 窗帘 (`b9pa4ubn`)

用涂鸦 App 测试窗帘的开合、目标位置和状态查询。示例支持 19 个 DP，串口会打印已接受的控制命令。实际驱动窗帘需要接入电机和传感器。

## 配置与烧录 {#setup}

本工程包含[纯 BLE 激活](../ble-only-activate.md)流程，可直接烧录。启用 ESP-IDF 5.5.2 环境后，首次配置时从仓库根目录运行以下命令。

```sh
git submodule update --init --recursive
cd examples/esp-idf/ble-only/curtain
idf.py set-target esp32s3
idf.py menuconfig
```

在 **Curtain (b9pa4ubn)** 中填写与固定产品 ID `b9pa4ubn` 匹配的 [Device UUID 和 Device Auth Key](../../get-authkey.md)。保存后退出。各工程使用独立的 `sdkconfig`。再次执行 `set-target` 会重新生成配置。后续在本工程目录直接运行 `idf.py build flash monitor` 即可。

```sh
idf.py build
idf.py flash monitor
```

串口显示 `(unbound)` 时，打开手机蓝牙并确保手机联网，在涂鸦 App 中扫描并添加 `AKBLE`。如果串口显示 `Started BLE-only activation example (bound)`，请直接重连。复用绑定时，请保持产品 ID、Device UUID 和 Auth Key 一致，并保留 NVS。遇到串口占用或扫描不到设备时，参见[常见问题](../ble-only-activate.md#troubleshooting)。

## 验证面板控制 {#panel}

1. 首次绑定后，查询 DP 1 和 DP 109，初始值均为 `stop`。
2. 下发打开命令，将 DP 2 设为 75%，检查串口中的 `Target position 75%`。查询 DP 1 和 DP 2，确认面板通过 `0x8006` 收到当前值。
3. 重启后重连，查询保存的目标位置。固件恢复与 schema 匹配的非 RAW 快照。只读、越界或类型不匹配的写入会导致整批被拒绝。

默认 INFO 级别下，串口过滤 `ble_only: DP` 可看到 `DP write accepted id=2 type=VALUE len=4 value=75`。查询目标位置时，`DP query reply queued id=2` 表示应答已入队。首次测量前查询实际位置会显示 `DP query skipped id=3 (no measurement)`。整批写入被拒绝时，查看 `DP write batch rejected` 后的错误码和原因。

## 窗帘 DP 表 {#dps}

产品 schema 为 `000002c84v`。SDK 校验其中 18 个 DP，BLE 适配层单独处理只读的 DP 12，保留其位图类型。

| DP | 权限 | 取值 |
| --- | --- | --- |
| 1 | 读写 | `open`, `stop`, `close`, `continue` |
| 2 | 读写 | 目标位置，0–100 |
| 3 | 只读 | 实际位置，0–100 |
| 7 | 只读 | `opening`, `closing`, `finish` |
| 10, 111 | 只读 | 0–120000 |
| 12 | 只读 | 故障位图，0–7 |
| 101, 105, 106, 108, 112 | 读写 | 布尔值 |
| 102 | 读写 | RAW 字节 |
| 103 | 读写 | `left`, `right` |
| 104 | 读写 | `none`, `start`, `end`, `continue` |
| 107 | 读写 | 0–1440 |
| 109 | 读写 | `left`, `stop`, `right` |
| 110 | 只读 | `full`, `medial`, `poor` |
| 120 | 读写 | 0–600 |

## 接入硬件反馈 {#hardware}

在 `main/main.c` 的 `on_dp_write()` 中，将校验通过的命令交给电机驱动。在 NimBLE 所在线程的 `process_ble()` 中读取硬件队列，调用 `ble_only_reports_set_status(&s_reports, s_persistence.client, id, value)` 更新并上报测量值。设备收到实际位置前，查询结果会省略 DP 3。写入目标位置 DP 2 不会改变 DP 3。

DP 12 用一个字节传输三位故障值。例如，故障值 5 编码为 `0C 05 00 01 05`，值 8 会被拒绝。详见 [BLE 状态上报](../../reference/tuya-ble.md#reporting)。

## 主机协议测试 {#host-tests}

在仓库根目录运行以下命令，在主机上验证 BLE 协议和示例逻辑。测试无需开发板。

```sh
git submodule update --init --recursive
cmake -S . -B build -DAGENTIC_KIT_BUILD_TESTS=ON -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build --target tuya_ble_test -j 4
ctest --test-dir build -R '^tuya_ble_test$' --output-on-failure --no-tests=error
```
