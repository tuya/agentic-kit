/* Device dynamic-configuration contract tests. The ATOP boundary is faked; the
 * generic call's encryption/TLS/envelope behavior stays covered by
 * iot_atop_call_test. Fixtures follow the documented
 * tuya.device.dynamic.config.get/ack v2.0 shape. */
#include "tuya_dynamic_config.h"
#include "iot_atop.h"
#include "cJSON.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int calls, live, fail_after = -1, ack_calls;
static int response_rc;
static const char *response_json;
static cJSON *request_body;
static char last_api[96];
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
/* Any value is fine here: the dynamic-config service never reads the clock. */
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
    snprintf(last_api, sizeof(last_api), "%s#%s", api_name, version);

    if (strcmp(version, "2.0")) return OPRT_INVALID_PARAMETER;
    if (!strcmp(api_name, "tuya.device.dynamic.config.ack")) {
        ++ack_calls;
        return response_rc;          /* the ack answers no payload */
    }
    if (strcmp(api_name, "tuya.device.dynamic.config.get")) {
        return OPRT_INVALID_PARAMETER;
    }
    if (response_rc == OPRT_ATOP_BUSINESS_ERROR) {
        strcpy(response->error_code, "SYSTEM_ERROR");
        strcpy(response->error_msg, "service unavailable");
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

/* A field of the last request body, when it is a string. */
static const char *body_str(const char *key)
{
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(request_body, key);
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

/* Everything below is the v2.0 envelope: one entry per requested type. The
 * server also force-appends rateRule, so a real answer carries it too. */
#define ENTRY(inner) "{\"timezone\":" inner ",\"rateRule\":null}"

/* Documented example: a US location, standard offset -05:00, two DST windows,
 * a config that still needs acknowledging. */
static const char *FULL_JSON = ENTRY(
    "{\"config\":{"
    "\"dstIntervals\":[[1805007600,1825567200],[1836457200,1857016800]],"
    "\"stdTimeZone\":\"-05:00\"},"
    "\"ackId\":\"0-0\",\"time\":1795156835,\"validTime\":1800}");

/* Incremental: an unchanged config is omitted along with its ack id. */
static const char *TIME_ONLY_JSON = ENTRY(
    "{\"config\":{},\"time\":1795156835,\"validTime\":1800}");

/* A region with no daylight saving: config present, dstIntervals empty. */
static const char *NO_DST_JSON = ENTRY(
    "{\"config\":{\"dstIntervals\":[],\"stdTimeZone\":\"+08:00\"},"
    "\"ackId\":\"12\",\"time\":1795156835,\"validTime\":1800}");

static int arguments_and_no_call(void)
{
    tuya_dynamic_config_time_t s;
    int before = calls;
    CHECK(tuya_dynamic_config_time_get(NULL, &s, NULL) == OPRT_INVALID_PARAMETER);
    CHECK(tuya_dynamic_config_time_get(&iot, NULL, NULL) == OPRT_INVALID_PARAMETER);

    memset(&s, 0, sizeof(s));
    CHECK(tuya_dynamic_config_time_ack(NULL, &s, NULL) == OPRT_INVALID_PARAMETER);
    CHECK(tuya_dynamic_config_time_ack(&iot, NULL, NULL) == OPRT_INVALID_PARAMETER);
    /* Nothing to acknowledge is a caller mistake, not a request to send. */
    CHECK(tuya_dynamic_config_time_ack(&iot, &s, NULL) == OPRT_INVALID_PARAMETER);
    CHECK(calls == before);
    return 0;
}

static int request_carries_type_list_as_text(void)
{
    response(FULL_JSON);
    tuya_dynamic_config_time_t s;
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_OK);

    /* The contract declares `type` STRING and the server runs parseArray over
     * it, so the array must arrive serialized inside a JSON string. */
    const char *type = body_str("type");
    CHECK(type != NULL);
    CHECK(strcmp(type, "[\"timezone\"]") == 0);
    return 0;
}

static int full_result_parses(void)
{
    response(FULL_JSON);
    tuya_dynamic_config_time_t s;
    iot_atop_rejection_t rej;
    memset(&rej, 0x5a, sizeof(rej));
    CHECK(tuya_dynamic_config_time_get(&iot, &s, &rej) == OPRT_OK);
    CHECK(rej.code[0] == '\0' && rej.msg[0] == '\0');

    CHECK(s.server_utc == 1795156835);
    CHECK(strcmp(s.ack_id, "0-0") == 0);
    CHECK(s.timezone_present);
    CHECK(s.timezone.std_offset_seconds == -5 * 3600);
    CHECK(s.timezone.dst_count == 2);
    CHECK(s.timezone.dst[0].start == 1805007600 && s.timezone.dst[0].end == 1825567200);
    CHECK(s.timezone.dst[1].start == 1836457200 && s.timezone.dst[1].end == 1857016800);
    return 0;
}

static int incremental_config_is_absent_not_error(void)
{
    response(TIME_ONLY_JSON);
    tuya_dynamic_config_time_t s;
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.server_utc == 1795156835);
    /* Unchanged config omitted: no rule, no ack id, still OK. */
    CHECK(!s.timezone_present);
    CHECK(s.ack_id[0] == '\0');
    CHECK(s.timezone.std_offset_seconds == 0 && s.timezone.dst_count == 0);
    return 0;
}

