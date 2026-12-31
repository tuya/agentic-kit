---
title: 智能窗帘
sidebar_label: 智能窗帘
---

# 智能窗帘

用涂鸦 App 测试窗帘的开合、目标位置和状态查询。示例支持 19 个 DP，串口会打印已接受的控制命令。实际驱动窗帘需要接入电机和传感器。

## 配置与烧录 {#setup}

在仓库根目录执行：

```sh
git submodule update --init --recursive
cd examples/esp-idf/ble-only/curtain
idf.py set-target esp32s3
idf.py build flash monitor
```

`set-target` 只需首次执行；后续进入工程目录后运行 `idf.py build flash monitor` 即可。多串口时使用 `idf.py -p PORT build flash monitor`。

工程对应 `menuconfig` 菜单 **Curtain (b9pa4ubn)**。示例已预置演示用 Device UUID 和 Device Auth Key，可直接编译烧录；使用自有设备时再通过 `idf.py menuconfig` 替换授权信息。Product ID 固定为 `b9pa4ubn`。

## 添加设备 {#binding}

烧录并启动串口监视器后，如果日志显示 `(unbound)`，使用涂鸦 App 添加设备：

<div className="app-screenshots">

1. 在涂鸦 App 首页点击 **“添加设备”**。

   ![在涂鸦 App 中点击“添加设备”](../../images/ble_only_add_device.jpg)

2. 选择 **“智能窗帘”** 设备图标，设备开始激活。

   ![选择“智能窗帘”设备图标](../../images/ble_only_curtain_select.jpg)

3. 设备显示激活成功，点击 **“完成”** 后自动进入设备控制面板。

   ![智能窗帘激活成功](../../images/ble_only_curtain_success.jpg)

</div>

串口出现 `Accepted BLE Activation credentials` 表示凭据已保存。重启开发板，看到 `(bound)` 后在 App 中打开已有设备重连，设备会恢复绑定和已保存的 DP 快照。

需要重新配网时，在 App 中移除设备；设备清除本地凭据并恢复未绑定广播。

## 验证面板控制 {#panel}

1. 首次绑定后，查询 DP 1 和 DP 109，初始值均为 `stop`。
2. 下发打开命令，将 DP 2 设为 75%，检查串口中的 `Target position 75%`。查询 DP 1 和 DP 2，确认面板通过 `0x8006` 收到当前值。
3. 等待设备保存目标位置后重启开发板，在 App 中重连并查询 DP 2，确认目标位置已恢复。只读、越界或类型不匹配的写入会导致整批被拒绝。

默认 INFO 级别下，串口过滤 `ble_only: DP` 可看到 `DP write accepted id=2 type=VALUE len=4 value=75`。查询目标位置时，`DP query reply queued id=2` 表示应答已入队。首次测量前查询实际位置会显示 `DP query skipped id=3 (no measurement)`。整批写入被拒绝时，查看 `DP write batch rejected` 后的错误码和原因。

## 窗帘 DP 表 {#dps}

产品 schema 为 `000002c84v`。SDK 校验全部 19 个 DP，包括只读的三位故障位图 DP 12。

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

无需开发板即可运行 [BLE 主机协议测试](../../reference/tuya-ble.md#verification)，验证窗帘面板读写和状态上报。
