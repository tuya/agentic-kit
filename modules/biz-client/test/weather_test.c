/* Weather service contract tests. The ATOP boundary is faked; the generic
 * call's encryption/TLS/envelope behavior stays covered by iot_atop_call_test.
 * Fixtures are verbatim responses captured from a real device. */
#include "tuya_weather.h"
#include "iot_atop.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int calls, live, fail_after = -1;
static int response_rc;
static const char *response_json;
static cJSON *request_body;
static pal_t pal;
static iot_client_t iot;

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __func__, __LINE__, #x); return 1; } } while (0)

static void *allocate(size_t n)
{
    if (fail_after == 0) return NULL;
    if (fail_after > 0) --fail_after;
    void *p = malloc(n);
    if (p) ++live;
    return p;
}
static void release(void *p) { if (p) { --live; free(p); } }
/* Any value is fine here: weather never reads the clock itself. */
static uint64_t fixed_utc_ms(void) { return 1700000001000ULL; }

int iot_atop_call_json(iot_client_t *client, const char *api_name, const char *version,
                       cJSON *body, iot_atop_json_response_t *response)
{
    (void)client;
    ++calls;
    if (!response) {
        cJSON_Delete(body);
        return OPRT_INVALID_PARAMETER;
    }
    memset(response, 0, sizeof(*response));
    cJSON_Delete(request_body);
    request_body = body;
    if (strcmp(api_name, "thing.weather.get") || strcmp(version, "2.0")) {
        return OPRT_INVALID_PARAMETER;
    }
    if (response_rc == OPRT_ATOP_BUSINESS_ERROR) {
        strcpy(response->error_code, "WEATHER_NOT_OPEN");
        strcpy(response->error_msg, "service not purchased");
    }
    if (response_json) {
        response->result = cJSON_ParseWithOpts(response_json, NULL, 1);
        if (!response->result) return OPRT_INVALID_RESULT;
    }
    return response_rc;
}

void iot_atop_json_response_free(iot_atop_json_response_t *response)
{
    if (!response) return;
    cJSON_Delete(response->result);
    memset(response, 0, sizeof(*response));
}

static void response(const char *json) { response_rc = OPRT_OK; response_json = json; }

static bool has_code(const char *code)
{
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(request_body, "codes");
    const cJSON *v = NULL;
    if (!cJSON_IsArray(list)) return false;
    cJSON_ArrayForEach(v, list) {
        if (cJSON_IsString(v) && strcmp(v->valuestring, code) == 0) return true;
    }
    return false;
}

static size_t code_count(void)
{
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(request_body, "codes");
    return cJSON_IsArray(list) ? (size_t)cJSON_GetArraySize(list) : 0;
}

static const char *CURRENT_JSON =
    "{\"data\":{"
    "\"w.temp\":9,\"w.realFeel\":6,\"w.windLevel\":3,\"w.humidity\":84,"
    "\"w.conditionNum\":\"121\",\"w.pressure\":1023,\"w.uvi\":0,"
    "\"w.windDir\":\"W\",\"w.windSpeed\":\"3.9\","
    "\"w.sunrise\":\"2026-12-07 22:40\",\"w.sunset\":\"2026-12-08 08:51\","
    "\"w.aqi\":23,\"w.qualityLevel\":2,\"w.pm25\":16,\"w.pm10\":23,"
    "\"w.o3\":53,\"w.no2\":19,\"w.co\":0,\"w.so2\":6,"
    "\"c.area\":\"黄浦区\",\"c.coordinate\":\"31.2193,121.4819\","
    "\"c.city\":\"上海\",\"c.adRegionCode\":\"310101\"},"
    "\"expiration\":18}";