static int no_dst_region(void)
{
    response(NO_DST_JSON);
    tuya_dynamic_config_time_t s;
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.timezone_present);                       /* config WAS sent */
    CHECK(strcmp(s.ack_id, "12") == 0);
    CHECK(s.timezone.std_offset_seconds == 8 * 3600);
    CHECK(s.timezone.dst_count == 0);                /* empty array => no DST */
    return 0;
}

static int missing_time_is_invalid_result(void)
{
    tuya_dynamic_config_time_t s;

    /* No timezone entry at all: an older/flat answer is not usable here. */
    response("{\"config\":{\"stdTimeZone\":\"+08:00\"},\"time\":1795156835}");
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_INVALID_RESULT);
    CHECK(s.server_utc == 0 && !s.timezone_present && s.ack_id[0] == '\0');

    response(ENTRY("{\"config\":{},\"validTime\":1800}"));
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_INVALID_RESULT);
    CHECK(s.server_utc == 0);

    /* `time` present but not an integer is equally unusable. */
    response(ENTRY("{\"time\":\"soon\"}"));
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_INVALID_RESULT);

    response(ENTRY("{\"time\":1795156835.5}"));
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_INVALID_RESULT);

    response(NULL);   /* success == true with no result at all */
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_INVALID_RESULT);
    return 0;
}

static int malformed_timezone_leaves_rule_absent(void)
{
    tuya_dynamic_config_time_t s;

    /* time is fine, so the call succeeds; a bad offset just drops the rule,
     * and with it the ack id (there is nothing to acknowledge). */
    response(ENTRY("{\"config\":{\"stdTimeZone\":\"-5\"},"
                   "\"ackId\":\"0-0\",\"time\":1795156835}"));
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.server_utc == 1795156835);
    CHECK(!s.timezone_present);
    CHECK(strcmp(s.ack_id, "0-0") == 0);   /* reported; the app just stores nothing */

    /* stdTimeZone out of the real offset range is rejected too. */
    response(ENTRY("{\"config\":{\"stdTimeZone\":\"+15:00\"},\"time\":1795156835}"));
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(!s.timezone_present);
    CHECK(s.ack_id[0] == '\0');
    return 0;
}

static int unusable_ack_id_is_reported_empty(void)
{
    tuya_dynamic_config_time_t s;

    response(ENTRY("{\"config\":{\"stdTimeZone\":\"+08:00\"},"
                   "\"ackId\":12,\"time\":1795156835}"));
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.timezone_present);
    CHECK(s.ack_id[0] == '\0');   /* not a string: nothing safe to send back */

    /* Overlong ids are dropped rather than truncated into a different id. */
    response(ENTRY("{\"config\":{\"stdTimeZone\":\"+08:00\"},"
                   "\"ackId\":\"000000000000000000000000000000000000\","
                   "\"time\":1795156835}"));
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.timezone_present);
    CHECK(s.ack_id[0] == '\0');
    return 0;
}

