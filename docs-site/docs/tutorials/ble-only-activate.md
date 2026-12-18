---
title: 纯 BLE 激活
sidebar_label: 纯 BLE 激活
---

# 纯 BLE 激活

ESP-IDF 示例 `examples/esp-idf/pair/ble-only-activate/` 使用 NimBLE 在真机上演示单模绑定。涂鸦 App 与云端完成激活，并通过扩展 Pairing（`0x0001`）把激活凭据交给设备。固件只启用 BLE 传输。

## ESP-IDF 产品与设备配置 {#configuration}

准备通过 USB 连接的 ESP32-S3 开发板，并在终端中启用 ESP-IDF 环境。示例已用 ESP-IDF 5.5.2 编译验证。

本教程以涂鸦平台上的 BLE 单模产品「蓝牙」为例，产品 ID 为 `judaytxe`。ESP-IDF 和 POSIX 示例共用 `examples/common/ble-only-activate/ble_only_product.h` 中的产品 schema，通过 `iot_client_init_local()` 建立离线 DP 状态。可用布尔型 DP 7 验证写入、查询和面板上报。设备 UUID 和 Auth Key 的获取方法见 [获取设备授权](../get-authkey.md)。

从仓库根目录初始化子模块并选择目标芯片，再进入配置菜单。

```sh
git submodule update --init --recursive
cd examples/esp-idf/pair/ble-only-activate
idf.py set-target esp32s3
idf.py menuconfig
```

在 `menuconfig` 中打开 **BLE-only activation example**，填写三项并保存。

- **Product identifier**（`CONFIG_BLE_ONLY_PRODUCT_KEY`）默认为 `judaytxe`。使用该产品 schema 时，保留此产品标识。
- **Device UUID**（`CONFIG_BLE_ONLY_DEVICE_UUID`）填写 16 字节的设备 UUID，或由字母和数字组成的 20 字符 UUID。
- **Device Auth Key**（`CONFIG_BLE_ONLY_AUTH_KEY`）填写与该 UUID 配套的 32 字节 Auth Key。

## ESP-IDF 编译与烧录 {#esp-idf-build}

```sh
idf.py build
idf.py flash monitor
```

有多个串口时，在 `flash` 前加 `-p <端口>` 选择开发板。首次启动时，串口日志显示 `Started BLE-only activation example (unbound)`，固件使用 `AKBLE` 作为 BLE 广播名称。

## ESP-IDF 绑定与本地控制 {#binding}

1. 在涂鸦 App 中扫描并添加设备。设备保存凭据和固件 schema 标识后记录 `Accepted BLE Activation credentials`。App 收到 Pairing 应答后完成绑定。
2. 在 App 面板切换布尔型 DP 7。固件按 schema 校验并提交，随后调用 `tuya_ble_dp_report_to()`，传入 `TUYA_BLE_DP_REPORT_PANEL_ONLY`，仅向 App 面板上报状态。可以从 SDK 日志核对 `[DP] write ACK: ret=0`。写入只读 DP、枚举越界或 TLV 类型与 schema 不符都会拒绝整批。
3. 重启设备。串口日志 `Started BLE-only activation example (bound)` 表示固件已从 NVS 恢复绑定。用 App 重新连接并查询 DP 7，核对已保存的开关状态。旧版示例只保存过凭据，升级后第一次启动使用 schema 默认值。
4. 在已连接的 App 中解绑或重置设备。固件先保存解绑标记，再发送 ACK。日志显示 `Unbound and cleared local DP state`。断开后恢复未绑定广播，下次重启显示 `(unbound)`。重启遇到解绑标记会继续清理。

Pairing 应答发送失败时，设备允许用同一份凭据重新发起 Pairing。已经持久化的绑定在重启后会恢复为已绑定，App 侧应以实际重连结果确认状态。DP 写入的 ACK 确认本地提交，NVS 快照由后续应用处理保存。固件 schema 变化时，示例保留绑定并按新 schema 初始化 DP 默认值。

DP 快照写入或解绑标记擦除失败后，设备约 1 秒后重试，BLE 已断开时也会继续。重启恢复最后一次成功写入 NVS 的 DP 快照。

两个示例共用应用层的 DP 查询与上报逻辑。收到查询（`0x0003`）后，应用从离线 DP 状态检查指定 DPID。列表为空时选择所有已有且可编码的值。查询通过后先返回 ACK，再通过 `0x8006` 向面板回复。写入（`0x0027`）成功后也通过 `0x8006` 上报，帧中的查询回复标志为 0。较大的结果分批发送，BLE 发送队列满时在后续处理轮次重试，连接切换后清除上一轮会话的待发上报。App 重连后可重新查询当前值。

