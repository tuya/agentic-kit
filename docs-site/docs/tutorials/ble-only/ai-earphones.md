---
title: AI 耳机
sidebar_label: AI 耳机
---

# AI 耳机

在立创 ESP32-S3 上连接涂鸦 App，验证 35 个 DP 中的开关控制和录音控制，将 ES7210 采集的音频编码为 Opus 帧通过 BLE `0x0091` 发送给 App，并将 App 通过 `0x0093` 下发的 Opus 音频解码后经板载 ES8311 扬声器播放。

## 配置与烧录 {#setup}

在仓库根目录执行：

```sh
git submodule update --init --recursive
cd examples/esp-idf/ble-only/ai-earphones
idf.py set-target esp32s3
idf.py build flash monitor
```

`set-target` 只需首次执行；后续进入工程目录后运行 `idf.py build flash monitor` 即可。多串口时使用 `idf.py -p PORT build flash monitor`。

工程对应 `menuconfig` 菜单 **AI earphones (judaytxe)**。示例已预置演示用 Device UUID 和 Device Auth Key，可直接编译烧录；使用自有设备时再通过 `idf.py menuconfig` 替换授权信息。Product ID 固定为 `judaytxe`。

ESP32-S3 默认启用 `CONFIG_BLE_ONLY_AUDIO`。I2C1（SDA GPIO 1、SCL GPIO 2）共用 ES7210 麦克风 ADC（`0x41`）、ES8311 扬声器 DAC（`0x18`）和 PCA9557 IO 扩展芯片（`0x19`，`IO1` 控制功放使能）。I2S0 的 MCLK、BCLK、WS、DIN、DOUT 分别接 GPIO 38、14、13、12、45。接线不同时，可通过 `idf.py menuconfig` 关闭该选项测试普通 DP。

## 添加设备 {#binding}

烧录并启动串口监视器后，如果日志显示 `(unbound)`，使用涂鸦 App 添加设备：

<div className="app-screenshots">

1. 在涂鸦 App 首页点击 **“添加设备”**。

   ![在涂鸦 App 中点击“添加设备”](../../images/ble_only_add_device.jpg)

2. 选择 **“JX116B”** 设备图标，设备开始激活。

   ![选择“JX116B”设备图标](../../images/ble_only_earphone_select.jpg)

3. 设备显示激活成功，点击 **“完成”** 后自动进入设备控制面板。

   ![JX116B 激活成功](../../images/ble_only_earphone_success.jpg)

</div>

串口出现 `Accepted BLE Activation credentials` 表示凭据已保存。重启开发板，看到 `(bound)` 后在 App 中打开已有设备重连，设备会恢复绑定和已保存的 DP 快照。

需要重新配网时，在 App 中移除设备；设备清除本地凭据并恢复未绑定广播。

## 在 App 中录音与播放 {#record}

1. 查看启动日志中的 `ES7210 ready` 与 `ES8311 ready`，切换布尔型 DP 7，确认面板和串口状态一致；调节数值型 DP 5（`0–100`）可改变扬声器播放音量。若音频编解码芯片初始化失败，普通 DP 仍可使用。
2. 在「收音设置」中选择蓝牙设备，打开「AI 笔记」并开始实时录音，串口应出现 `Voice turn start`、`record_control response` 和序号递增的 `Voice TX 0x0091`；在面对面翻译或语音助手播报等场景下，App 通过 `0x0093` 下发音频时串口会出现 `Voice playback start` 和 `Voice RX 0x0093`，并由板载扬声器播放。收发日志均每 50 帧打印一次。
3. 暂停后恢复，确认帧序号接续。结束录音后在 App 中回听，确认声音来自设备麦克风。取消通知、断开连接或解绑都会停止采集并使待播数据失效。

## 核对 DP 63 和音频帧 {#record-control}

DP 63 控制录音，`0x0094` 可独立触发 Hey Tuya 录音控制。`0x0091` 上传麦克风音频，`0x0093` 接收播放音频。停止录音只结束采集，下行播放有独立的队列和结束条件。

三字符开始命令依次表示命令、录音档位和用途。第二位 `0` 为 32 kbps，`1` 为 16 kbps，`2` 请求立体声，单麦示例返回失败。第三位接受 `0`、`1`、`3`、`4`。下表用 `1` 演示录音。手机与耳机翻译使用 `3`（如 `013`），通话翻译使用 `4`（如 `014`）。双耳类型 `2` 在写入校验时被拒绝。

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

## 下行音频与播放队列 {#playback}

`voice_data` 收到的是借用的 Opus 数据。示例将每个 `0x0093` 包复制到队列，播放任务解码为 16 kHz 单声道 PCM 并送给 ES8311。下表的 `format` 来自 `Flag` 低 4 位，与 DP 63 的录音档位分别编码。

| `format` | 20 ms 定码率 Opus 帧 | 160 字节载荷的拆分 |
| --- | --- | --- |
| `0` | 默认打包格式，推断帧长 | 优先尝试 4 × 40，再尝试 2 × 80 |
| `1` | 32 kbps，80 字节 | 2 × 80 |
| `2` | 16 kbps，40 字节 | 4 × 40 |

`microphone.c` 中的 `opus_chunk_len()` 对格式 0 比较候选帧首字节的高 6 位。长度大于 40 且能被 40 整除时，若两种间隔均无法确认，则按 40 字节拆分。其余长度整包交给解码器。排查 `Opus decode failed` 时，先核对首包日志里的 `fmt`、`len` 和 `chunk`。

- **接收**。示例最多缓存 24 包，每包 1–480 字节。队列满时，若队首属于旧会话，尝试回收一个槽位再入队。仍然失败时记录 `Playback queue full` 并拒绝该包。[协议应答](../../reference/tuya-ble.md#voice)中的成功表示已入队，不能据此确认扬声器已播放。
- **结束**。连续 250 ms 未取到下一包时，播放任务关闭功放并静音。取消通知、断连或解绑使旧队列项失效。录音命令和音频均不写入 NVS。

## AI 耳机 DP 表 {#dps}

示例将左耳、右耳和充电盒的只读电量（DP 2、3、4）初始化为 100%，将蓝牙状态（DP 33）初始化为 `connected`。这些值用于演示，未读取硬件状态。DP 63 由录音控制逻辑单独处理。其余可写 DP 由本地注册表校验并保存当前值。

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

无需开发板即可运行 [BLE 主机协议测试](../../reference/tuya-ble.md#verification)，验证录音控制和语音下行回调。
