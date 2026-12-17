/**
 * @file weather.c
 * @brief thing.weather.get v2.0 — one request per mode, no orchestration.
 *
 * Current mode omits w.date.N and answers unsuffixed codes; forecast mode adds
 * w.date.N and answers a .0..N-1 series. The two are mutually exclusive inside
 * one request, so each entry point issues exactly one call.
 *
 * The cloud answers with strings for w.conditionNum and for the wind fields,
 * and with a bare number for everything else; both shapes are accepted per
 * field. A code the cloud does not know empty the whole data object while
 * `success` stays true, so an empty payload is an error here, not a snapshot
 * whose bits happen to be clear.
 */

#include "tuya_weather.h"

#include "cJSON.h"
#include "iot_atop.h"
#include "log.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WEATHER_API     "thing.weather.get"
#define WEATHER_VERSION "2.0"

/* Code tables are NULL-terminated; this macro is the only way to declare one,
 * so the sentinel cannot be forgotten and no length has to be kept in sync. */
#define WEATHER_CODES(name, ...) \
    static const char *const name[] = { __VA_ARGS__, NULL }

WEATHER_CODES(CURRENT_CODES,
    "w.temp", "w.realFeel", "w.humidity", "w.conditionNum", "w.pressure",
    "w.uvi", "w.windLevel", "w.windDir", "w.windSpeed", "w.sunrise", "w.sunset",
    "w.aqi", "w.qualityLevel", "w.pm25", "w.pm10", "w.o3", "w.no2", "w.co", "w.so2");

/* Requested only when the caller passes a location out-parameter: c.* is an
 * echo of the device's registration, not something every product displays. */
WEATHER_CODES(LOCATION_CODES, "c.city", "c.area", "c.adRegionCode");

WEATHER_CODES(FORECAST_CODES,
    "w.thigh", "w.tlow", "w.temp", "w.realFeel", "w.windLevel", "w.conditionNum",
    "w.humidity", "w.pressure", "w.uvi", "w.windDir", "w.windSpeed",
    "w.sunrise", "w.sunset");

static bool time_mode_valid(tuya_weather_time_t mode)
{
    return mode == TUYA_WEATHER_TIME_LOCAL || mode == TUYA_WEATHER_TIME_GMT;
}

static bool add_code(cJSON *list, const char *code)
{
    return cJSON_AddItemToArray(list, cJSON_CreateString(code)) != 0;
}

static bool add_codes(cJSON *list, const char *const *codes)
{
    for (; *codes; ++codes) {
        if (!add_code(list, *codes)) return false;
    }
    return true;
}

/* Builds {"codes":[...]}. cJSON keeps its own copies, so the static tables above
 * are only read. `with_location` appends c.* — an echo of the device's
 * registration that not every product displays. Time and date codes are derived
 * here because they are values, not tables. Returns NULL on allocation failure. */
static cJSON *request_body(const char *const *codes, bool with_location,
                           tuya_weather_time_t time_mode, uint8_t days)
{
    cJSON *body = cJSON_CreateObject();
    if (!body) return NULL;
    cJSON *list = cJSON_AddArrayToObject(body, "codes");
    if (!list) {
        cJSON_Delete(body);
        return NULL;
    }
    if (!add_codes(list, codes)) goto fail;
    if (with_location && !add_codes(list, LOCATION_CODES)) goto fail;
    /* One modifier per request: both at once is observed to empty the response. */
    if (!add_code(list, time_mode == TUYA_WEATHER_TIME_GMT ? "t.unix" : "t.local")) goto fail;
    if (days > 0) {
        char date_code[16];
        snprintf(date_code, sizeof(date_code), "w.date.%u", (unsigned)days);
        if (!add_code(list, date_code)) goto fail;
    }
    return body;

fail:
    cJSON_Delete(body);
    return NULL;
}