如果串口提示设置设备身份，补齐 `menuconfig` 的三项配置，再编译烧录。如果 App 找得到设备但绑定失败，检查产品是否支持单模绑定，以及产品标识、UUID 和 Auth Key 是否对应同一设备授权。

## 「蓝牙」产品面板联调 {#panel-validation}

产品 `judaytxe` 的 App 面板可用于联调 DP 控制和音频传输。面板上的「AI 翻译」提供对话翻译和同声传译，「AI 笔记」提供实时录音、实时转写、同声传译和电话/在线会议。「收音设置」显示当前使用的输入源。

- **DP 控制**。用当前 ESP-IDF 示例测试布尔型 DP 7 的写入、查询和面板上报。确认开关操作收到成功 ACK，再检查面板收到的状态。
- **BLE 音频上行**。在 `judaytxe` 的一次真机录音中，App 通过 `0x0027` 写入字符串 DP 63（`record_control`）。日志中，设备收到 `011` 或 `211` 后启动音频采集，收到 `1` 后结束该轮录音。设备通过 `0x8006` 上报 DP 63 控制结果，并在录音期间通过 `0x0091` 上行 Opus 帧。

复现这条录音链路时，使用能处理 DP 63 并提供音频源的固件，将已编码的 Opus 帧交给 `tuya_ble_send_voice_frame()`。先核对设备的 DP 63 写入、`Voice turn start` 和持续的 `0x0091` 上行，再在 App 中回听录音确认结果。SDK 的 `tuya_ble_test` 覆盖音频上行帧和 Hey Tuya 控制命令 `0x0094`。配置好主机构建后，在仓库根目录执行以下命令。

```sh
cmake --build build --target tuya_ble_test -j 4
ctest --test-dir build -R '^tuya_ble_test$' --output-on-failure
```

## POSIX 离线回环示例 {#posix-offline}

源码位于 `examples/posix/pair/ble-only-activate/`。离线模式默认使用产品 `judaytxe` 和模拟激活凭据，在同一进程内模拟 App 和设备两端，依次执行扩展 Pairing、已绑定重连和 DP 7 写入确认。运行时无需手机、BLE 硬件或网络。

构建和运行命令在仓库根目录执行。

```sh
git submodule update --init --recursive
cmake -S examples/posix -B build-examples -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build-examples --target ble_only_activate -j 4
(cd build-examples && ./ble_only_activate)
```

不传参数或将首参设为 `-` 都会进入离线模式。看到 `DP write dp7=true committed and ACKed (0x0027, KEY_15)`，表示设备已在本地提交 DP 7 的写入，模拟 App 已收到 ACK。后续日志包含 `DP write panel report verified` 和 `DP query ACK and panel response verified`，表示已验证 DP 7 的写入上报和查询回复。示例也验证枚举越界、写入只读 DP 和 TLV 类型不匹配的批次被拒绝。当前工作目录会生成保存凭据的 `ble-only-device-state.json`。再次运行会重新执行绑定并覆盖该文件。

## POSIX 云端激活 {#posix-cloud}

使用有效的配网 Token 和已授权的测试设备。传入 Token 时，若省略第四个参数 `product_key`，默认产品 ID 为 `5gkeobhit9sd6odu`。使用本教程的产品时，请显式传入 `judaytxe`。Token 格式为 `{region}{token}{secret}`，获取方法见 [OpenAPI 配网教程](./openapi-activate.md#token-格式)。参数顺序为 `token`、`uuid`、`authkey`、`product_key`。

将 `TOKEN`、`DEVICE_UUID`、`AUTH_KEY` 和 `PRODUCT_KEY` 设为对应的值，然后在仓库根目录运行。

```sh
demo="$PWD/build-examples/ble_only_activate"
state_dir="$(mktemp -d)"
(cd "$state_dir" && "$demo" "$TOKEN" "$DEVICE_UUID" "$AUTH_KEY" "$PRODUCT_KEY")
```

程序先访问生产环境完成真实云端激活，再使用返回的凭据运行同一套 BLE 回环。`$state_dir/ble-only-device-state.json` 保存真实的 `localKey` 和 `secKey`，请将文件保留在私有目录。

协议与接入接口见 [Tuya BLE SDK 参考](../reference/tuya-ble.md#单模绑定)。
