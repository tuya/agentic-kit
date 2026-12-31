---
title: BLE 单点基础示例
sidebar_label: BLE 单点基础示例
---

# BLE 单点基础示例

该示例基于 ESP-IDF + NimBLE，演示 BLE 单点设备的完整基础链路：Activation、绑定持久化与重启恢复、8 个 DP 的下发/查询/上报，以及设备与 App 双向数据透传回显。示例不包含音频、电机或其他硬件驱动。

## 配置与烧录 {#setup}

在仓库根目录执行：

```sh
git submodule update --init --recursive
cd examples/esp-idf/pair/pair-by-ble-only
idf.py set-target esp32s3
idf.py build flash monitor
```

`set-target` 只需首次执行；后续进入工程目录后运行 `idf.py build flash monitor` 即可。多串口时使用 `idf.py -p PORT build flash monitor`。

工程对应 `menuconfig` 菜单 **BLE-only (9ss6zuxt)**，默认 Product ID 为 `9ss6zuxt`。示例已预置演示用 Device UUID 和 Device Auth Key，可直接编译烧录；使用自有设备时再通过 `idf.py menuconfig` 替换 Product ID、Device UUID 和 Device Auth Key。若 NVS 初始化返回 `ESP_ERR_NVS_NO_FREE_PAGES` 或 `ESP_ERR_NVS_NEW_VERSION_FOUND`，固件会擦除整个默认 NVS 分区后重试。

## 添加设备 {#binding}

烧录并启动串口监视器后，如果日志显示 `(unbound)`，使用涂鸦 App 添加设备：

<div className="app-screenshots">

1. 在涂鸦 App 首页点击 **“添加设备”**。

   ![在涂鸦 App 中点击“添加设备”](../../images/ble_only_add_device.jpg)

2. 选择 **BLE-only-DEBUG** 设备图标，设备开始激活。

   ![选择 BLE-only-DEBUG 设备图标](../../images/ble_only_basic_select.jpg)

3. 设备显示激活成功，点击 **“完成”** 后自动进入设备控制面板。

   ![BLE-only-DEBUG 激活成功](../../images/ble_only_basic_success.jpg)

</div>

串口出现 `Accepted BLE Activation credentials` 表示凭据已保存。重启开发板，看到 `(bound)` 后在 App 中打开已有设备重连；设备会恢复绑定和非 RAW DP 快照。

需要重新配网时，在 App 中移除设备；设备清除本地凭据并恢复未绑定广播。解绑失败时，断开后仍会重试。

## 验证面板控制 {#panel}

示例使用以下 8 个 DP。写入或查询时可在串口日志中过滤 `ble_only` 查看结果。

| DP | Code | 权限 | 类型 | 范围 / 取值 | 初始 / 演示值 |
| --- | --- | --- | --- | --- | --- |
| 1 | `switch` | 读写 | `bool` | `true`、`false` | `true` |
| 2 | `battery_percentage` | 只读 | `value` | 0–100 | `100`（演示测量值） |
| 3 | `volume_set` | 读写 | `value` | 0–100 | `50` |
| 5 | `charge_status` | 只读 | `enum` | `none`、`charging`、`charge_done` | `none`（演示测量值） |
| 101 | `audio_control` | 读写 | `string` | 最长 255 字节 | 空字符串 |
| 105 | `basic_private` | 读写 | `bool` | `true`、`false` | `false` |
| 116 | `ptz_stop` | 读写 | `bool` | `true`、`false` | `false` |
| 119 | `ptz_control` | 读写 | `enum` | `0`、`2`、`4`、`6` | `0` |

可先切换 DP 1，修改 DP 3 音量，写入 DP 101 字符串，再查询面板确认状态；对只读 DP 2 或 DP 5 发起写入时，整批会被拒绝。

## 数据透传回显 {#passthrough}

完成 Pairing 后，订阅设备通知，通过 `0x001D`（Tuya 数据透传）或 `0x0023`（通用数据透传）发送 1–258 字节，设备会在对应命令上按原顺序回显相同字节，包括全零数据，不涉及 DP 写入。可用 `00 BA 01 FF` 验证。

传输忙时示例缓存 4 个数据包，队列满后丢弃新包；断连或关闭通知会清除待回显数据。串口日志中过滤 `ble_only` 可查看透传记录。
