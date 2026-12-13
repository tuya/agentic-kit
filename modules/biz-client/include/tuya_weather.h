/**
 * @file tuya_weather.h
 * @brief Weather service — current conditions and daily forecast.
 *
 * Wraps `thing.weather.get` v2.0, which answers one mode per request: sending
 * `w.date.N` turns every `w.*` code into a `.0..N-1` series (index 0 is today)
 * and suppresses the unsuffixed values. `c.*` codes are not affected. The two
 * entry points below map one-to-one onto those two modes, so each is exactly
 * one synchronous HTTPS round trip and each has a single failure contract.
 *
 * ## Memory
 *
 * Both results are snapshots, not streams: they live in the caller's storage
 * once and are overwritten in place. Keep them in static storage rather than on
 * an embedded stack. Products that forecast fewer days size the forecast at
 * build time:
 *
 *     -DTUYA_WEATHER_MAX_FORECAST_DAYS=3
 *
 * ## Blocking
 *
 * Call from the application thread — never from an MQTT receive callback or the
 * TAI worker.
 *
 * ## Reference
 *
 * Code names, units, value types and the condition table follow the appendix
 * of the published interface documentation:
 * https://developer.tuya.com/en/docs/iot/weather-function-description?id=Ka6dcs2cw4avp#title-15-Appendix%201%3A%20Weather%20data%20in%20ASCII
 */
#ifndef __TUYA_WEATHER_H__
#define __TUYA_WEATHER_H__

#include <stdbool.h>
#include <stdint.h>

#include "iot_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Forecast days the forecast result can hold. Override at build time; 1..7. */
#ifndef TUYA_WEATHER_MAX_FORECAST_DAYS
#define TUYA_WEATHER_MAX_FORECAST_DAYS 7
#endif

#if TUYA_WEATHER_MAX_FORECAST_DAYS < 1 || TUYA_WEATHER_MAX_FORECAST_DAYS > 7
#error "TUYA_WEATHER_MAX_FORECAST_DAYS must be between 1 and 7"
#endif

/* Capacities include the terminator; an overlong value is treated as absent,
 * never truncated. */
#define TUYA_WEATHER_WIND_SPEED_LEN 8   /**< fits "12.5"; longer -> absent */
#define TUYA_WEATHER_WIND_DIR_LEN   8   /**< fits "NNW";  longer -> absent */
#define TUYA_WEATHER_SUN_LEN        20  /**< fits "2026-12-08 06:40"       */
#define TUYA_WEATHER_CITY_LEN       64  /**< 21 CJK characters             */
#define TUYA_WEATHER_AREA_LEN       32  /**< fits a CJK district name      */
#define TUYA_WEATHER_REGION_LEN     16  /**< fits "310101" or a GADM GID like "USA.44.255_1" */

/** Which timezone sunrise and sunset are written in. Both forms are strings of
 *  the shape "2026-12-08 06:40"; only the timezone differs. */
typedef enum {
    TUYA_WEATHER_TIME_LOCAL = 0, /**< t.local: the location's local time */
    TUYA_WEATHER_TIME_GMT   = 1, /**< t.unix:  GMT                       */
} tuya_weather_time_t;

/* ------------------------------------------------------------------------- */
/* Weather condition codes                                                   */
/* ------------------------------------------------------------------------- */

/** Values of tuya_weather_current_t.condition and tuya_weather_day_t.condition.
 *  The cloud sends them as a string ("121"); this service parses them to
 *  int32_t. 135 is not assigned, and a value outside this set is still a valid
 *  integer — map it to a generic icon rather than rejecting the snapshot.
 *
 *  Appendix 4, "Weather data in UTF-8 encoding":
 *  https://developer.tuya.com/en/docs/mcu-standard-protocol/mcusdk-wifi-weather?id=Kd2fvzw7ny80s#title-14-Appendix%204%3A%20Weather%20data%20in%20UTF-8%20encoding */
