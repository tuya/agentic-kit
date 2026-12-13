---
title: Weather Service
sidebar_label: Weather Service
sidebar_position: 12
---

# Weather Service

## Overview {#overview}

The weather service lets a device show **current conditions and a multi-day forecast for its location**. The Tuya cloud fetches the data; the device makes one function call.

What the device gets:

| Category | Content |
| --- | --- |
| Current conditions | Temperature, apparent temperature, humidity, pressure, UV index, wind speed and direction, condition |
| Air quality | AQI, quality level, PM2.5, PM10, ozone, nitrogen dioxide, carbon monoxide, sulfur dioxide |
| Sunrise and sunset | In local time or GMT |
| Location | City, district, administrative region code |
| Daily forecast | 1 to 7 days, each with high/low temperature, condition, humidity, wind, sunrise and sunset |

### Where it fits {#scenarios}

- **Smart speakers and control panels with a display**: a persistent weather card, fetched at boot and then refreshed at the interval the cloud reports.
- **Thermostats and air purifiers**: combine outdoor temperature, humidity and AQI with the product's own operating mode, or show outdoor conditions on the panel.
- **Alarm clocks and bedside devices**: a morning summary such as "18 to 25 degrees, light rain", with sunrise and sunset available for automatic brightness.
- **Voice assistants**: answering "what's the weather like" and "do I need an umbrella tomorrow".
- **Outdoor equipment**: raise an alert or restrict operation based on wind and condition.

## Before You Start {#prerequisites}

1. The device is activated and holds a usable `iot_client_t`.
2. The location is resolved by the cloud from the **device's IP address**; the application cannot request a city.

```c
#include "tuya_weather.h"
```

## API {#api}

Two functions: one for now, one for the days ahead.

```c
int tuya_weather_get_current(iot_client_t *client,
                             tuya_weather_time_t time_mode,
                             tuya_weather_current_t *out,
                             tuya_weather_location_t *location,
                             iot_atop_rejection_t *rejection);

int tuya_weather_get_forecast(iot_client_t *client,
                              uint8_t days,
                              tuya_weather_time_t time_mode,
                              tuya_weather_forecast_t *out,
                              tuya_weather_location_t *location,
                              iot_atop_rejection_t *rejection);
```

| Parameter | Meaning |
| --- | --- |
| `client` | Activated device client; handles authentication and transport |
| `days` | Forecast days, 1 to 7. 0 is rejected; a larger value is clamped |
| `time_mode` | Timezone for sunrise and sunset: `TUYA_WEATHER_TIME_LOCAL` or `TUYA_WEATHER_TIME_GMT` |
| `out` | Result destination, zeroed before the call |
| `location` | Optional. `NULL` omits place names, saving both memory and bandwidth |
| `rejection` | Optional. Carries the cloud's error code and message |