static int weather_request(iot_client_t *client,
                           const char *const *codes, bool with_location,
                           tuya_weather_time_t time_mode, uint8_t days,
                           cJSON **result, iot_atop_rejection_t *rejection)
{
    cJSON *body = request_body(codes, with_location, time_mode, days);
    if (!body) return OPRT_MALLOC_FAILED;
    iot_atop_json_response_t response = {0};
    int rc = iot_atop_call_json(client, WEATHER_API, WEATHER_VERSION, body, &response);
    if (rejection) {
        snprintf(rejection->code, sizeof(rejection->code), "%s", response.error_code);
        snprintf(rejection->msg, sizeof(rejection->msg), "%s", response.error_msg);
    }
    if (rc == OPRT_OK) {
        *result = response.result;
        response.result = NULL;
    }
    iot_atop_json_response_free(&response);
    return rc;
}

/* Returns the data object, or NULL when the cloud answered without one. */
static const cJSON *payload_data(const cJSON *result, uint32_t *expiration)
{
    *expiration = 0;
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(result, "data");
    if (!cJSON_IsObject(data) || cJSON_GetArraySize(data) == 0) return NULL;
    const cJSON *exp = cJSON_GetObjectItemCaseSensitive(result, "expiration");
    if (cJSON_IsNumber(exp) && exp->valuedouble > 0 && exp->valuedouble <= UINT32_MAX) {
        *expiration = (uint32_t)exp->valuedouble;
    }
    return data;
}

/* Reads one code as an integer. Absence is normal and silent; a present but
 * unusable value is a cloud-side shape change and is worth a warning. */
static bool take_int(const cJSON *data, const char *key, int32_t *out)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(data, key);
    if (!v) return false;
    if (cJSON_IsNumber(v)) {
        if (!isfinite(v->valuedouble) || floor(v->valuedouble) != v->valuedouble ||
            v->valuedouble < INT32_MIN || v->valuedouble > INT32_MAX) {
            log_tag_warn("weather", "%s is not an int32", key);
            return false;
        }
        *out = (int32_t)v->valuedouble;
        return true;
    }
    /* w.conditionNum arrives as a string ("121"); accept it anywhere. */
    if (cJSON_IsString(v) && v->valuestring && v->valuestring[0]) {
        char *end = NULL;
        long parsed = strtol(v->valuestring, &end, 10);
        if (end && *end == '\0' && parsed >= INT32_MIN && parsed <= INT32_MAX) {
            *out = (int32_t)parsed;
            return true;
        }
    }
    log_tag_warn("weather", "%s is not an integer", key);
    return false;
}

/* Absent and empty leave the field empty silently; a wrong type or an overlong
 * value is a cloud-side shape change and is worth a warning. */
static bool take_text(const cJSON *data, const char *key, char *out, size_t cap)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(data, key);
    out[0] = '\0';
    if (!v || cJSON_IsNull(v)) return false;
    if (!cJSON_IsString(v) || !v->valuestring) {
        log_tag_warn("weather", "%s is not a string", key);
        return false;
    }
    if (!v->valuestring[0]) return false;
    if (strlen(v->valuestring) >= cap) {
        log_tag_warn("weather", "%s ignored (longer than %u bytes)",
                     key, (unsigned)cap - 1);
        return false;
    }
    strcpy(out, v->valuestring);
    return true;
}

static void parse_location(const cJSON *data, tuya_weather_location_t *location)
{
    /* Each field is a string: take_text leaves "" when the code is absent, so
     * there is nothing to track beyond the copy. */
    take_text(data, "c.city", location->city, sizeof(location->city));
    take_text(data, "c.area", location->area, sizeof(location->area));
    take_text(data, "c.adRegionCode", location->ad_region_code,
              sizeof(location->ad_region_code));
}