static const char *FORECAST_JSON =
    "{\"data\":{"
    "\"w.temp.0\":10,\"w.humidity.0\":85,\"w.conditionNum.0\":\"122\","
    "\"w.pressure.0\":1022,\"w.uvi.0\":1,\"w.windDir.0\":\"NW\","
    "\"w.windSpeed.0\":\"1.8\",\"w.sunrise.0\":\"2026-12-08 06:40\","
    "\"w.sunset.0\":\"2026-12-08 16:51\","
    "\"w.temp.1\":9,\"w.humidity.1\":72,\"w.conditionNum.1\":\"132\","
    "\"w.uvi.1\":1,\"w.windDir.1\":\"N\",\"w.windSpeed.1\":\"2.0\","
    "\"w.sunrise.1\":\"2026-12-09 06:40\",\"w.sunset.1\":\"2026-12-09 16:51\","
    "\"w.temp.2\":8,\"w.humidity.2\":58,\"w.conditionNum.2\":\"119\","
    "\"w.uvi.2\":4,\"w.windDir.2\":\"NNW\",\"w.windSpeed.2\":\"2.5\","
    "\"w.sunrise.2\":\"2026-12-10 06:41\",\"w.sunset.2\":\"2026-12-10 16:51\","
    "\"c.area\":\"黄浦区\",\"c.city\":\"上海\",\"c.adRegionCode\":\"310101\"},"
    "\"expiration\":5}";

static int arguments_and_no_call(void)
{
    tuya_weather_current_response_t current = {0};
    tuya_weather_forecast_response_t forecast = {0};
    int before = calls;

    CHECK(tuya_weather_get_current(NULL, TUYA_WEATHER_TIME_LOCAL, true, &current) == OPRT_INVALID_PARAMETER);
    CHECK(tuya_weather_get_current(&iot, TUYA_WEATHER_TIME_LOCAL, true, NULL) == OPRT_INVALID_PARAMETER);
    CHECK(tuya_weather_get_current(&iot, (tuya_weather_time_t)7, true, &current) == OPRT_INVALID_PARAMETER);
    CHECK(tuya_weather_get_forecast(&iot, 1, TUYA_WEATHER_TIME_LOCAL, true, NULL) == OPRT_INVALID_PARAMETER);
    CHECK(tuya_weather_get_forecast(&iot, 0, TUYA_WEATHER_TIME_LOCAL, true, &forecast) == OPRT_INVALID_PARAMETER);
    CHECK(tuya_weather_get_forecast(NULL, 1, TUYA_WEATHER_TIME_LOCAL, true, &forecast) == OPRT_INVALID_PARAMETER);
    CHECK(calls == before);
    CHECK(forecast.forecast.day_count == 0);
    return 0;
}

static int current_parses_every_field(void)
{
    response(CURRENT_JSON);
    tuya_weather_current_response_t response = {0};
    CHECK(tuya_weather_get_current(&iot, TUYA_WEATHER_TIME_GMT, true, &response) == OPRT_OK);
    const tuya_weather_current_t *c = &response.current;
    const tuya_weather_location_t *loc = &response.location;
    CHECK(response.rejection.code[0] == '\0' && response.rejection.msg[0] == '\0');

    CHECK(c->present == UINT32_C(0x7FFFF));
    CHECK(c->temperature == 9);
    CHECK(c->real_feel == 6);
    CHECK(c->humidity == 84);
    CHECK(c->condition == TUYA_WEATHER_CONDITION_FOG);   /* arrived as the string "121" */
    CHECK(c->pressure == 1023);
    CHECK(c->uvi == 0);           /* 0 is a value, not an absence */
    CHECK(c->wind_level == 3);
    CHECK(strcmp(c->wind_speed, "3.9") == 0);
    CHECK(strcmp(c->wind_dir, "W") == 0);
    CHECK(strcmp(c->sunrise, "2026-12-07 22:40") == 0);
    CHECK(strcmp(c->sunset, "2026-12-08 08:51") == 0);
    CHECK(c->aqi == 23 && c->quality_level == 2 && c->pm25 == 16 && c->pm10 == 23);
    CHECK(c->o3 == 53 && c->no2 == 19 && c->co == 0 && c->so2 == 6);
    CHECK(c->expiration_minutes == 18);

    CHECK(loc->city[0] && loc->area[0] && loc->ad_region_code[0]);
    CHECK(strcmp(loc->city, "上海") == 0);
    CHECK(strcmp(loc->area, "黄浦区") == 0);
    CHECK(strcmp(loc->ad_region_code, "310101") == 0);

    /* Request shape: air quality rides along, one time modifier, no series. */
    CHECK(code_count() == 19 + 3 + 1);
    CHECK(has_code("w.temp") && has_code("w.aqi") && has_code("c.city"));
    CHECK(has_code("t.unix") && !has_code("t.local"));
    CHECK(!has_code("w.date.3"));
    return 0;
}