#define TUYA_WEATHER_CONDITION_HEAVY_RAIN             101
#define TUYA_WEATHER_CONDITION_THUNDERSTORM           102
#define TUYA_WEATHER_CONDITION_SANDSTORM              103
#define TUYA_WEATHER_CONDITION_LIGHT_SNOW             104
#define TUYA_WEATHER_CONDITION_SNOW                   105
#define TUYA_WEATHER_CONDITION_FREEZING_FOG           106
#define TUYA_WEATHER_CONDITION_RAINSTORM              107
#define TUYA_WEATHER_CONDITION_ISOLATED_SHOWER        108
#define TUYA_WEATHER_CONDITION_DUST                   109
#define TUYA_WEATHER_CONDITION_THUNDER_AND_LIGHTNING  110
#define TUYA_WEATHER_CONDITION_LIGHT_SHOWER           111
#define TUYA_WEATHER_CONDITION_RAIN                   112
#define TUYA_WEATHER_CONDITION_SLEET                  113
#define TUYA_WEATHER_CONDITION_DUST_DEVIL             114
#define TUYA_WEATHER_CONDITION_ICE_PELLETS            115
#define TUYA_WEATHER_CONDITION_STRONG_SANDSTORM       116
#define TUYA_WEATHER_CONDITION_SAND_BLOWING           117
#define TUYA_WEATHER_CONDITION_LIGHT_TO_MODERATE_RAIN 118
#define TUYA_WEATHER_CONDITION_MOSTLY_CLEAR           119
#define TUYA_WEATHER_CONDITION_SUNNY                  120
#define TUYA_WEATHER_CONDITION_FOG                    121
#define TUYA_WEATHER_CONDITION_SHOWER                 122
#define TUYA_WEATHER_CONDITION_HEAVY_SHOWER           123
#define TUYA_WEATHER_CONDITION_HEAVY_SNOW             124
#define TUYA_WEATHER_CONDITION_EXTREME_RAINSTORM      125
#define TUYA_WEATHER_CONDITION_BLIZZARD               126
#define TUYA_WEATHER_CONDITION_HAIL                   127
#define TUYA_WEATHER_CONDITION_LIGHT_TO_MODERATE_SNOW 128
#define TUYA_WEATHER_CONDITION_PARTLY_CLOUDY          129
#define TUYA_WEATHER_CONDITION_LIGHT_SNOW_SHOWER      130
#define TUYA_WEATHER_CONDITION_MODERATE_SNOW          131
#define TUYA_WEATHER_CONDITION_OVERCAST               132
#define TUYA_WEATHER_CONDITION_NEEDLE_ICE             133
#define TUYA_WEATHER_CONDITION_DOWNPOUR               134
#define TUYA_WEATHER_CONDITION_THUNDERSHOWER_AND_HAIL 136
#define TUYA_WEATHER_CONDITION_FREEZING_RAIN          137
#define TUYA_WEATHER_CONDITION_SNOW_SHOWER            138
#define TUYA_WEATHER_CONDITION_LIGHT_RAIN             139
#define TUYA_WEATHER_CONDITION_HAZE                   140
#define TUYA_WEATHER_CONDITION_MODERATE_RAIN          141
#define TUYA_WEATHER_CONDITION_CLOUDY                 142
#define TUYA_WEATHER_CONDITION_THUNDERSHOWER          143
#define TUYA_WEATHER_CONDITION_MODERATE_TO_HEAVY_RAIN 144
#define TUYA_WEATHER_CONDITION_HEAVY_RAIN_TO_RAINSTORM 145
#define TUYA_WEATHER_CONDITION_CLEAR                  146

/* ------------------------------------------------------------------------- */
/* Current conditions                                                        */
/* ------------------------------------------------------------------------- */

/** Set in tuya_weather_current_t.present when the cloud returned that code.
 *  uvi, co and temperatures are legitimately 0, so a value alone cannot
 *  distinguish "not returned" from "returned as 0". */
