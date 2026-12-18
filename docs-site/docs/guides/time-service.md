---
title: 时间基准服务
sidebar_label: 时间基准服务
sidebar_position: 13
---

# 时间基准服务

## 概览 {#overview}

时间基准服务让设备获取**准确的 UTC 时间参考点和设备所在时区的规则**，用来校准自己的时钟并正确显示本地时间。它走的是动态配置接口（`tuya.device.dynamic.config.get` v2.0）的 `timezone` 类型，时区按**设备激活时登记的时区**确定，应用无法在运行时切换。

设备拿到的内容：

| 类别 | 内容 |
| --- | --- |
| 时间参考点 | 云端应答那一刻的 UTC 秒数 |
| 时区规则 | 基准偏移（如 `-05:00`） |
| 夏令时规则 | 最近的若干个夏令时起止窗口 |
| 确认标识 | `ack_id`，用于告诉云端"这份规则我已经存好了" |

### 能用在什么场景 {#scenarios}

- **带屏设备的时间显示**：没有网络授时的板子，靠它拿到准确的 UTC 起点。
- **夏令时地区**：直接拿到夏令时起止窗口，由应用据此换算本地时间。
- **定时任务类产品**：闹钟、定时开关、定时录制需要正确的本地时间才不会在夏令时切换日错一小时。
- **日志与数据上报**：让设备上报的时间戳可信，便于云端做时序分析。

### 它不是什么 {#not-a-clock}

- **不是"现在几点"的查询。** 云端给的是应答那一刻的时间点，设备要配合自己的单调计时器推算当前时刻。不要轮询它当实时钟用。
- **不会修改设备时钟。** 模块不写 RTC、不写系统时间，"要不要校准、什么时候校准"由应用决定。
- **不会持久化任何东西。** SDK 的平台抽象层没有存储接口，规则存到哪里、什么时候存，都是应用的事。

有的产品把这项能力叫"时钟服务"，指的是同一件事。

## 使用前准备 {#prerequisites}

1. 设备已激活，并持有可用的 `iot_client_t`。

```c
#include "tuya_dynamic_config.h"
```

## 接口说明 {#api}

```c
int tuya_dynamic_config_time_get(iot_client_t *client,
                                 tuya_dynamic_config_time_t *out,
                                 iot_atop_rejection_t *rejection);

int tuya_dynamic_config_time_ack(iot_client_t *client,
                                 const tuya_dynamic_config_time_t *ref,
                                 iot_atop_rejection_t *rejection);
```

| 参数 | 说明 |
| --- | --- |
| `client` | 已激活的设备客户端，负责鉴权与网络 |
| `out` / `ref` | 查询结果写入 `out`，调用前清零；回执时把查询结果原样传回 `ref` |
| `rejection` | 可选。云端拒绝时带回错误码和信息 |