static int current_without_location_omits_codes(void)
{
    response(CURRENT_JSON);
    tuya_weather_current_response_t response = {0};
    CHECK(tuya_weather_get_current(&iot, TUYA_WEATHER_TIME_LOCAL, false, &response) == OPRT_OK);
    CHECK(response.current.temperature == 9);          /* the snapshot is still complete */
    CHECK(response.current.present == UINT32_C(0x7FFFF));
    /* include_location=false keeps the c.* codes off the wire entirely. */
    CHECK(!has_code("c.city") && !has_code("c.area") && !has_code("c.adRegionCode"));
    CHECK(code_count() == 19 + 1);
    return 0;
}

static int current_sparse_and_malformed(void)
{
    /* Wrong types and an overlong string leave their bits clear; the rest of
     * the snapshot still parses, and an absent code logs nothing. */
    response("{\"data\":{\"w.temp\":\"nope\",\"w.humidity\":9.5,"
             "\"w.pressure\":1013,\"w.windDir\":\"NNWXNNWX\","
             "\"w.sunrise\":\"\",\"w.uvi\":\"3\","
             "\"w.aqi\":\"99999999999999999999\","
             "\"w.co\":\"-99999999999999999999\","
             "\"w.pm25\":\"2147483648\"},\"expiration\":4}");
    tuya_weather_current_response_t response = {0};
    CHECK(tuya_weather_get_current(&iot, TUYA_WEATHER_TIME_LOCAL, false, &response) == OPRT_OK);
    const tuya_weather_current_t *c = &response.current;
    CHECK(!(c->present & TUYA_WEATHER_CURRENT_TEMPERATURE));
    CHECK(!(c->present & TUYA_WEATHER_CURRENT_HUMIDITY));
    CHECK(!(c->present & TUYA_WEATHER_CURRENT_WIND_DIR));
    CHECK(!(c->present & TUYA_WEATHER_CURRENT_SUNRISE));
    CHECK(!(c->present & TUYA_WEATHER_CURRENT_AQI));
    CHECK(!(c->present & TUYA_WEATHER_CURRENT_CO));
    CHECK(!(c->present & TUYA_WEATHER_CURRENT_PM25));
    CHECK(c->present & TUYA_WEATHER_CURRENT_PRESSURE);
    CHECK(c->pressure == 1013);
    CHECK(c->present & TUYA_WEATHER_CURRENT_UVI);   /* numeric string accepted */
    CHECK(c->uvi == 3);
    CHECK(c->wind_dir[0] == '\0');
    CHECK(c->expiration_minutes == 4);
    CHECK(has_code("t.local") && !has_code("t.unix"));
    return 0;
}