#define TUYA_WEATHER_CURRENT_TEMPERATURE   (UINT32_C(1) << 0)   /* w.temp         */
#define TUYA_WEATHER_CURRENT_REAL_FEEL     (UINT32_C(1) << 1)   /* w.realFeel     */
#define TUYA_WEATHER_CURRENT_HUMIDITY      (UINT32_C(1) << 2)   /* w.humidity     */
#define TUYA_WEATHER_CURRENT_CONDITION     (UINT32_C(1) << 3)   /* w.conditionNum */
#define TUYA_WEATHER_CURRENT_PRESSURE      (UINT32_C(1) << 4)   /* w.pressure     */
#define TUYA_WEATHER_CURRENT_UVI           (UINT32_C(1) << 5)   /* w.uvi          */
#define TUYA_WEATHER_CURRENT_WIND_LEVEL    (UINT32_C(1) << 6)   /* w.windLevel    */
#define TUYA_WEATHER_CURRENT_WIND_SPEED    (UINT32_C(1) << 7)   /* w.windSpeed    */
#define TUYA_WEATHER_CURRENT_WIND_DIR      (UINT32_C(1) << 8)   /* w.windDir      */
#define TUYA_WEATHER_CURRENT_SUNRISE       (UINT32_C(1) << 9)   /* w.sunrise      */
#define TUYA_WEATHER_CURRENT_SUNSET        (UINT32_C(1) << 10)  /* w.sunset       */
#define TUYA_WEATHER_CURRENT_AQI           (UINT32_C(1) << 11)  /* w.aqi          */
#define TUYA_WEATHER_CURRENT_QUALITY_LEVEL (UINT32_C(1) << 12)  /* w.qualityLevel */
#define TUYA_WEATHER_CURRENT_PM25          (UINT32_C(1) << 13)  /* w.pm25         */
#define TUYA_WEATHER_CURRENT_PM10          (UINT32_C(1) << 14)  /* w.pm10         */
#define TUYA_WEATHER_CURRENT_O3            (UINT32_C(1) << 15)  /* w.o3           */
#define TUYA_WEATHER_CURRENT_NO2           (UINT32_C(1) << 16)  /* w.no2          */
#define TUYA_WEATHER_CURRENT_CO            (UINT32_C(1) << 17)  /* w.co           */
#define TUYA_WEATHER_CURRENT_SO2           (UINT32_C(1) << 18)  /* w.so2          */

/** Where the cloud resolved this device. v2.0 takes no location parameter, so
 *  another city cannot be asked for; the device's registration decides.
 *  c.province exists in the documentation and is not exposed: city plus area
 *  is what a weather display shows, and the region code is the stable key.
 *
 *  Every member is a string, so there is no present bitmap: a field the cloud
 *  did not return is the empty string. Test field[0] (e.g. city[0] != '\0')
 *  rather than a bit. */
typedef struct {
    char city[TUYA_WEATHER_CITY_LEN];             /**< the name of the city, e.g. "Shanghai" (c.city) */
    char area[TUYA_WEATHER_AREA_LEN];             /**< county or district name, e.g. "Huangpu" (c.area) */
    char ad_region_code[TUYA_WEATHER_REGION_LEN]; /**< e.g. "310101" (c.adRegionCode; not in the appendix) */
} tuya_weather_location_t;

/** Temperatures are Celsius: v2.0 has no unit field and no unit parameter, and
 *  a product displaying Fahrenheit converts in the app. There is no high/low
 *  here: the cloud returns neither in current mode — take today's range from
 *  tuya_weather_get_forecast(1). */
typedef struct {
    uint32_t present;   /**< TUYA_WEATHER_CURRENT_* bits; 0 = nothing came back */

    int32_t temperature;   /**< atmospheric temperature, °C  (w.temp)         */
    int32_t real_feel;     /**< apparent temperature, °C     (w.realFeel)     */
    int32_t humidity;      /**< relative humidity, %         (w.humidity)     */
    int32_t condition;     /**< weather condition number; see TUYA_WEATHER_CONDITION_* (w.conditionNum) */
    int32_t pressure;      /**< atmospheric pressure, mbar — numerically equal to hPa (w.pressure) */
    int32_t uvi;           /**< ultraviolet index            (w.uvi)          */
    int32_t wind_level;    /**< wind scale, Beaufort         (w.windLevel)    */

    char wind_speed[TUYA_WEATHER_WIND_SPEED_LEN]; /**< e.g. "3.9", in m/s (w.windSpeed) */
    /* 16-point compass codes: N NNE NE ENE E ESE SE SSE S SSW SW WSW W WNW NW NNW.
     * Appendix 5, "Wind direction code":
     * https://developer.tuya.com/en/docs/mcu-standard-protocol/mcusdk-wifi-weather?id=Kd2fvzw7ny80s#title-15-Appendix%205%3A%20Wind%20direction%20code */
    char wind_dir[TUYA_WEATHER_WIND_DIR_LEN];

    /* Written in the timezone chosen by the call's tuya_weather_time_t. */
    char sunrise[TUYA_WEATHER_SUN_LEN];   /**< e.g. "2017-04-24 05:24" (w.sunrise) */
    char sunset[TUYA_WEATHER_SUN_LEN];    /**< e.g. "2017-04-24 18:32" (w.sunset)  */

    int32_t aqi;            /**< air quality index, US EPA scale 0..500 (w.aqi) */
    int32_t quality_level;  /**< AQI level; the documentation defines no range (w.qualityLevel) */
    int32_t pm25;           /**< fine particulate matter, µg/m³   (w.pm25) */
    int32_t pm10;           /**< inhalable particulate, µg/m³     (w.pm10) */
    int32_t o3;             /**< ozone level, µg/m³               (w.o3)   */
    int32_t no2;            /**< nitrogen dioxide level, µg/m³    (w.no2)  */
    int32_t co;             /**< carbon monoxide level, µg/m³     (w.co)   */
    int32_t so2;            /**< sulfur dioxide level, µg/m³      (w.so2)  */

    uint32_t expiration_minutes; /**< see tuya_weather_get_current() */
} tuya_weather_current_t;

