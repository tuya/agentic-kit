---
title: AI 耳机 (judaytxe)
sidebar_label: AI 耳机
---

# AI 耳机 (`judaytxe`)

在立创 ESP32-S3 上连接涂鸦 App，验证 35 个 DP 中的开关控制和录音控制，再将 ES7210 采集的音频编码为 Opus 帧，通过 BLE 发送给 App。

## 配置与烧录 {#setup}

本工程包含[纯 BLE 激活](../ble-only-activate.md)流程，可直接烧录。启用 ESP-IDF 5.5.2 环境后，首次配置时从仓库根目录运行以下命令。

```sh
git submodule update --init --recursive
cd examples/esp-idf/ble-only/ai-earphones
idf.py set-target esp32s3
idf.py menuconfig
```

在 **AI earphones (judaytxe)** 中填写与固定产品 ID `judaytxe` 匹配的 [Device UUID 和 Device Auth Key](../../get-authkey.md)。保存后退出。各工程使用独立的 `sdkconfig`。再次执行 `set-target` 会重新生成配置。后续在本工程目录直接运行 `idf.py build flash monitor` 即可。

ESP32-S3 默认启用 `CONFIG_BLE_ONLY_AUDIO`。ES7210 的 I2C1 地址为 `0x41`，SDA 和 SCL 分别接 GPIO 1、2。I2S0 的 MCLK、BCLK、WS、DIN 分别接 GPIO 38、14、13、12。接线不同时，可关闭该选项测试普通 DP。

```sh
idf.py build
idf.py flash monitor
```

串口显示 `(unbound)` 时，打开手机蓝牙并确保手机联网，在涂鸦 App 中扫描并添加 `AKBLE`。如果串口显示 `Started BLE-only activation example (bound)`，请直接重连。复用绑定时，请保持产品 ID、Device UUID 和 Auth Key 一致，并保留 NVS。遇到串口占用或扫描不到设备时，参见[常见问题](../ble-only-activate.md#troubleshooting)。

## 在 App 中录音 {#record}

1. 查看启动日志中的 `ES7210 ready`，切换布尔型 DP 7，确认面板和串口状态一致。若麦克风初始化失败，普通 DP 仍可使用。
2. 在「收音设置」中选择蓝牙设备，打开「AI 笔记」并开始实时录音。串口应出现 `Voice turn start`、`record_control response` 和序号递增的 `Voice TX 0x0091`。发送日志从序号 0 开始，每 50 帧打印一次。
3. 暂停后恢复，确认帧序号接续。结束录音后在 App 中回听，确认声音来自设备麦克风。取消通知、断开连接或解绑都会停止采集。

## 核对 DP 63 和音频帧 {#record-control}

在默认 INFO 级别下，串口过滤 `ble_only: DP` 可查看写入、查询和上报。App 发送单字符停止命令时会出现 `DP write accepted id=63 type=STRING len=1 value="3"`。随后查看 `DP report queued id=63` 中的录音结果。`queued` 表示上报已进入 BLE 发送队列，实际接收情况需在 App 中确认。

App 通过 `0x0027` 写入字符串 DP 63（`record_control`）。写入 ACK 确认命令已接收。开始和恢复录音时，设备在首帧编码成功后才通过 `0x8006` 上报成功结果。结果末位为 `1` 表示失败，例如麦克风不可用或请求了立体声。

| 操作 | App 写入 | 成功上报 | 音频帧 |
| --- | --- | --- | --- |
| 开始，16 kbps | `011` | `0110` | 40 字节 |
| 开始，32 kbps | `001` | `0010` | 80 字节 |
| 暂停 | `1` | `1000` | 停止采集 |
| 恢复 | `211` | `2110` | 沿用暂停前的设置 |
| 结束 | `3` | `3000` | 停止采集，丢弃尚未发送的帧 |
| 心跳 | `4` | `4000` | 保持当前状态 |

在 App 中结束录音并保持蓝牙连接。串口应出现 `record_control response: 3000`，之后不再出现新的 `Voice TX 0x0091` 日志。直接结束录音时会打印 `Voice turn end`，若先暂停，这条日志会在暂停时打印。已开始分片传输的包会完成发送。此时发送 `211` 会返回 `2111`，只有重新开始录音才会开麦，帧序号从 0 开始。

设备将 16 kHz、16 位单声道音频编码为 20 ms Opus 帧，用 `0x0091` 上行。录音命令和音频不会写入 NVS。示例还支持 [Hey Tuya 语音控制](../../reference/tuya-ble.md#voice)（`0x0094`）。

## AI 耳机 DP 表 {#dps}

DP 2、3、4 为只读，设备取得测量值后才会在查询中返回。DP 63 由录音控制逻辑单独处理。其余可写 DP 由本地注册表校验并保存当前值。

| DP | 权限 | 取值 |
| --- | --- | --- |
| 1 | 读写 | `interrupt`, `drop`, `off` |
| 2, 3, 4 | 只读 | 0–100 |
| 5, 11, 45 | 读写 | 0–100 |
| 6 | 读写 | `last`, `next` |
| 7, 12, 25, 42, 44, 46 | 读写 | 布尔值 |
| 8 | 读写 | `noise_cancellation`, `transparency`, `off` |
| 9 | 读写 | `commuting`, `indoor`, `outdoor`, `noise_set` |
| 10 | 读写 | `transparency`, `vocal`, `trn_set` |
| 17 | 读写 | `mode_1` 至 `mode_8` |
| 18, 43, 65, 66, 86, 101 | 读写 | RAW 字节 |
| 19, 20, 21, 22, 23, 24 | 读写 | `down`, `up`, `next`, `previous`, `play`, `ambient_sound`, `voice_assistant` |
| 30 | 读写 | `mode_1`, `mode_2` |
| 31 | 读写 | 0–720 |
| 33 | 读写 | `disconnect`, `connecting`, `connected` |
| 62 | 读写 | `start`, `end` |
| 63 | 读写 | 录音控制字符串，见[命令表](#record-control) |

## 主机协议测试 {#host-tests}

在仓库根目录运行以下命令，在主机上验证 BLE 协议和示例逻辑。测试无需开发板。

```sh
git submodule update --init --recursive
cmake -S . -B build -DAGENTIC_KIT_BUILD_TESTS=ON -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build --target tuya_ble_test -j 4
ctest --test-dir build -R '^tuya_ble_test$' --output-on-failure --no-tests=error
```