static int empty_payload_is_invalid_result(void)
{
    tuya_weather_current_response_t current = {0};
    tuya_weather_forecast_response_t forecast = {0};

    response("{\"data\":{},\"expiration\":5}");
    CHECK(tuya_weather_get_current(&iot, TUYA_WEATHER_TIME_LOCAL, true, &current) == OPRT_INVALID_RESULT);
    CHECK(current.current.present == 0 && current.current.expiration_minutes == 0);
    CHECK(current.location.city[0] == '\0');

    response("{\"expiration\":5}");
    CHECK(tuya_weather_get_current(&iot, TUYA_WEATHER_TIME_LOCAL, false, &current) == OPRT_INVALID_RESULT);

    response("{\"data\":[]}");
    CHECK(tuya_weather_get_forecast(&iot, 3, TUYA_WEATHER_TIME_LOCAL, false, &forecast) == OPRT_INVALID_RESULT);
    CHECK(forecast.forecast.day_count == 0);

    /* success == true with no result at all. */
    response(NULL);
    CHECK(tuya_weather_get_forecast(&iot, 3, TUYA_WEATHER_TIME_LOCAL, true, &forecast) == OPRT_INVALID_RESULT);
    CHECK(forecast.location.city[0] == '\0');
    return 0;
}

static int rejection_and_transport_errors(void)
{
    response(CURRENT_JSON);
    tuya_weather_current_response_t current = {0};
    CHECK(tuya_weather_get_current(&iot, TUYA_WEATHER_TIME_GMT, true, &current) == OPRT_OK);
    CHECK(current.current.temperature == 9);

    response_rc = OPRT_ATOP_BUSINESS_ERROR;
    response_json = NULL;
    CHECK(tuya_weather_get_current(&iot, TUYA_WEATHER_TIME_GMT, true, &current) == OPRT_ATOP_BUSINESS_ERROR);
    CHECK(strcmp(current.rejection.code, "WEATHER_NOT_OPEN") == 0);
    CHECK(current.current.present == 0 && current.current.temperature == 0);
    CHECK(current.location.city[0] == '\0');

    response_rc = OPRT_COMMUNICATION_ERROR;
    tuya_weather_forecast_response_t forecast = {0};
    CHECK(tuya_weather_get_forecast(&iot, 3, TUYA_WEATHER_TIME_LOCAL, false, &forecast) == OPRT_COMMUNICATION_ERROR);
    CHECK(forecast.forecast.day_count == 0);
    return 0;
}

static int forecast_parses_days(void)
{
    response(FORECAST_JSON);
    tuya_weather_forecast_response_t response = {0};
    CHECK(tuya_weather_get_forecast(&iot, 3, TUYA_WEATHER_TIME_LOCAL, true, &response) == OPRT_OK);
    const tuya_weather_forecast_t *f = &response.forecast;
    const tuya_weather_location_t *loc = &response.location;

    CHECK(f->day_count == 3);
    CHECK(f->expiration_minutes == 5);
    CHECK(f->days[0].present & TUYA_WEATHER_DAY_TEMPERATURE);
    CHECK(f->days[0].temperature == 10);
    CHECK(f->days[0].condition == TUYA_WEATHER_CONDITION_SHOWER);
    CHECK(f->days[0].pressure == 1022);
    CHECK(f->days[0].present & TUYA_WEATHER_DAY_PRESSURE);
    CHECK(strcmp(f->days[0].wind_dir, "NW") == 0);
    CHECK(strcmp(f->days[0].sunrise, "2026-12-08 06:40") == 0);

    /* Sparse series: pressure was returned for index 0 only. */
    CHECK(!(f->days[1].present & TUYA_WEATHER_DAY_PRESSURE));
    CHECK(f->days[1].present & TUYA_WEATHER_DAY_TEMPERATURE);
    CHECK(f->days[1].temperature == 9);
    CHECK(strcmp(f->days[2].wind_dir, "NNW") == 0);
    CHECK(strcmp(f->days[2].sunset, "2026-12-10 16:51") == 0);
    CHECK(f->days[2].condition == TUYA_WEATHER_CONDITION_MOSTLY_CLEAR);

    /* c.* is unaffected by w.date.N, so a forecast-only caller can still get it. */
    CHECK(loc->city[0] && loc->area[0] && loc->ad_region_code[0]);
    CHECK(strcmp(loc->city, "上海") == 0);

    CHECK(has_code("w.date.3"));
    CHECK(has_code("w.thigh") && has_code("w.sunrise") && has_code("c.city"));
    CHECK(has_code("t.local"));
    CHECK(!has_code("w.aqi"));
    return 0;
}