static int sparse_dst_intervals(void)
{
    tuya_dynamic_config_time_t s;

    /* A malformed pair is skipped; the valid one still lands, so dst_count
     * counts what parsed, not what the array held. */
    response(ENTRY("{\"config\":{\"stdTimeZone\":\"+00:00\","
                   "\"dstIntervals\":[[1805007600,1825567200],[1836457200]]},"
                   "\"ackId\":\"0-0\",\"time\":1795156835}"));
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.timezone_present);
    CHECK(s.timezone.std_offset_seconds == 0);
    CHECK(s.timezone.dst_count == 1);
    CHECK(s.timezone.dst[0].start == 1805007600);
    return 0;
}

/* cJSON keeps every JSON number as a double, so an epoch is converted through
 * valuedouble. A fractional endpoint is not the whole-seconds value the cloud
 * sends, and must drop the window rather than round it. */
static int fractional_dst_endpoints_are_dropped(void)
{
    tuya_dynamic_config_time_t s;

    response(ENTRY("{\"config\":{\"stdTimeZone\":\"+00:00\","
                   "\"dstIntervals\":[[1805007600.5,1825567200],"
                   "[1836457200,1857016800.25],"
                   "[1900000000,1910000000]]},"
                   "\"ackId\":\"0-0\",\"time\":1795156835}"));
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.timezone_present);
    CHECK(s.timezone.dst_count == 1);            /* only the whole-second pair */
    CHECK(s.timezone.dst[0].start == 1900000000);
    CHECK(s.timezone.dst[0].end == 1910000000);
    return 0;
}

/* The conversion also guards the int64 range. 1e19 is integral as a double but
 * past INT64_MAX; both endpoints are rejected and nothing is truncated into a
 * plausible-looking but wrong instant. */
static int out_of_range_dst_endpoints_are_dropped(void)
{
    tuya_dynamic_config_time_t s;

    response(ENTRY("{\"config\":{\"stdTimeZone\":\"+00:00\","
                   "\"dstIntervals\":[[1e19,1910000000],"
                   "[1900000000,1e19],"
                   "[-1e19,1910000000]]},"
                   "\"ackId\":\"0-0\",\"time\":1795156835}"));
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.timezone_present);
    CHECK(s.timezone.dst_count == 0);
    return 0;
}

static int excess_dst_intervals_clamped(void)
{
    char json[1024];
    int off = snprintf(json, sizeof(json), "{\"timezone\":{\"config\":{"
                       "\"stdTimeZone\":\"+00:00\",\"dstIntervals\":[");
    for (int i = 0; i < TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS + 3; ++i) {
        off += snprintf(json + off, sizeof(json) - off, "%s[%d,%d]",
                        i ? "," : "", 1000 + i * 2, 1001 + i * 2);
    }
    snprintf(json + off, sizeof(json) - off,
             "]},\"ackId\":\"0-0\",\"time\":1795156835},\"rateRule\":null}");

    response(json);
    tuya_dynamic_config_time_t s;
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.timezone_present);
    CHECK(s.timezone.dst_count == TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS);   /* nearest kept */
    CHECK(s.timezone.dst[0].start == 1000);
    return 0;
}

