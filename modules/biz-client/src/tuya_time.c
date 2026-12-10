/**
 * @file tuya_time.c
 * @brief tuya.device.dynamic.config.get v1.0 (timezone): one call, no body.
 *
 * The cloud answers a flat object: `time` (UTC epoch seconds, always present),
 * `validTime` (a fixed cache hint, not exposed), and an optional `config` with
 * `stdTimeZone` and `dstIntervals`. `config` is incremental: when the timezone
 * rule has not changed since the device last synced, the cloud omits it and the
 * call still succeeds, so an absent config is "unchanged", not an error. A
 * missing `time`, by contrast, means the answer is unusable.
 *
 * dstIntervals is an array of [start, end] epoch-second pairs, nearest first.
 * More than the local array can hold is truncated to the nearest ones with a
 * warning rather than failing the call.
 */

#include "tuya_time.h"

#include "cJSON.h"
#include "iot_atop.h"
#include "log.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#define TIME_API     "tuya.device.dynamic.config.get"
#define TIME_VERSION "1.0"

/* A value/string is in int64 range and integral. The cloud sends epoch seconds
 * as bare numbers; cJSON stores them in a double, which holds a 2038-era epoch
 * exactly, so parse through valuedouble and reject anything non-integral. */
static bool take_int64(const cJSON *v, int64_t *out)
{
    if (!cJSON_IsNumber(v)) return false;
    double d = v->valuedouble;
    if (!isfinite(d) || floor(d) != d ||
        d < (double)INT64_MIN || d >= 9223372036854775808.0 /* 2^63, one past INT64_MAX */) {
        return false;
    }
    *out = (int64_t)d;
    return true;
}

/* Parses "+HH:MM" / "-HH:MM" into seconds east of UTC. Returns false on any
 * shape the cloud is not documented to send. */
static bool parse_offset(const char *s, int32_t *out)
{
    if (!s) return false;
    int sign;
    if (s[0] == '+') sign = 1;
    else if (s[0] == '-') sign = -1;
    else return false;
    /* exactly two digits, colon, two digits, then end */
    if (s[1] < '0' || s[1] > '9' || s[2] < '0' || s[2] > '9' || s[3] != ':' ||
        s[4] < '0' || s[4] > '9' || s[5] < '0' || s[5] > '9' || s[6] != '\0') {
        return false;
    }
    int hours = (s[1] - '0') * 10 + (s[2] - '0');
    int minutes = (s[4] - '0') * 10 + (s[5] - '0');
    if (minutes >= 60) return false;
    int32_t secs = sign * (hours * 3600 + minutes * 60);
    /* Real offsets live in UTC-12:00..UTC+14:00. */
    if (secs < -12 * 3600 || secs > 14 * 3600) return false;
    *out = secs;
    return true;
}

/* Reads one [start, end] pair. Both endpoints must be present and integral, or
 * the whole interval is dropped. */
static bool parse_interval(const cJSON *pair, tuya_time_dst_interval_t *out)
{
    if (!cJSON_IsArray(pair) || cJSON_GetArraySize(pair) != 2) return false;
    return take_int64(cJSON_GetArrayItem(pair, 0), &out->start) &&
           take_int64(cJSON_GetArrayItem(pair, 1), &out->end);
}

/* Fills the timezone rule from the `config` object. An absent stdTimeZone or a
 * malformed one leaves the rule absent (returns false); dstIntervals is
 * independent and simply yields dst_count 0 when missing or empty. */
static bool parse_timezone(const cJSON *config, tuya_timezone_t *out)
{
    const cJSON *tz = cJSON_GetObjectItemCaseSensitive(config, "stdTimeZone");
    if (!cJSON_IsString(tz) || !parse_offset(tz->valuestring, &out->std_offset_seconds)) {
        return false;
    }
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(config, "dstIntervals");
    if (cJSON_IsArray(list)) {
        int n = cJSON_GetArraySize(list);
        for (int i = 0; i < n; ++i) {
            if (out->dst_count >= TUYA_TIME_MAX_DST_INTERVALS) {
                log_tag_warn("time", "%d DST intervals clamped to %u", n,
                             (unsigned)TUYA_TIME_MAX_DST_INTERVALS);
                break;
            }
            tuya_time_dst_interval_t iv;
            if (parse_interval(cJSON_GetArrayItem(list, i), &iv)) {
                out->dst[out->dst_count++] = iv;
            } else {
                log_tag_warn("time", "DST interval %d malformed, skipped", i);
            }
        }
    }
    return true;
}

int tuya_time_reference_get(iot_client_t *client, tuya_time_reference_t *out,
                       iot_atop_rejection_t *rejection)
{
    if (!out) {
        if (rejection) memset(rejection, 0, sizeof(*rejection));
        return OPRT_INVALID_PARAMETER;
    }
    memset(out, 0, sizeof(*out));
    if (rejection) memset(rejection, 0, sizeof(*rejection));
    if (!client || !client->pal) return OPRT_INVALID_PARAMETER;

    cJSON *body = cJSON_CreateObject();
    if (!body) return OPRT_MALLOC_FAILED;

    cJSON *result = NULL;
    /* Consumes body on every path; injects the signed `t` itself. */
    int rc = iot_atop_call_json(client, TIME_API, TIME_VERSION, body, &result, rejection);
    if (rc == OPRT_OK) {
        const cJSON *time = cJSON_GetObjectItemCaseSensitive(result, "time");
        if (!take_int64(time, &out->server_utc)) {
            rc = OPRT_INVALID_RESULT;
        } else {
            const cJSON *config = cJSON_GetObjectItemCaseSensitive(result, "config");
            if (cJSON_IsObject(config)) {
                out->timezone_present = parse_timezone(config, &out->timezone);
            }
        }
    }
    cJSON_Delete(result);
    if (rc != OPRT_OK) memset(out, 0, sizeof(*out));
    return rc;
}