static void parse_current(const cJSON *data, tuya_weather_current_t *out,
                          tuya_weather_location_t *location)
{
    uint32_t bits = 0;
#define CURRENT_INT(bit, member, code) \
    do { if (take_int(data, code, &out->member)) bits |= (bit); } while (0)
    CURRENT_INT(TUYA_WEATHER_CURRENT_TEMPERATURE, temperature, "w.temp");
    CURRENT_INT(TUYA_WEATHER_CURRENT_REAL_FEEL,   real_feel,   "w.realFeel");
    CURRENT_INT(TUYA_WEATHER_CURRENT_HUMIDITY,    humidity,    "w.humidity");
    CURRENT_INT(TUYA_WEATHER_CURRENT_CONDITION,   condition,   "w.conditionNum");
    CURRENT_INT(TUYA_WEATHER_CURRENT_PRESSURE,    pressure,    "w.pressure");
    CURRENT_INT(TUYA_WEATHER_CURRENT_UVI,         uvi,         "w.uvi");
    CURRENT_INT(TUYA_WEATHER_CURRENT_WIND_LEVEL,  wind_level,  "w.windLevel");
    CURRENT_INT(TUYA_WEATHER_CURRENT_AQI,           aqi,           "w.aqi");
    CURRENT_INT(TUYA_WEATHER_CURRENT_QUALITY_LEVEL, quality_level, "w.qualityLevel");
    CURRENT_INT(TUYA_WEATHER_CURRENT_PM25,          pm25,          "w.pm25");
    CURRENT_INT(TUYA_WEATHER_CURRENT_PM10,          pm10,          "w.pm10");
    CURRENT_INT(TUYA_WEATHER_CURRENT_O3,            o3,            "w.o3");
    CURRENT_INT(TUYA_WEATHER_CURRENT_NO2,           no2,           "w.no2");
    CURRENT_INT(TUYA_WEATHER_CURRENT_CO,            co,            "w.co");
    CURRENT_INT(TUYA_WEATHER_CURRENT_SO2,           so2,           "w.so2");
#undef CURRENT_INT

#define CURRENT_TEXT(bit, member, code) \
    do { if (take_text(data, code, out->member, sizeof(out->member))) bits |= (bit); } while (0)
    CURRENT_TEXT(TUYA_WEATHER_CURRENT_WIND_SPEED, wind_speed, "w.windSpeed");
    CURRENT_TEXT(TUYA_WEATHER_CURRENT_WIND_DIR,   wind_dir,   "w.windDir");
    CURRENT_TEXT(TUYA_WEATHER_CURRENT_SUNRISE,    sunrise,    "w.sunrise");
    CURRENT_TEXT(TUYA_WEATHER_CURRENT_SUNSET,     sunset,     "w.sunset");
#undef CURRENT_TEXT

    if (location) parse_location(data, location);
    out->present = bits;
}

/* Builds "<code>.<index>" into key and returns it, so each field reads as one
 * take_* call with a literal code. */
static const char *day_key(char *key, size_t cap, const char *code, unsigned index)
{
    snprintf(key, cap, "%s.%u", code, index);
    return key;
}

static void parse_day(const cJSON *data, unsigned index, tuya_weather_day_t *day)
{
    char key[32];
    uint32_t bits = 0;
#define DAY_INT(bit, member, code) \
    do { if (take_int(data, day_key(key, sizeof(key), code, index), &day->member)) \
             bits |= (bit); } while (0)
    DAY_INT(TUYA_WEATHER_DAY_TEMPERATURE, temperature, "w.temp");
    DAY_INT(TUYA_WEATHER_DAY_REAL_FEEL,   real_feel,   "w.realFeel");
    DAY_INT(TUYA_WEATHER_DAY_HIGH,        high,        "w.thigh");
    DAY_INT(TUYA_WEATHER_DAY_LOW,         low,         "w.tlow");
    DAY_INT(TUYA_WEATHER_DAY_CONDITION,   condition,   "w.conditionNum");
    DAY_INT(TUYA_WEATHER_DAY_HUMIDITY,    humidity,    "w.humidity");
    DAY_INT(TUYA_WEATHER_DAY_PRESSURE,    pressure,    "w.pressure");
    DAY_INT(TUYA_WEATHER_DAY_UVI,         uvi,         "w.uvi");
    DAY_INT(TUYA_WEATHER_DAY_WIND_LEVEL,  wind_level,  "w.windLevel");
#undef DAY_INT

#define DAY_TEXT(bit, member, code) \
    do { if (take_text(data, day_key(key, sizeof(key), code, index), day->member, \
                       sizeof(day->member))) bits |= (bit); } while (0)
    DAY_TEXT(TUYA_WEATHER_DAY_WIND_SPEED, wind_speed, "w.windSpeed");
    DAY_TEXT(TUYA_WEATHER_DAY_WIND_DIR,   wind_dir,   "w.windDir");
    DAY_TEXT(TUYA_WEATHER_DAY_SUNRISE,    sunrise,    "w.sunrise");
    DAY_TEXT(TUYA_WEATHER_DAY_SUNSET,     sunset,     "w.sunset");
#undef DAY_TEXT

    day->present = bits;
}