/* ------------------------------------------------------------------------- */
/* Forecast                                                                  */
/* ------------------------------------------------------------------------- */

/** Set in tuya_weather_day_t.present when the cloud returned that code.
 *  Sparse responses are normal: w.pressure.N is observed only for index 0, so
 *  days[1..].present carries no PRESSURE bit. realFeel.N and windLevel.N are
 *  unverified in series mode; the bits exist so a future response needs no
 *  interface change. */
#define TUYA_WEATHER_DAY_TEMPERATURE (UINT32_C(1) << 0)   /* w.temp.N         */
#define TUYA_WEATHER_DAY_REAL_FEEL   (UINT32_C(1) << 1)   /* w.realFeel.N     */
#define TUYA_WEATHER_DAY_HIGH        (UINT32_C(1) << 2)   /* w.thigh.N        */
#define TUYA_WEATHER_DAY_LOW         (UINT32_C(1) << 3)   /* w.tlow.N         */
#define TUYA_WEATHER_DAY_CONDITION   (UINT32_C(1) << 4)   /* w.conditionNum.N */
#define TUYA_WEATHER_DAY_HUMIDITY    (UINT32_C(1) << 5)   /* w.humidity.N     */
#define TUYA_WEATHER_DAY_PRESSURE    (UINT32_C(1) << 6)   /* w.pressure.N     */
#define TUYA_WEATHER_DAY_UVI         (UINT32_C(1) << 7)   /* w.uvi.N          */
#define TUYA_WEATHER_DAY_WIND_LEVEL  (UINT32_C(1) << 8)   /* w.windLevel.N    */
#define TUYA_WEATHER_DAY_WIND_SPEED  (UINT32_C(1) << 9)   /* w.windSpeed.N    */
#define TUYA_WEATHER_DAY_WIND_DIR    (UINT32_C(1) << 10)  /* w.windDir.N      */
#define TUYA_WEATHER_DAY_SUNRISE     (UINT32_C(1) << 11)  /* w.sunrise.N      */
#define TUYA_WEATHER_DAY_SUNSET      (UINT32_C(1) << 12)  /* w.sunset.N       */

/** One forecast day. w.date.N is a control code and is not echoed back, so
 *  sunrise is also the only per-day date anchor. */
typedef struct {
    uint32_t present;      /**< TUYA_WEATHER_DAY_* bits; 0 = no data for this day */

    int32_t temperature;   /**< atmospheric temperature, °C   (w.temp.N)   */
    int32_t real_feel;     /**< apparent temperature, °C      (w.realFeel.N) */
    int32_t high;          /**< highest temperature, °C       (w.thigh.N)  */
    int32_t low;           /**< lowest temperature, °C        (w.tlow.N)   */
    int32_t condition;     /**< weather condition number; see TUYA_WEATHER_CONDITION_* (w.conditionNum.N) */
    int32_t humidity;      /**< relative humidity, %          (w.humidity.N) */
    int32_t pressure;      /**< atmospheric pressure, mbar    (w.pressure.N) */
    int32_t uvi;           /**< ultraviolet index             (w.uvi.N)     */
    int32_t wind_level;    /**< wind scale, Beaufort          (w.windLevel.N) */

    char wind_speed[TUYA_WEATHER_WIND_SPEED_LEN]; /**< e.g. "1.8", in m/s (w.windSpeed.N) */
    char wind_dir[TUYA_WEATHER_WIND_DIR_LEN];     /**< same 16-point compass codes as current (w.windDir.N) */

    /* Written in the timezone chosen by the call's tuya_weather_time_t. */
    char sunrise[TUYA_WEATHER_SUN_LEN];  /**< e.g. "2026-12-09 06:40" (w.sunrise.N) */
    char sunset[TUYA_WEATHER_SUN_LEN];   /**< e.g. "2026-12-09 16:51" (w.sunset.N)  */
} tuya_weather_day_t;

