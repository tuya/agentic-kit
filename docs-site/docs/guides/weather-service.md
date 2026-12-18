---
title: 天气服务
sidebar_label: 天气服务
sidebar_position: 12
---

# 天气服务

## 概览 {#overview}

天气服务让设备直接显示**所在地的实时天气和未来数天预报**，数据由涂鸦云获取，设备侧只需要一次函数调用。

设备拿到的内容：

| 类别 | 内容 |
| --- | --- |
| 实时天气 | 气温、体感温度、湿度、气压、紫外线指数、风力风向、天气现象 |
| 空气质量 | AQI、空气质量等级、PM2.5、PM10、臭氧、二氧化氮、一氧化碳、二氧化硫 |
| 日出日落 | 当地时间或 GMT 两种形式 |
| 位置 | 城市、区县、行政区划编码 |
| 逐日预报 | 未来 1～7 天，每天的最高/最低温、天气现象、湿度、风力、日出日落等 |

### 能用在什么场景 {#scenarios}

- **带屏智能音箱 / 中控屏**：常驻天气卡片，开机取一次，之后按云端给出的刷新周期更新。
- **温控器、空气净化器**：结合室外温湿度与 AQI，决定运行档位，或在面板上展示室外环境。
- **闹钟、床头设备**：早上播报"今天 18 到 25 度，有小雨"，日出日落可用于自动调节屏幕亮度。
- **语音助手**：回答"今天天气怎么样""明天要带伞吗"这类问题。
- **户外设备**：根据风力和天气现象决定是否告警或限制运行。

## 使用前准备 {#prerequisites}

1. 设备已激活，并持有可用的 `iot_client_t`。
2. 位置由云端按**设备 IP** 解析，应用无法指定城市。

```c
#include "tuya_weather.h"
```

## 接口说明 {#api}

两个函数，分别对应"看现在"和"看未来"两种查询：

```c
int tuya_weather_get_current(iot_client_t *client,
                             tuya_weather_time_t time_mode,
                             bool include_location,
                             tuya_weather_current_response_t *response);

int tuya_weather_get_forecast(iot_client_t *client,
                              uint8_t days,
                              tuya_weather_time_t time_mode,
                              bool include_location,
                              tuya_weather_forecast_response_t *response);
```

| 参数 | 说明 |
| --- | --- |
| `client` | 已激活的设备客户端，负责鉴权与网络 |
| `days` | 预报天数，1～7。传 0 会报错；超过上限会被截到上限 |
| `time_mode` | 日出日落使用的时区：`TUYA_WEATHER_TIME_LOCAL` 当地，`TUYA_WEATHER_TIME_GMT` 格林威治 |
| `include_location` | 是否请求地点字段 |
| `response` | 本次调用的完整响应，成功数据、地点和云端拒绝详情都在这里 |

