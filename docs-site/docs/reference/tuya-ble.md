---
title: Tuya BLE 配网与本地控制
sidebar_label: Tuya BLE
---

# Tuya BLE 配网与本地控制

## 职责 {#overview}

| 接入路径 | 设备 WiFi / MQTT | 谁完成云端激活 | 固件 schema | BLE 本地 DP |
| --- | --- | --- | --- | --- |
| [BLE 辅助 WiFi 配网](../tutorials/pair-by-ble.md) | 需要 / 需要 | 设备使用 App 提供的 Token | 按产品需要 | 应用另行接入已绑定控制 |
| [BLE 单点配网示例](../tutorials/ble-only-activate.md) | 无需 / 无需 | App | 固件预置（也可省略） | 写入、查询、上报与透传回显 |
| [BLE 单点产品](../tutorials/ble-only/custom-product.md) | 无需 / 无需 | App | 固件预置 | 通过写入、查询和上报接入 |

`modules/tuya-ble`（CMake 目标 `tuya_ble`）提供两种设备到 App 的 BLE 模式：
未激活设备通过 Pairing 接收 WiFi 凭据；已激活设备使用保存的激活凭据进行本地 DP 控制。
两种模式复用广播、加密帧和 Trsmitr 分段传输，由初始化配置选择。
单模（无 WiFi）设备还可在未绑定会话内接收激活凭据直接绑定，见
[单模绑定](#单模绑定)。

BLE 不持有产品 schema 或 DP state，也不创建线程。所有接收、发送就绪、定时 tick、
DP 回调和上报都运行在 port 的 BLE 所属上下文。应用负责把本地控制接入已有 IoT DP
状态与硬件业务；LAN、MQTT 和 BLE 可以分别连接与上报。

协议参考 [TuyaOpen 固定版本](https://github.com/tuya/TuyaOpen/tree/68f76c966ef6154c319ce122506d4e0934b2979b/src/tuya_cloud_service/ble)。
WiFi 配网接入步骤见 [BLE 配网教程](../tutorials/pair-by-ble.md)。

## 配置与模式 {#configuration}

配置字符串以 NUL 结尾，在 BLE state 生命周期内保持有效。`product_key` 为 8 至 16 字节，未绑定时按实际长度广播，绑定后以 16 字节加密块广播。`auth_key` 为 32 字节，`uuid` 为 16 字节或 20 个字母数字字符。

公共头 `tuya_ble_prov.h` 的 `tuya_ble_prov_cfg_ext_t` 继续保留已有配网配置，增加：

- `local_key`、`secret_key`：同一设备激活后保存的凭据，均为恰好 16 字节、NUL
  结尾的字符串。两者同时为空时保持配网；两者同时提供时开启已绑定控制；缺少一个
  或长度不符会使初始化失败。字符串由调用方持有，必须覆盖 BLE state 生命周期。
- `dp_write(tlv, len, dp_ctx)`：收到校验通过的 DP TLV 批次。
- `dp_query(ids, count, dp_ctx)`：收到校验通过的 DPID 列表；空列表表示查询全部。
- `dp_ctx`：两个 DP 回调共用的应用上下文。
- `activation_info(info, activation_ctx)`：
  单模设备通过扩展 Pairing 绑定时的凭据持久化回调，见[单模绑定](#单模绑定)。
- `unbound(unbound_ctx)`：注册后启用 App 解绑及设备重置请求。成功 ACK 排空后回调，应用清理持久化凭据。
- `bt_info(info, bt_info_ctx)`：提供 `0x0060` 需要的经典蓝牙 MAC、状态和名称。无回调或回调返回失败时，SDK 返回失败状态。
- `dev_capability`：`0x0000` 设备信息应答中的 3 字节设备能力位（`TUYA_BLE_DEV_CAP_*`）。为 `0` 时沿用历史默认位 `TUYA_BLE_DEV_CAP_LEGACY`（bit 8）。仅在端口实际实现对应行为时才显式开启：`TUYA_BLE_DEV_CAP_TRANSPORT_DP`（bit 19）会让 App 在扩展 Pairing 中通过 `AppFlag` bit 0 协商透明 DP 通道（结果记录在 `state.app_dp_transport`），`TUYA_BLE_DEV_CAP_BLE_MESH_CTRL`（bit 21）会让 App 附带 `nodeId` / `bleNetKey`。
- `voice_control(opcode, version, type, voice_ctx)` 与 `voice_ctx`：接收 `0x0094` Hey Tuya 语音控制命令，见[Hey Tuya 语音控制与双向音频](#voice)。
- `voice_data(sn, format, audio, len, voice_data_ctx)` 与 `voice_data_ctx`：接收 `0x0093` App 下行 AI 音频帧，见[Hey Tuya 语音控制与双向音频](#voice)。
- `passthrough(data, len, passthrough_ctx)`：接收 `0x001D` Tuya 数据透传，见
  [Tuya 数据透传](#passthrough)。
- `general_passthrough(data, len, general_passthrough_ctx)`：接收 `0x0023` 通用数据透传，见
  [Tuya 数据透传](#passthrough)。

DP 回调中的缓冲只在本次调用有效。返回 0 表示已复制并接受工作，其他返回值使 App
收到失败 ACK。回调不能阻塞、重入该 BLE state 或调用 MQTT；队列已满应返回失败。
ACK 表示请求已被接受，后续 schema 校验和硬件操作的结果由应用另行处理。

这是运行时配置，与任何可选的 LAN 编译能力无关；关闭 LAN 仍可使用 BLE 本地控制。
使用方需重新编译以匹配更新后的公共配置和 state 布局。

## 鉴权与协议 {#authentication}

配网仍使用 KEY_11 / KEY_12。已绑定控制使用 KEY_14 / KEY_15：

```text
KEY_14 = MD5(local_key || secret_key)
KEY_15 = MD5(local_key || secret_key || pair_rand)
```

`pair_rand` 是本次设备信息交换产生的 6 字节设备随机数。已绑定广播和设备信息携带
对应的绑定标记；成功 Pairing 返回结果 2。只有成功 Pairing 后的 KEY_15 帧可以执行
DP 写入 `0x0027` 和查询 `0x0003`。旧配网密钥不能授权已绑定控制，配网模式也不接收
DP 控制。已绑定控制模式关闭 WiFi 凭据与 big-data 配网命令。

帧继续检查长度、CRC、模式、命令授权和递增非零 SN。`set_paired(true)` 兼容接口
不能授予加密授权。该能力不自动执行完整 PSK3.0 激活流程；解绑（`0x0005`）与
设备复位（`0x0006`）请求的处理见[单模绑定](#单模绑定)。

## 单模绑定 {#单模绑定}

[BLE 单点配网示例](../tutorials/ble-only-activate.md)演示绑定、重连、基础 DP 控制与 `0x001D`/`0x0023` 数据透传回显（不注册 DP 回调时也可无 schema 绑定）。[AI 耳机](../tutorials/ble-only/ai-earphones.md)和[智能窗帘](../tutorials/ble-only/curtain.md)示例在此基础上演示对应产品业务。

BLE 单点设备将 `comm_ability` 设为 `TUYA_BLE_COMM_ABILITY_BLE`，通过扩展 Pairing（`0x0001`）完成绑定。`0x001B` 激活信息下发暂不支持。

只需绑定、重连和数据透传时，可不注册 `dp_write` / `dp_query` 回调（保持为 `NULL`）。
此时 DP 写入和查询返回失败应答，不影响绑定、重连和数据透传。
BLE 通道本身不持有也不校验产品 schema；需要 DP 功能时，由应用或 `iot-client`（`iot_client_init_local()`）负责校验预置 schema 并维护 DP 状态。

- SDK 校验激活凭据并调用 `activation_info(const tuya_ble_activation_info_t *info, void *ctx)`。
  `info` 中的设备 ID、凭据和 SDK 生成的 JSON 都是借用数据。应用复制需要持久化的字段，
  接受时返回 0。
- SDK 将 KEY_12 应答入队，再复制和安装凭据。App 可在同一连接上继续使用 KEY_15。
- 替换已绑定凭据时，先停用端口并清理旧请求，然后重新初始化。

`tuya_ble_prov_bind()`、`tuya_ble_prov_unbind()` 与 `tuya_ble_prov_is_bound_session_ready()` 可由应用主动调用（后者检查当前已绑定连接是否已完成 KEY_15 握手与配对且未处于待解绑状态）。App 发出的
解绑（`0x0005`）与设备重置（`0x0006`）需要已绑定、已配对的会话和 `unbound` 回调。
成功 ACK（`0x00`）排空后 SDK 清除会话凭据并重建广播，再通知应用清除持久化凭据。
应用可注册 `prepare_unbind(unbound_ctx)`，在发送 ACK 前保存解绑标记。回调失败时返回失败 ACK，设备保持绑定。标记保存成功后，即使 ACK 发送失败或连接中断，SDK 也会完成本地解绑，应用应在重启时补做持久化清理。

## DP TLV 与转换 {#dp-format}

公共头 `tuya_ble_dp.h` 提供 `tuya_ble_dp_validate()`、`tuya_ble_dp_next()` 和 `tuya_ble_dp_to_json()`。
`tuya_ble_dp_next()` 按条目迭代已校验的 TLV 批次并解码大端标量，避免调用方手写 TLV 偏移和有符号扩展。
一个批次由若干 `[DPID:1][type:1][length:2][value:length]` 组成，长度采用大端。
DPID 必须非零且批次内不重复；转换与回调前均校验整个批次。

- raw（0）：任意字节，转 JSON 时使用 Base64 字符串。
- bool（1）：单字节 0 或 1，转 JSON boolean。
- value（2）：4 字节大端有符号整数，转 JSON number。
- string（3）：有效 UTF-8，转 JSON 字符串并转义特殊字符。
- enum（4）和 bitmap（5）：1、2 或 4 字节大端无符号整数，转 JSON number。

例如 DP 1 的 bool `true` 编码为 `01 01 00 01 01`，转换结果为裸 DP JSON
`{"1":true}`。`tuya_ble_dp_to_json(tlv, len, out, capacity, &written)` 写入调用方的
有界缓冲，成功返回 `0`，不含 NUL 终止符的 JSON 长度经 `*written` 输出；失败返回 `-1`。

BLE 校验的是线上的表示，schema 类型、取值范围和产品授权策略仍由应用判断。

## 复用 IoT DP {#integration}

BLE 单点应用用 `iot_client_init_local()` 将 Pairing 交付的设备 ID、凭据和可选的固件 schema 安装到离线 IoT 实例。设备启动时可传入对应的 DP 快照，初始化不触发 IoT DNS、ATOP 或 MQTT。支持 BLE 与 MQTT 控制的产品使用 Token 或二维码激活返回的 IoT 实例，由两个入口共用其中的 DP 状态。

应用按以下顺序衔接两个所属上下文：

1. BLE 回调复制完整 TLV 或查询 ID，并记录当前 `connection_generation` 后入队。
2. IoT 所属线程取出写请求，用 `iot_dp_get_schema_info()` 核对 TLV 类型并拒绝只读写入。
   将每个 DP ID 和解码后的 `iot_dp_value_t` 放入 `iot_dp_write_t` 数组，再调用
   `iot_dp_apply_local_batch(client, writes, count)`。查询读取同一产品 DP state。
3. 应用根据实际结果构造状态 TLV，将报告和原 generation 复制回 BLE 队列。
4. BLE 所属上下文丢弃 generation 已过期的结果，对当前连接显式调用报告接口。

这段流程描述应用需要提供的队列，不是 SDK 内置 worker。跨任务不要直接读取 BLE
state；通过队列传递 generation，或在各所属上下文维护应用自己的有效性标记。
端口停止、重新初始化或凭据替换时，还应取消或清空旧请求与报告。

`iot_dp_apply_local_batch()` 对完整批次进行 schema 校验，准备成功后才更新状态，
标记 dirty 并调用已有持久化与 DP 回调。云端上报由应用在 IoT
所属线程显式调用 `iot_dp_report_all_dirty()`，云端重连后仍需 `iot_dp_report_all()`。
查询报告所需的 TLV 由应用按产品类型构造；没有自动 JSON 转 TLV 或自动查询回复。

## 显式状态上报 {#reporting}

如需仅更新 App 面板，调用 `tuya_ble_dp_report_to()` 或
`tuya_ble_dp_report_with_time_to()` 并传入 `TUYA_BLE_DP_REPORT_PANEL_ONLY`。
原有上报接口仍请求 App 同时转发到云端和面板。

`tuya_ble_dp_report(state, tlv, len, query_response)` 发送 `0x8006`；
`tuya_ble_dp_report_with_time(state, tlv, len, utc_seconds, query_response)` 发送
`0x8007`，时间由应用提供 Unix UTC 秒。两者都要求当前已绑定连接完成 Pairing，并
使用同样的 TLV 校验与有界 TX 队列。返回 `0` 表示已入队；TX 队列满时返回
`TUYA_BLE_SEND_BUSY`，稍后重试；其他失败返回 `-1`。

`query_response = true` 表示查询结果，`false` 表示主动状态通知。写入 ACK、查询 ACK
和实际状态报告是不同步骤；模块不会在写入或查询后自行生成报告。报告成功入队也不
证明手机已经收到，应用需处理返回错误和端口背压。BLE 报告不发布 MQTT，也不清除
MQTT dirty 标记。

## Tuya 数据透传 {#passthrough}

协议 §8.34 的 `0x001D` 是双向 Tuya 数据透传通道。SDK 原样传递最多
`TUYA_BLE_PASSTHROUGH_MAX_LEN`（258）字节的数据，业务格式由 App 定义。
空载荷和超长载荷会被拒绝；载荷中的 NUL 或非 UTF-8 字节均保留。

配置 `passthrough` 与 `passthrough_ctx` 后，接收回调在 BLE 所属上下文触发。
`data` 仅在回调期间有效，且不保证 NUL 结尾；应用需复制需要保留的字节。
回调不能阻塞、重入 BLE state 或调用 MQTT。未配置回调时丢弃收到的数据；
发送接口仍可单独使用。

在 BLE 所属上下文调用发送接口：

```c
static const uint8_t payload[] = {0x01, 0x00, 0xff};
int rc = tuya_ble_send_passthrough(&ble_state, payload, sizeof(payload));
```

返回 `0` 表示载荷已复制进有界 TX 队列，调用方可复用原缓冲；不表示 App 已收到。
队列满时返回 `TUYA_BLE_SEND_BUSY`，应用保留载荷，待 TX-ready/tick 推进发送后重试。
其他负值表示参数、会话或发送错误。SDK 不自动回复透传数据；业务回复由应用显式发送。
发出的帧使用 `ACK_SN=0`。

两个方向均要求当前会话已完成加密 Pairing：未绑定时使用 KEY_12，已绑定时要求
绑定形态的握手及 KEY_15。GATT 断开或新设备信息交换后必须重新 Pairing；异步回复
应携带原 `connection_generation`，在发送前丢弃已过期的结果。

该接口对应 `0x001D`。如需处理 `0x0023` 通用数据透传（`FRM_DATA_PASSTHROUGH_REQ`），可配置
`general_passthrough` 与 `general_passthrough_ctx` 接收，并调用
`tuya_ble_send_general_passthrough(&ble_state, payload, sizeof(payload))` 发送；其鉴权、长度上限（258 字节）、无自动应答、`ACK_SN=0` 及背压语义与 `0x001D` 相同，且两条通道相互独立。透明 DP 通道 `0x801E/0x801F` 与 WiFi 凭据下发
`0x801B/0x801C` 继续使用各自的处理路径；这里不解析 JSON 或 DP TLV。

## Hey Tuya 语音控制与双向音频 {#voice}

`0x0094` 用于设备和 App 之间的 Hey Tuya 语音控制信令（3 字节载荷 `[Version][Type][Opcode]`）：

- 注册 `voice_control(opcode, version, type, voice_ctx)` 后，App 下行的 `TUYA_BLE_VOICE_OP_START_RECORD`、`TUYA_BLE_VOICE_OP_STOP_RECORD`、`TUYA_BLE_VOICE_OP_HEARTBEAT` 及错误通知（`type == TUYA_BLE_VOICE_TYPE_ERROR` 或兼容的 `TUYA_BLE_VOICE_OP_ERROR_NOTIFY`）会在 BLE 所属上下文回调；处理 `opcode` 前先检查 `type`。未注册回调时忽略 `0x0094`。
- 设备侧在已配对会话上调用 `tuya_ble_send_voice_control(state, opcode)` 发送 `TUYA_BLE_VOICE_OP_REQUEST_START` 或 `TUYA_BLE_VOICE_OP_REQUEST_STOP`。返回 `0` 表示已入队，负值表示参数、会话或发送失败。

收到 `START_RECORD` 后，设备在已绑定 KEY_15 会话的 BLE 所属上下文通过 `0x0091` 上送音频帧：

```c
int rc = tuya_ble_send_voice_frame(
    &ble_state, sn, TUYA_BLE_VOICE_FORMAT_OPUS, audio, audio_len, false);
```

- `format` 取 `TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS`（别名 `TUYA_BLE_VOICE_FORMAT_OPUS`）或 `TUYA_BLE_VOICE_FORMAT_OPUS_16KBPS`；`need_response = false` 置位 `Type` bit 7 请求 App 跳过逐帧应答。
- 复用同一有界 TX 队列，帧使用 `ACK_SN=0`：返回 `0` 表示已复制入队，`TUYA_BLE_SEND_BUSY` 表示队列满（保留数据待 TX-ready/tick 后重试），其他负值表示参数无效、未处于已绑定会话或发送失败。

需要在结束录音时丢弃待发帧的应用可使用同参数的 `tuya_ble_try_send_voice_frame()`。如果队列非空或首个通知遇忙，函数返回 `TUYA_BLE_SEND_BUSY`，SDK 不保留该帧。仅在录音仍有效时使用相同音频序号重试。端口接受首个分片后，SDK 会继续发送剩余分片。参见 [AI 耳机录音控制](../tutorials/ble-only/ai-earphones.md#record-control)。

App 通过 `0x0093` 在已绑定 KEY_15 会话上下发需要设备播放的 AI 音频帧（与 `0x0091` 同构为 `[Version=0][Sn:2 BE][Type][Flag][Length:2 BE][audio]`）：

- 注册 `voice_data(sn, format, audio, len, voice_data_ctx)` 后，SDK 在 BLE 所属上下文将解码后的音频序号、`Flag` 低 4 位格式码（`TUYA_BLE_VOICE_FORMAT_*`）及借用的 `audio` 切片交给应用。应用复制数据入队后返回 `0` 表示接受，非 `0` 表示拒绝；回调不能阻塞、重入 BLE state 或调用 MQTT。
- 当发送方未置位 `Type` bit 7（请求逐帧应答）时，SDK 自动在 `0x0093` 上回复 6 字节状态帧 `[Version=0][Sn:2 BE][Type][Flag][Status]`（接受为 `0`，拒绝或未注册回调为 `1`）；置位 `Type` bit 7 时不发送逐帧应答。

下行格式 `0`（`TUYA_BLE_VOICE_FORMAT_OPUS_DEFAULT`）用于打包的 Opus 帧，`1` 和 `2` 分别为 32 和 16 kbps。应用负责判断支持的格式、拆分载荷和解码。参见[耳机播放队列](../tutorials/ble-only/ai-earphones.md#playback)。

## 生命周期与移植 {#lifecycle}

按[协议栈移植指南](../guides/ble-porting.md)运行主机示例，查看 GATT 特征和事件映射。

使用 JSON 配网前调用一次 `iot_init()` 或 `iot_init_default()`，绑定共享 PAL、RNG 和 cJSON 分配器。`tuya_ble_prov_cfg_ext_t.random_fn` 可提供返回实际填充字节数的 CSPRNG，输出不足会导致握手失败。省略该回调时，`tuya_ble_hal_random()` 必须填满缓冲区。

在同一 BLE 执行上下文调用 `tuya_ble_prov_on_data()`、`tuya_ble_prov_tx_ready()`、`tuya_ble_prov_tick()` 和 `tuya_ble_prov_close()`。定期向 `tick` 传入单调毫秒时间。NimBLE 示例使用事件队列驱动重试和超时。

GATT 断开或 BLE host 复位时调用 `tuya_ble_prov_close()`；它擦除会话数据、密钥与
待发队列，并保留借用配置以支持重连。历史 `reset_conn()` 保留 Pairing 和密钥，
不能替代 close。close 与接受新的设备信息查询都会改变 `connection_generation`，
因此旧 Pairing 产生的异步结果不能用于新连接或新握手。

WiFi 配网完成并不自动切换为已绑定控制；单模扩展 Pairing 的切换见上文。应用主动
换绑或换密钥时，先停止 port，清理旧队列，再用当前激活凭据重新初始化；会话内
安装的凭据在同一 state 的 `close()` 后保留，但重启后只能靠配置注入恢复。
不要在运行中修改借用的凭据字符串。

Trsmitr 默认按 20 字节的 GATT 载荷分片。协商 MTU 后调用 `tuya_ble_prov_set_gatt_payload(state, mtu - 3)`。发送回调须在返回前复制已接受的数据。返回 `0` 表示接受，`TUYA_BLE_SEND_BUSY` 表示未接受，等待 TX-ready 或 tick 重试，其他值表示永久失败。

接收分片达到 10 秒仍未收齐时，SDK 丢弃本次未完成的数据。发送阻塞达到 10 秒时，SDK 关闭会话。乱序和超时诊断通过 SDK 日志输出。

## WiFi 配网接口 {#wifi-provisioning}

传输层接受应答后，SDK 才调用 WiFi 凭据回调。等待期间，SDK 保留原凭据，忽略新的凭据请求且不发送新的 ACK。

配置扫描 provider 后会启用 WiFi 列表及状态查询能力声明；NimBLE 示例已配置 provider。
端口工作任务执行 WiFi 扫描，通过队列复制原始 scan token 和结果，由 BLE 执行上下文交付给 SDK。
取消后不立即中断无线扫描，旧任务结束并被处理前不接收新扫描，避免旧结果冒用新 token。
状态查询仅返回固定 CFG 状态，没有主动阶段报告或完整 PSK3.0 activation exchange。

SDK 通过 `0x801B` 透明通道或纯鸿蒙应用使用的 `0x0021` 直接配网命令接收 WiFi 凭据。
`0x0021` 携带一段裸 JSON（尾部 NUL 结束符可选，不同 App 可能带或不带，SDK 两种都接收），成功应答为单字节 `0`。BLE 协议日志省略凭据内容。
收到凭据后，应用继续使用配网 Token 完成云端激活。

## 验证与边界 {#verification}

在仓库根目录运行以下命令，在主机上验证 BLE 协议和示例逻辑，无需开发板。

```sh
git submodule update --init --recursive
cmake -S . -B build -DAGENTIC_KIT_BUILD_TESTS=ON -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build --target tuya_ble_test -j 4
ctest --test-dir build -R '^tuya_ble_test$' --output-on-failure --no-tests=error
```

回归测试使用独立加密端验证配网及本地控制帧，无需云凭据；完整 ctest 仍保持串行。
目标设备的无线通信、真实 Tuya App 和产品面板需另行联调。