static int forecast_clamps_days(void)
{
    response(FORECAST_JSON);
    tuya_weather_forecast_response_t response = {0};
    CHECK(tuya_weather_get_forecast(&iot, TUYA_WEATHER_MAX_FORECAST_DAYS + 1,
                                    TUYA_WEATHER_TIME_GMT, false, &response) == OPRT_OK);
    const tuya_weather_forecast_t *f = &response.forecast;
    CHECK(f->day_count == TUYA_WEATHER_MAX_FORECAST_DAYS);
    char date_code[16];
    snprintf(date_code, sizeof(date_code), "w.date.%u",
             (unsigned)TUYA_WEATHER_MAX_FORECAST_DAYS);
    CHECK(has_code(date_code));
    CHECK(has_code("t.unix"));
    CHECK(!has_code("c.city"));     /* no location out-param, no c.* on the wire */

    /* Days the cloud did not answer stay empty without failing the call. */
    for (unsigned i = 3; i < TUYA_WEATHER_MAX_FORECAST_DAYS; ++i) {
        CHECK(f->days[i].present == 0);
    }
    return 0;
}

static int allocation_failures_release_everything(void)
{
    response(CURRENT_JSON);
    cJSON_Delete(request_body);
    request_body = NULL;
    int baseline = live;
    bool succeeded = false;
    for (int n = 0; n < 160; ++n) {
        fail_after = n;
        tuya_weather_current_response_t current = {0};
        int rc = tuya_weather_get_current(&iot, TUYA_WEATHER_TIME_LOCAL, true, &current);
        fail_after = -1;
        CHECK(rc == OPRT_OK || rc == OPRT_MALLOC_FAILED || rc == OPRT_INVALID_RESULT);
        cJSON_Delete(request_body);
        request_body = NULL;
        CHECK(live == baseline);
        if (rc == OPRT_OK) {
            CHECK(current.current.present == UINT32_C(0x7FFFF));
            CHECK(current.location.city[0] && current.location.area[0] &&
                  current.location.ad_region_code[0]);
            succeeded = true;
            break;
        }
    }
    CHECK(succeeded);

    baseline = live;
    succeeded = false;
    response(FORECAST_JSON);
    for (int n = 0; n < 260; ++n) {
        fail_after = n;
        tuya_weather_forecast_response_t forecast = {0};
        int rc = tuya_weather_get_forecast(&iot, 3, TUYA_WEATHER_TIME_LOCAL,
                                           false, &forecast);
        fail_after = -1;
        CHECK(rc == OPRT_OK || rc == OPRT_MALLOC_FAILED || rc == OPRT_INVALID_RESULT);
        cJSON_Delete(request_body);
        request_body = NULL;
        CHECK(live == baseline);
        if (rc == OPRT_OK) { succeeded = true; break; }
    }
    CHECK(succeeded);
    return 0;
}

int main(void)
{
    cJSON_Hooks hooks = {allocate, release};
    cJSON_InitHooks(&hooks);
    pal.malloc = allocate;
    pal.free = release;
    pal.wal_clock_time = fixed_utc_ms;
    iot.pal = &pal;

    int (*tests[])(void) = {
        arguments_and_no_call,
        current_parses_every_field,
        current_without_location_omits_codes,
        current_sparse_and_malformed,
        empty_payload_is_invalid_result,
        rejection_and_transport_errors,
        forecast_parses_days,
        forecast_clamps_days,
        allocation_failures_release_everything,
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) failed += tests[i]();
    cJSON_Delete(request_body);
    if (live) { fprintf(stderr, "unreleased allocations: %d\n", live); ++failed; }
    printf("biz-client weather: %zu cases, %d failed\n",
           sizeof(tests) / sizeof(tests[0]), failed);
    return failed ? 1 : 0;
}
