/* Device clock service contract tests. The ATOP boundary is faked; the generic
 * call's encryption/TLS/envelope behavior stays covered by iot_atop_call_test.
 * Fixtures follow the documented tuya.device.dynamic.config.get v1.0 shape. */
#include "tuya_time.h"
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
/* Any value is fine here: the time service never reads the clock itself. */
static uint64_t fixed_utc_ms(void) { return 1700000001000ULL; }

int iot_atop_call_json(iot_client_t *client, const char *api_name, const char *version,
                       cJSON *body, cJSON **out, iot_atop_rejection_t *rejection)
{
    (void)client;
    ++calls;
    if (out) *out = NULL;
    if (rejection) memset(rejection, 0, sizeof(*rejection));
    cJSON_Delete(request_body);
    request_body = body;
    if (strcmp(api_name, "tuya.device.dynamic.config.get") || strcmp(version, "1.0")) {
        return OPRT_INVALID_PARAMETER;
    }
    if (response_rc == OPRT_ATOP_BUSINESS_ERROR && rejection) {
        strcpy(rejection->code, "SYSTEM_ERROR");
        strcpy(rejection->msg, "service unavailable");
    }
    if (out && response_json) {
        *out = cJSON_ParseWithOpts(response_json, NULL, 1);
        if (!*out) return OPRT_INVALID_RESULT;
    }
    return response_rc;
}

static void response(const char *json) { response_rc = OPRT_OK; response_json = json; }

static size_t body_field_count(void)
{
    return cJSON_IsObject(request_body) ? (size_t)cJSON_GetArraySize(request_body) : 0;
}

/* Documented example: a US location, standard offset -05:00, two DST windows. */
static const char *FULL_JSON =
    "{\"config\":{"
    "\"dstIntervals\":[[1805007600,1825567200],[1836457200,1857016800]],"
    "\"stdTimeZone\":\"-05:00\"},"
    "\"time\":1795156835,\"validTime\":1800}";

/* Incremental: the cloud omits an unchanged config, leaving only time. */
static const char *TIME_ONLY_JSON = "{\"time\":1795156835,\"validTime\":1800}";

/* A region with no daylight saving: config present, dstIntervals empty. */
static const char *NO_DST_JSON =
    "{\"config\":{\"dstIntervals\":[],\"stdTimeZone\":\"+08:00\"},"
    "\"time\":1795156835,\"validTime\":1800}";

static int arguments_and_no_call(void)
{
    tuya_time_reference_t s;
    int before = calls;
    CHECK(tuya_time_reference_get(NULL, &s, NULL) == OPRT_INVALID_PARAMETER);
    CHECK(tuya_time_reference_get(&iot, NULL, NULL) == OPRT_INVALID_PARAMETER);
    CHECK(calls == before);
    return 0;
}

static int full_result_parses(void)
{
    response(FULL_JSON);
    tuya_time_reference_t s;
    iot_atop_rejection_t rej;
    memset(&rej, 0x5a, sizeof(rej));
    CHECK(tuya_time_reference_get(&iot, &s, &rej) == OPRT_OK);
    CHECK(rej.code[0] == '\0' && rej.msg[0] == '\0');

    CHECK(s.server_utc == 1795156835);
    CHECK(s.timezone_present);
    CHECK(s.timezone.std_offset_seconds == -5 * 3600);
    CHECK(s.timezone.dst_count == 2);
    CHECK(s.timezone.dst[0].start == 1805007600 && s.timezone.dst[0].end == 1825567200);
    CHECK(s.timezone.dst[1].start == 1836457200 && s.timezone.dst[1].end == 1857016800);

    /* Request body carries no fields of our own; the generic call adds `t`. */
    CHECK(body_field_count() == 0);
    return 0;
}

static int incremental_config_is_absent_not_error(void)
{
    response(TIME_ONLY_JSON);
    tuya_time_reference_t s;
    CHECK(tuya_time_reference_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.server_utc == 1795156835);
    /* Unchanged config omitted: present flag clear, rule zeroed, still OK. */
    CHECK(!s.timezone_present);
    CHECK(s.timezone.std_offset_seconds == 0 && s.timezone.dst_count == 0);
    return 0;
}

static int no_dst_region(void)
{
    response(NO_DST_JSON);
    tuya_time_reference_t s;
    CHECK(tuya_time_reference_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.timezone_present);                       /* config WAS sent */
    CHECK(s.timezone.std_offset_seconds == 8 * 3600);
    CHECK(s.timezone.dst_count == 0);                /* empty array => no DST */
    return 0;
}