返回值 `OPRT_OK` 表示成功，其他为错误码，见[错误处理](#errors)。

### 回执：先落盘，再确认 {#ack}

带规则的应答同时带一个 `ack_id`。**在设备回执之前，云端会在一个短窗口内（10 分钟）把它当作"还没同步"，每次查询都重新下发**；回执之后，云端才会在最长一个月内不再下发这条没变化的规则。

这个机制的唯一目的是**减少设备写 flash 的次数**，所以顺序不能反：

1. 查询，拿到规则和 `ack_id`；
2. 把规则写入持久化存储；
3. 调用 `tuya_dynamic_config_time_ack()` 回执。

先回执再落盘，或者回执了却没存，都等于骗云端"我已经有了"，下次真需要规则时反而拿不到。

回执失败**不是致命错误**：云端在窗口内仍会重新下发，应用可以稍后重试，或干脆等到下次开机。`ack_id` 为空表示这次没有新内容，不需要回执——此时调用回执函数会返回 `OPRT_INVALID_PARAMETER`，不要去重试。

### 要点 {#key-points}

**时区规则可能不返回，这是正常的。** 云端采用**增量下发**：规则没变化时，它不下发 `stdTimeZone` / `dstIntervals`，`ack_id` 也一并省略。所以结果里的 `timezone_present` 可能是 `false`。

| 情况 | 含义 | 该怎么做 |
| --- | --- | --- |
| `timezone_present == true` | 这次带了完整规则 | 落盘，然后回执 |
| `timezone_present == false` | 规则没变 | **沿用上次保存的规则**，无需回执 |

这是整套接口最容易出错的地方。`false` **不等于**"设备没有时区"，也**不是**调用失败。把它当成"重置为 UTC"，设备每次重启后都会丢掉用户时区——而且云端应答完全成功，没有任何错误可查。

若设备从来没拿到过规则（首次启动且这次也没下发），只能按 UTC 处理，并明确告知用户。

**参考点要和单调计时器配对使用。** `server_utc` 是采样值，不是实时的。正确的做法是把它和拿到它时的单调毫秒数一起存下来，之后用两者之差推算当前时间。不要用设备自己的时钟去推算，那等于绕一圈又回到不准的时钟。

**基准偏移不含夏令时。** `std_offset_seconds` 是基础偏移，当前时刻落在某个夏令时窗口内时，实际偏移要再加一小时。

**夏令时窗口是半开区间。** `[start, end)`，左闭右开，按时间上离现在最近的排前面。

### 数据类型 {#types}

```c
typedef struct {
    int64_t start;  /* UTC Unix 秒；区间从这里开始 */
    int64_t end;    /* UTC Unix 秒；区间在这里之前结束 */
} tuya_dynamic_config_dst_interval_t;

typedef struct {
    int32_t std_offset_seconds;   /* 基础偏移，不含夏令时 */
    uint8_t dst_count;            /* 夏令时窗口数；0 表示该地区没有夏令时 */
    tuya_dynamic_config_dst_interval_t dst[TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS];
} tuya_dynamic_config_timezone_t;

typedef struct {
    int64_t server_utc;           /* 云端应答时的 UTC 秒数 */
    char    ack_id[32];           /* 本次的回执标识；空串表示没有新内容 */
    bool    timezone_present;     /* 本次是否带回了时区规则 */
    tuya_dynamic_config_timezone_t timezone;  /* 仅当 timezone_present 为 true 时有效 */
} tuya_dynamic_config_time_t;
```

求当前实际偏移：

```c
int32_t effective_offset(const tuya_dynamic_config_timezone_t *tz, int64_t utc_now)
{
    for (uint8_t i = 0; i < tz->dst_count; i++) {
        if (utc_now >= tz->dst[i].start && utc_now < tz->dst[i].end) {
            return tz->std_offset_seconds + 3600;
        }
    }
    return tz->std_offset_seconds;
}
```

### 错误处理 {#errors}

查询接口：

| 返回码 | 含义 | 建议处理 |
| --- | --- | --- |
| `OPRT_OK` | 成功 | — |
| `OPRT_INVALID_PARAMETER` | 参数非法 | 检查指针 |
| `OPRT_UNINITIALIZED` | 客户端未初始化或未激活 | 先完成设备激活 |
| `OPRT_INVALID_RESULT` | 应答缺少时间参考点 | 稍后重试 |
| `OPRT_ATOP_BUSINESS_ERROR` | 云端拒绝 | 读 `rejection` |
| 其他 | 网络或传输错误 | 稍后重试 |

回执接口：参数非法或 `ack_id` 为空返回 `OPRT_INVALID_PARAMETER`；其余同上。**回执失败不必中断流程**，规则已经在手，云端会在窗口内再次下发。

注意：**缺时区规则不算错误，缺时间参考点才算。** 前者是正常形态，后者说明整次调用没有可用结果。

### 调用位置 {#blocking}

两个函数都会**阻塞等待网络应答**，请在应用自己的工作线程或主循环里调用。**不要**在消息接收回调或音频回调里调用。

## 调用示例 {#example}

```c
#include "tuya_dynamic_config.h"

typedef struct {
    int64_t         server_utc;    /* 云端给的时间点 */
    int64_t         sampled_ms;    /* 拿到它时的单调毫秒数 */
    bool            has_rule;
    tuya_dynamic_config_timezone_t rule;
} clock_state_t;

static clock_state_t s_clock;

void sync_time(iot_client_t *iot)
{
    tuya_dynamic_config_time_t ref = {0};
    iot_atop_rejection_t rej = {0};

    int rc = tuya_dynamic_config_time_get(iot, &ref, &rej);
    if (rc != OPRT_OK) {
        log_warn("time sync failed: rc=%d code=%s msg=%s", rc, rej.code, rej.msg);
        return;
    }

    /* 参考点与单调读数一起存 */
    s_clock.server_utc = ref.server_utc;
    s_clock.sampled_ms = (int64_t)iot->pal->time_ms();

    /* 只有本次带了规则才覆盖，否则沿用上次保存的 */
    if (ref.timezone_present) {
        s_clock.rule     = ref.timezone;
        s_clock.has_rule = true;
        storage_write("tz", &s_clock.rule, sizeof(s_clock.rule));

        /* 落盘之后才回执；失败不中断 */
        if (ref.ack_id[0]) {
            iot_atop_rejection_t arej = {0};
            if (tuya_dynamic_config_time_ack(iot, &ref, &arej) != OPRT_OK) {
                log_warn("tz ack failed; the cloud will resend");
            }
        }
    }

    log_info("synced, has_rule=%d dst_windows=%d",
             s_clock.has_rule, s_clock.rule.dst_count);
}

/* 之后任意时刻推算当前 UTC */
int64_t utc_now(iot_client_t *iot)
{
    int64_t elapsed = (int64_t)iot->pal->time_ms() - s_clock.sampled_ms;
    return s_clock.server_utc + (elapsed >= 0 ? elapsed / 1000 : 0);
}
```

完整可运行的程序见 `examples/posix/biz-services/time_demo.c`，包含回执、换算本地时间、计算设备时钟偏差，以及"第二次调用不带规则"的演示。

## 构建配置 {#build-config}

夏令时窗口容量默认 4 条，可在编译期调整：

```cmake
target_compile_definitions(your_app PRIVATE TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS=6)
```

云端给出的窗口多于容量时，只保留最靠前的 N 条并打一条警告，不会静默截断成半份规则。这个宏要作用在**编译 `biz-client` 的目标**上。

## 调用时机 {#when}

没有"必须多久一次"的约定，几种常见时机：

- 开机网络就绪后一次；
- 长时间休眠唤醒后一次（部分平台上单调时钟跨越深睡会停）；
- 一天一次，覆盖夏令时切换。

不要放进主循环——每次调用都是一次完整的网络请求。规则本身有回执机制兜底，不需要为了"确认同步成功"而反复查询。

## 其他资料 {#see-also}

- 接口定义与全部字段：`modules/biz-client/include/tuya_dynamic_config.h`
- 可运行示例：`examples/posix/biz-services/time_demo.c`
- 示例说明：`examples/posix/biz-services/README.md`
- 天气服务：[天气服务](weather-service.md)
- 领域词表：`modules/biz-client/CONTEXT.md` 中的 Time reference / Timezone rule