/* Shared argument check for both entry points. Clears the optional rejection
 * and rejects unusable arguments. Credentials and the UTC clock are
 * iot_atop_call_json()'s to validate; here only the pointer must be safe to
 * dereference. */
static int validate_request(iot_client_t *client, tuya_weather_time_t time_mode,
                            iot_atop_rejection_t *rejection)
{
    if (rejection) memset(rejection, 0, sizeof(*rejection));
    if (!time_mode_valid(time_mode)) return OPRT_INVALID_PARAMETER;
    if (!client || !client->pal) return OPRT_INVALID_PARAMETER;
    return OPRT_OK;
}

int tuya_weather_get_current(iot_client_t *client,
                             tuya_weather_time_t time_mode,
                             tuya_weather_current_t *out,
                             tuya_weather_location_t *location,
                             iot_atop_rejection_t *rejection)
{
    if (!out) {
        if (rejection) memset(rejection, 0, sizeof(*rejection));
        return OPRT_INVALID_PARAMETER;
    }
    memset(out, 0, sizeof(*out));
    if (location) memset(location, 0, sizeof(*location));
    int rc = validate_request(client, time_mode, rejection);
    if (rc != OPRT_OK) return rc;

    cJSON *result = NULL;
    rc = weather_request(client, CURRENT_CODES, location != NULL,
                         time_mode, 0, &result, rejection);
    if (rc == OPRT_OK) {
        uint32_t expiration = 0;
        const cJSON *data = payload_data(result, &expiration);
        if (!data) {
            rc = OPRT_INVALID_RESULT;
        } else {
            parse_current(data, out, location);
            out->expiration_minutes = expiration;
        }
    }
    cJSON_Delete(result);
    if (rc != OPRT_OK) {
        memset(out, 0, sizeof(*out));
        if (location) memset(location, 0, sizeof(*location));
    }
    return rc;
}

int tuya_weather_get_forecast(iot_client_t *client,
                              uint8_t days, tuya_weather_time_t time_mode,
                              tuya_weather_forecast_t *out,
                              tuya_weather_location_t *location,
                              iot_atop_rejection_t *rejection)
{
    if (!out) {
        if (rejection) memset(rejection, 0, sizeof(*rejection));
        return OPRT_INVALID_PARAMETER;
    }
    memset(out, 0, sizeof(*out));
    if (location) memset(location, 0, sizeof(*location));
    int rc = validate_request(client, time_mode, rejection);
    if (rc != OPRT_OK) return rc;
    if (days == 0) return OPRT_INVALID_PARAMETER;
    if (days > TUYA_WEATHER_MAX_FORECAST_DAYS) {
        log_tag_warn("weather", "%u days clamped to %u", (unsigned)days,
                     (unsigned)TUYA_WEATHER_MAX_FORECAST_DAYS);
        days = TUYA_WEATHER_MAX_FORECAST_DAYS;
    }

    cJSON *result = NULL;
    rc = weather_request(client, FORECAST_CODES, location != NULL,
                         time_mode, days, &result, rejection);
    if (rc == OPRT_OK) {
        uint32_t expiration = 0;
        const cJSON *data = payload_data(result, &expiration);
        if (!data) {
            rc = OPRT_INVALID_RESULT;
        } else {
            for (unsigned i = 0; i < days; ++i) parse_day(data, i, &out->days[i]);
            if (location) parse_location(data, location);
            out->day_count = days;
            out->expiration_minutes = expiration;
        }
    }
    cJSON_Delete(result);
    if (rc != OPRT_OK) {
        memset(out, 0, sizeof(*out));
        if (location) memset(location, 0, sizeof(*location));
    }
    return rc;
}