/** day_count is the number of days requested, not the number carrying data:
 *  check days[i].present before reading a day. Index 0 is today. */
typedef struct {
    uint8_t  day_count;          /**< days requested; 1..TUYA_WEATHER_MAX_FORECAST_DAYS */
    uint32_t expiration_minutes; /**< see tuya_weather_get_forecast()                   */
    tuya_weather_day_t days[TUYA_WEATHER_MAX_FORECAST_DAYS];
} tuya_weather_forecast_t;

/* ------------------------------------------------------------------------- */
/* Entry points                                                              */
/* ------------------------------------------------------------------------- */

/** Both operations return OPRT_* and clear their optional rejection on entry.
 *  OPRT_ATOP_BUSINESS_ERROR preserves the cloud's code/msg in rejection. The
 *  output is zeroed on entry and stays zero unless OPRT_OK is returned, so a
 *  result may be published only after a successful call. No heap is returned
 *  and no free function exists. Strings that exceed the public capacities are
 *  treated as absent, never truncated. */

/**
 * @brief Fetch current conditions, location and air quality.
 *
 * One ATOP request without `w.date.N`. Air quality is requested in the same
 * call: the cloud answers those codes alongside the weather codes. An empty
 * `result.data` — which the cloud also produces for a code it does not
 * recognise, while still reporting success — is returned as
 * OPRT_INVALID_RESULT rather than as a snapshot with no fields set.
 *
 * @param[in]  client     Activated IoT client (supplies credentials + endpoint).
 * @param[in]  time_mode  Timezone for sunrise and sunset. LOCAL is observed to
 *                        be honoured in forecast mode only; in current mode the
 *                        cloud writes GMT regardless, so use GMT when the value
 *                        must be exact.
 * @param[out] out        Zeroed on entry; filled only on OPRT_OK.
 *                        expiration_minutes is a cache hint from the cloud —
 *                        minutes until its next refresh, seen between 3 and 18,
 *                        decrementing while the data stays cached. Read it per
 *                        response; do not cache it as a constant.
 * @param[out] location   Optional. When non-NULL it is zeroed on entry and
 *                        filled on OPRT_OK; when NULL the c.* codes are left
 *                        out of the request, so a product that never shows a
 *                        place name pays neither the storage nor the bandwidth.
 * @param[out] rejection  Optional; cloud error code and message.
 * @return OPRT_OK; OPRT_INVALID_PARAMETER on bad arguments; OPRT_UNINITIALIZED
 *         without credentials or a valid UTC clock; OPRT_INVALID_RESULT when
 *         the cloud answered without data; OPRT_ATOP_BUSINESS_ERROR when it
 *         rejected the call; otherwise a transport error.
 */
int tuya_weather_get_current(iot_client_t *client,
                             tuya_weather_time_t time_mode,
                             tuya_weather_current_t *out,
                             tuya_weather_location_t *location,
                             iot_atop_rejection_t *rejection);

/**
 * @brief Fetch a daily forecast starting today.
 *
 * One ATOP request with `w.date.N`, where N is `days`. Day 0 is today, and it
 * is the only way to obtain today's high/low and the sunrise/sunset in local
 * time.
 *
 * @param[in]  client     Activated IoT client (supplies credentials + endpoint).
 * @param[in]  days       1..TUYA_WEATHER_MAX_FORECAST_DAYS. 0 is rejected
 *                        rather than treated as "current only"; a larger value
 *                        is clamped with a warning.
 * @param[in]  time_mode  Timezone for sunrise and sunset.
 * @param[out] out        Zeroed on entry; filled only on OPRT_OK.
 * @param[out] location   Optional, same contract as
 *                        tuya_weather_get_current(): NULL omits the c.* codes.
 * @param[out] rejection  Optional; cloud error code and message.
 * @return see tuya_weather_get_current().
 */
int tuya_weather_get_forecast(iot_client_t *client,
                              uint8_t days, tuya_weather_time_t time_mode,
                              tuya_weather_forecast_t *out,
                              tuya_weather_location_t *location,
                              iot_atop_rejection_t *rejection);

#ifdef __cplusplus
}
#endif
#endif /* __TUYA_WEATHER_H__ */