`OPRT_OK` means success; anything else is an error code, see [Errors](#errors).

### Key points {#key-points}

**Current conditions carry no high or low.** A range like "18 / 12" exists only in the forecast. To show one, call `tuya_weather_get_forecast(client, 1, ...)` as well; day one is today.

**Every numeric value has a companion "did we get it" flag.** UV index, carbon monoxide and temperature **can legitimately be 0**, and a number alone cannot distinguish "the cloud did not send this" from "the cloud sent 0". Check the flag before reading:

```c
if (current.present & TUYA_WEATHER_CURRENT_UVI) {
    show(current.uvi);          /* this 0 is a real 0 */
} else {
    show_placeholder();         /* not returned, show "--" */
}
```

`present == 0` means the result carries no valid data at all.

**The forecast is sparse.** Not every day carries every field, and a day with no data has a flag of 0. Decide by flag; do not assume a field is always set. Each day's sunrise is also the only anchor that ties a day back to a date.

**An overlong string field is treated as absent, never truncated.** A truncated date or wind direction is worse than nothing. Capacities are adjustable at build time, see [Build configuration](#build-config).

**Temperatures are always Celsius.** There is no unit parameter; convert in the application for Fahrenheit.

**The weather condition is a numeric code**, over 40 values in the 1xx range, listed as `TUYA_WEATHER_CONDITION_*` in the header. A code outside the known set is still valid: map it to a generic icon rather than discarding the whole result.

**Sunrise and sunset have one observed quirk**: `LOCAL` is honoured in forecast mode, but current conditions come back in GMT regardless. Use `GMT` explicitly when the value must be exact.

### Errors {#errors}

| Return code | Meaning | Suggested handling |
| --- | --- | --- |
| `OPRT_OK` | Success | — |
| `OPRT_INVALID_PARAMETER` | Bad arguments | Check pointers and `days` |
| `OPRT_UNINITIALIZED` | Client not initialized or not activated | Activate the device first |
| `OPRT_INVALID_RESULT` | The cloud returned no usable data | Retry later; if it persists, read `rejection` |
| `OPRT_ATOP_BUSINESS_ERROR` | The cloud rejected the call | Read `rejection` |
| Anything else | Network or transport failure | Retry later |

On failure the output stays zeroed, with no half-filled result, so calling first and checking afterwards is safe.

### Where to call from {#blocking}

Both functions **block until the network answers**. Call them from your own worker thread or the application loop. Do **not** call them from a message callback or an audio callback; that stalls the device's heartbeat and audio path.

## Example {#example}

```c
#include "tuya_weather.h"

static tuya_weather_current_t s_current;    /* static storage, not the stack */
static tuya_weather_location_t s_location;
static tuya_weather_forecast_t s_forecast;  /* roughly 1 to 2 KB at 7 days */

void refresh_weather(iot_client_t *iot)
{
    iot_atop_rejection_t rej = {0};

    /* 1. Current conditions and location */
    if (tuya_weather_get_current(iot, TUYA_WEATHER_TIME_GMT,
                                 &s_current, &s_location, &rej) != OPRT_OK) {
        log_warn("weather failed: %d %s", rej.code, rej.msg ? rej.msg : "");
        return;
    }

    if (s_current.present & TUYA_WEATHER_CURRENT_TEMPERATURE) {
        ui_set_temperature(s_current.temperature);
    }
    if (s_current.present & TUYA_WEATHER_CURRENT_CONDITION) {
        ui_set_icon(s_current.condition);
    }
    if (s_location.city[0]) {
        ui_set_city(s_location.city);          /* a missing string is empty */
    }

    /* 2. Today's high and low come from the forecast, not from current */
    if (tuya_weather_get_forecast(iot, 1, TUYA_WEATHER_TIME_LOCAL,
                                  &s_forecast, NULL, &rej) == OPRT_OK &&
        s_forecast.day_count > 0 &&
        (s_forecast.days[0].present & TUYA_WEATHER_DAY_HIGH)) {
        ui_set_high_low(s_forecast.days[0].high, s_forecast.days[0].low);
    }
}
```

A complete runnable program is in `examples/posix/biz-services/weather_demo.c`, including every field and how to read the `present` flags.

## Build configuration {#build-config}

The forecast struct's size is fixed at build time, so keeping only the days you need saves RAM:

```cmake
target_compile_definitions(your_app PRIVATE TUYA_WEATHER_MAX_FORECAST_DAYS=3)
```

The range is 1 to 7; an out-of-range value fails the build. The definition must apply to the target that **compiles `biz-client`**; putting it only in an application source file has no effect.

String capacities (`TUYA_WEATHER_CITY_LEN`, `TUYA_WEATHER_SUN_LEN` and others) are adjustable the same way, and the defaults cover common cases.

## Refresh policy {#refresh}

Each result carries an `expiration_minutes` field: a cache hint from the cloud — minutes until its next refresh. Observed values range from 3 to 18, and it counts down while the data stays cached. Read it per response; do not treat it as a constant.

Schedule the next refresh from that value. Do not poll in the main loop; every call is a complete network round trip.

## See also {#see-also}

- Interface definition and every field: `modules/biz-client/include/tuya_weather.h`
- Runnable example: `examples/posix/biz-services/weather_demo.c`
- Example walkthrough: `examples/posix/biz-services/README.md`
- Device clock and time reference: [Time Reference Service](time-service.md)
- Weather data format (Appendix: Weather data in ASCII): [Tuya weather function description](https://developer.tuya.com/en/docs/iot/weather-function-description?id=Ka6dcs2cw4avp#title-15-Appendix%201%3A%20Weather%20data%20in%20ASCII)