static int missing_time_is_invalid_result(void)
{
    tuya_time_reference_t s;

    response("{\"config\":{\"stdTimeZone\":\"+08:00\"},\"validTime\":1800}");
    CHECK(tuya_time_reference_get(&iot, &s, NULL) == OPRT_INVALID_RESULT);
    CHECK(s.server_utc == 0 && !s.timezone_present);

    /* `time` present but not an integer is equally unusable. */
    response("{\"time\":\"soon\"}");
    CHECK(tuya_time_reference_get(&iot, &s, NULL) == OPRT_INVALID_RESULT);

    response("{\"time\":1795156835.5}");
    CHECK(tuya_time_reference_get(&iot, &s, NULL) == OPRT_INVALID_RESULT);

    response(NULL);   /* success == true with no result at all */
    CHECK(tuya_time_reference_get(&iot, &s, NULL) == OPRT_INVALID_RESULT);
    return 0;
}

static int malformed_timezone_leaves_rule_absent(void)
{
    tuya_time_reference_t s;

    /* time is fine, so the call succeeds; a bad offset just drops the rule. */
    response("{\"config\":{\"stdTimeZone\":\"-5\"},\"time\":1795156835}");
    CHECK(tuya_time_reference_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.server_utc == 1795156835);
    CHECK(!s.timezone_present);

    /* stdTimeZone out of the real offset range is rejected too. */
    response("{\"config\":{\"stdTimeZone\":\"+15:00\"},\"time\":1795156835}");
    CHECK(tuya_time_reference_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(!s.timezone_present);
    return 0;
}

static int sparse_dst_intervals(void)
{
    tuya_time_reference_t s;

    /* A malformed pair is skipped; the valid one still lands, so dst_count
     * counts what parsed, not what the array held. */
    response("{\"config\":{\"stdTimeZone\":\"+00:00\","
             "\"dstIntervals\":[[1805007600,1825567200],[1836457200]]},"
             "\"time\":1795156835}");
    CHECK(tuya_time_reference_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.timezone_present);
    CHECK(s.timezone.std_offset_seconds == 0);
    CHECK(s.timezone.dst_count == 1);
    CHECK(s.timezone.dst[0].start == 1805007600);
    return 0;
}

static int excess_dst_intervals_clamped(void)
{
    char json[1024];
    int off = (int)snprintf(json, sizeof(json),
                            "{\"config\":{\"stdTimeZone\":\"+00:00\",\"dstIntervals\":[");
    for (int i = 0; i < TUYA_TIME_MAX_DST_INTERVALS + 3; ++i) {
        off += snprintf(json + off, sizeof(json) - off, "%s[%d,%d]",
                        i ? "," : "", 1000 + i * 2, 1001 + i * 2);
    }
    snprintf(json + off, sizeof(json) - off, "]},\"time\":1795156835}");

    response(json);
    tuya_time_reference_t s;
    CHECK(tuya_time_reference_get(&iot, &s, NULL) == OPRT_OK);
    CHECK(s.timezone_present);
    CHECK(s.timezone.dst_count == TUYA_TIME_MAX_DST_INTERVALS);   /* nearest kept */
    CHECK(s.timezone.dst[0].start == 1000);
    return 0;
}

static int rejection_and_transport_errors(void)
{
    tuya_time_reference_t s;
    iot_atop_rejection_t rej;

    response_rc = OPRT_ATOP_BUSINESS_ERROR;
    response_json = NULL;
    CHECK(tuya_time_reference_get(&iot, &s, &rej) == OPRT_ATOP_BUSINESS_ERROR);
    CHECK(strcmp(rej.code, "SYSTEM_ERROR") == 0);
    CHECK(s.server_utc == 0 && !s.timezone_present);

    response_rc = OPRT_COMMUNICATION_ERROR;
    response_json = NULL;
    CHECK(tuya_time_reference_get(&iot, &s, NULL) == OPRT_COMMUNICATION_ERROR);
    CHECK(s.server_utc == 0);
    return 0;
}

static int allocation_failures_release_everything(void)
{
    response(FULL_JSON);
    cJSON_Delete(request_body);
    request_body = NULL;
    int baseline = live;
    bool succeeded = false;
    for (int n = 0; n < 200; ++n) {
        fail_after = n;
        tuya_time_reference_t s;
        int rc = tuya_time_reference_get(&iot, &s, NULL);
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
        full_result_parses,
        incremental_config_is_absent_not_error,
        no_dst_region,
        missing_time_is_invalid_result,
        malformed_timezone_leaves_rule_absent,
        sparse_dst_intervals,
        excess_dst_intervals_clamped,
        rejection_and_transport_errors,
        allocation_failures_release_everything,
    };
    int failed = 0;
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) failed += tests[i]();
    cJSON_Delete(request_body);
    if (live) { fprintf(stderr, "unreleased allocations: %d\n", live); ++failed; }
    printf("biz-client time: %zu cases, %d failed\n",
           sizeof(tests) / sizeof(tests[0]), failed);
    return failed ? 1 : 0;
}