返回值 `OPRT_OK` 表示成功，其他为错误码，见[错误处理](#errors)。

### 要点 {#key-points}

**实况不含高低温。** "18° / 12°"这种区间只在预报里有。要显示，请额外调一次 `tuya_weather_get_forecast(client, 1, ...)`，它返回的第一天就是今天。

**每个数值都配了一个"有没有"的标志位。** 紫外线、一氧化碳、温度这些值**可以是 0**，只看数字分不清"云端没给"和"云端给了 0"。所以读取前先看标志位：

```c
if (response.current.present & TUYA_WEATHER_CURRENT_UVI) {
    show(response.current.uvi); /* 这个 0 是真的 0 */
} else {
    show_placeholder();         /* 云端没返回，显示 "--" */
}
```

`present == 0` 表示这份结果没有任何有效数据。

**预报是稀疏的。** 不是每一天都一定有全部字段，某一天缺数据时它的标志位是 0。按标志位判断即可，不要假定字段齐全。每天的日出时间也是唯一能对上日期的锚点。

**字符串字段超长时视为缺失，不会被截断。** 截断的日期或风向比没有更糟。各字段容量可通过编译宏调整，见[构建配置](#build-config)。

**温度固定是摄氏度。** 没有单位参数，要显示华氏度请在应用层换算。

**天气现象是数字码**，1xx 共 40 多个取值，对应关系见头文件里的 `TUYA_WEATHER_CONDITION_*`。超出已知范围的码仍然有效，映射到一个通用图标即可，不要因此丢弃整份数据。

**日出日落的时区有个实测差异**：`LOCAL` 在预报模式有效，在实况模式云端仍按 GMT 返回。需要精确值时请显式用 `GMT`。

### 错误处理 {#errors}

| 返回码 | 含义 | 建议处理 |
| --- | --- | --- |
| `OPRT_OK` | 成功 | — |
| `OPRT_INVALID_PARAMETER` | 参数非法 | 检查指针和 `days` |
| `OPRT_UNINITIALIZED` | 客户端未初始化或未激活 | 先完成设备激活 |
| `OPRT_INVALID_RESULT` | 云端没有返回有效数据 | 稍后重试 |
| `OPRT_ATOP_BUSINESS_ERROR` | 云端拒绝 | 读 `response.rejection` |
| 其他 | 网络或传输错误 | 稍后重试 |

失败时输出结构保持清零，不会留下半份数据，所以可以放心地"先调用再判断"。

### 调用位置 {#blocking}

两个函数都会**阻塞等待网络应答**，请在应用自己的工作线程或主循环里调用。**不要**在消息接收回调或音频回调里调用，那会卡住设备的心跳和音频收发。

## 调用示例 {#example}

```c
#include "tuya_weather.h"

static tuya_weather_current_response_t s_current;    /* 放静态区，不要放栈上 */
static tuya_weather_forecast_response_t s_forecast;  /* 7 天时约 1～2 KB */

void refresh_weather(iot_client_t *iot)
{
    /* 1. 实时天气 + 位置 */
    if (tuya_weather_get_current(iot, TUYA_WEATHER_TIME_GMT,
                                 true, &s_current) != OPRT_OK) {
        log_warn("weather failed: %s", s_current.rejection.msg);
        return;
    }

    if (s_current.current.present & TUYA_WEATHER_CURRENT_TEMPERATURE) {
        ui_set_temperature(s_current.current.temperature);
    }
    if (s_current.current.present & TUYA_WEATHER_CURRENT_CONDITION) {
        ui_set_icon(s_current.current.condition);
    }
    if (s_current.location.city[0]) {
        ui_set_city(s_current.location.city);          /* 字符串缺失时是空串 */
    }

    /* 2. 今天的高低温来自预报，不是实况 */
    if (tuya_weather_get_forecast(iot, 1, TUYA_WEATHER_TIME_LOCAL,
                                  false, &s_forecast) == OPRT_OK &&
        s_forecast.forecast.day_count > 0 &&
        (s_forecast.forecast.days[0].present &
         (TUYA_WEATHER_DAY_HIGH | TUYA_WEATHER_DAY_LOW)) ==
            (TUYA_WEATHER_DAY_HIGH | TUYA_WEATHER_DAY_LOW)) {
        ui_set_high_low(s_forecast.forecast.days[0].high,
                        s_forecast.forecast.days[0].low);
    }
}
```

完整可运行的程序见 `examples/posix/biz-services/weather_demo.c`，包含所有字段的打印和 `present` 判读。

## 构建配置 {#build-config}

预报结构体的大小在编译期确定，只保留需要的天数可以显著省 RAM：

```cmake
target_compile_definitions(your_app PRIVATE TUYA_WEATHER_MAX_FORECAST_DAYS=3)
```

取值 1～7，越界会直接编译失败。注意这个宏要作用在**编译 `biz-client` 的目标**上，只写在应用源文件里不起作用。

字符串字段容量（`TUYA_WEATHER_CITY_LEN`、`TUYA_WEATHER_SUN_LEN` 等）是在 `tuya_weather.h` 中定义的固定上限，默认值已经覆盖常见场景；超长值会按缺失处理而不会截断。

## 刷新策略 {#refresh}

结果里有一个 `expiration_minutes` 字段，是云端的缓存提示：距离下一次刷新的分钟数。实测取值在 3～18 之间，数据被缓存期间会逐次递减。每次响应都重新读，不要当成固定值。

按这个值安排下一次刷新即可，不要在主循环里反复查询——每次调用都是一次完整的网络请求。

## 其他资料 {#see-also}

- 接口定义与全部字段：`modules/biz-client/include/tuya_weather.h`
- 可运行示例：`examples/posix/biz-services/weather_demo.c`
- 示例说明：`examples/posix/biz-services/README.md`
- 设备时钟与时间基准：[时间基准服务](time-service.md)
- 天气数据格式说明（附录：Weather data in ASCII）：[涂鸦天气功能说明](https://developer.tuya.com/en/docs/iot/weather-function-description?id=Ka6dcs2cw4avp#title-15-Appendix%201%3A%20Weather%20data%20in%20ASCII)