static int rejection_and_transport_errors(void)
{
    tuya_dynamic_config_time_t s;
    iot_atop_rejection_t rej;

    response_rc = OPRT_ATOP_BUSINESS_ERROR;
    response_json = NULL;
    CHECK(tuya_dynamic_config_time_get(&iot, &s, &rej) == OPRT_ATOP_BUSINESS_ERROR);
    CHECK(strcmp(rej.code, "SYSTEM_ERROR") == 0);
    CHECK(s.server_utc == 0 && !s.timezone_present && s.ack_id[0] == '\0');

    response_rc = OPRT_COMMUNICATION_ERROR;
    response_json = NULL;
    CHECK(tuya_dynamic_config_time_get(&iot, &s, NULL) == OPRT_COMMUNICATION_ERROR);
    CHECK(s.server_utc == 0);

    /* The ack reports the same transport failures and keeps its rejection. */
    CHECK(s.ack_id[0] == '\0');
    s.ack_id[0] = 'x';      /* force a request so the fake is reached */
    s.ack_id[1] = '\0';
    CHECK(tuya_dynamic_config_time_ack(&iot, &s, &rej) == OPRT_COMMUNICATION_ERROR);
    CHECK(rej.code[0] == '\0');   /* transport errors carry no cloud code */
    return 0;
}

static int ack_request_shape(void)
{
    response(NULL);
    tuya_dynamic_config_time_t s;
    memset(&s, 0, sizeof(s));
    strcpy(s.ack_id, "0-0");

    int before = ack_calls;
    CHECK(tuya_dynamic_config_time_ack(&iot, &s, NULL) == OPRT_OK);
    CHECK(ack_calls == before + 1);
    CHECK(strcmp(last_api, "tuya.device.dynamic.config.ack#2.0") == 0);

    /* ackList is a JSON array serialized into a string, like `type`. */
    const char *text = body_str("ackList");
    CHECK(text != NULL);
    cJSON *list = cJSON_Parse(text);
    CHECK(list != NULL && cJSON_IsArray(list) && cJSON_GetArraySize(list) == 1);
    const cJSON *item = cJSON_GetArrayItem(list, 0);
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(item, "type");
    const cJSON *ack = cJSON_GetObjectItemCaseSensitive(item, "ackId");
    int ok = cJSON_IsString(type) && strcmp(type->valuestring, "timezone") == 0 &&
             cJSON_IsString(ack) && strcmp(ack->valuestring, "0-0") == 0;
    cJSON_Delete(list);
    CHECK(ok);

    response_rc = OPRT_ATOP_BUSINESS_ERROR;
    CHECK(tuya_dynamic_config_time_ack(&iot, &s, NULL) == OPRT_ATOP_BUSINESS_ERROR);
    return 0;
}

static int allocation_failures_release_everything(void)
{
    response(FULL_JSON);
    cJSON_Delete(request_body);
    request_body = NULL;
    int baseline = live;
    bool succeeded = false;
    for (int n = 0; n < 400; ++n) {
        fail_after = n;
        tuya_dynamic_config_time_t s;
        int rc = tuya_dynamic_config_time_get(&iot, &s, NULL);
        fail_after = -1;
        CHECK(rc == OPRT_OK || rc == OPRT_MALLOC_FAILED || rc == OPRT_INVALID_RESULT);
        cJSON_Delete(request_body);
        request_body = NULL;
        CHECK(live == baseline);
        if (rc == OPRT_OK) {
            CHECK(s.server_utc == 1795156835 && s.timezone.dst_count == 2);
            succeeded = true;
            break;
        }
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
        request_carries_type_list_as_text,
        full_result_parses,
        incremental_config_is_absent_not_error,
        no_dst_region,
        missing_time_is_invalid_result,
        malformed_timezone_leaves_rule_absent,
        unusable_ack_id_is_reported_empty,
        sparse_dst_intervals,
        fractional_dst_endpoints_are_dropped,
        out_of_range_dst_endpoints_are_dropped,
        excess_dst_intervals_clamped,
        rejection_and_transport_errors,
        ack_request_shape,
        allocation_failures_release_everything,
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) failed += tests[i]();
    cJSON_Delete(request_body);
    if (live) { fprintf(stderr, "unreleased allocations: %d\n", live); ++failed; }
    printf("biz-client dynamic config: %zu cases, %d failed\n",
           sizeof(tests) / sizeof(tests[0]), failed);
    return failed ? 1 : 0;
}
