/**
 * @file tuya_dynamic_config.c
 * @brief tuya.device.dynamic.config.get/ack 2.0, `timezone` type.
 *
 * v2.0 takes a list of config types and answers one entry per type:
 *
 *   request  {"type":"[\"timezone\"]"}
 *   response {"timezone":{"config":{...},"ackId":"0-0","time":...,"validTime":1800}}
 *
 * Both `type` and `ackList` are declared STRING and the server parses them with
 * JSON.parseArray, so each carries a JSON array serialized into a JSON string —
 * sending an actual array is not what the contract asks for.
 *
 * `config` is incremental: when the rule has not changed since the device last
 * acked it, the cloud omits stdTimeZone/dstIntervals and the ackId with them,
 * and the call still succeeds, so an absent config is "unchanged", not an
 * error. A missing `time`, by contrast, means the answer is unusable.
 *
 * dstIntervals is an array of [start, end] epoch-second pairs, nearest first.
 * More than the local array can hold is truncated to the nearest ones with a
 * warning rather than failing the call.
 */

#include "tuya_dynamic_config.h"

#include "cJSON.h"
#include "iot_atop.h"
#include "log.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

/* ------------------------------------------------------------------------- */
/* Dynamic-configuration protocol (private)                                  */
/*                                                                           */
/* One request builder, one ack builder and one entry lookup, shaped for a   */
/* list of types even though only `timezone` is used here.                   */
/* ------------------------------------------------------------------------- */

#define DYN_CFG_GET_API "tuya.device.dynamic.config.get"
#define DYN_CFG_ACK_API "tuya.device.dynamic.config.ack"
#define DYN_CFG_VERSION "2.0"

#define DYN_CFG_TYPE_TIMEZONE "timezone"

/* Adds a JSON array to `obj` under `key` as a string, consuming `array`.
 * The v2.0 contract declares both list parameters as STRING. */
static bool add_array_as_string(cJSON *obj, const char *key, cJSON *array)
{
    char *text = cJSON_PrintUnformatted(array);
    cJSON_Delete(array);
    if (!text) return false;
    bool ok = cJSON_AddStringToObject(obj, key, text) != NULL;
    cJSON_free(text);
    return ok;
}

/* Builds {"type":"[\"a\",\"b\"]"}. The caller's names are only read. */
static cJSON *get_body(const char *const *types, size_t count)
{
    cJSON *array = cJSON_CreateArray();
    if (!array) return NULL;
    for (size_t i = 0; i < count; ++i) {
        cJSON *item = cJSON_CreateString(types[i]);
        if (!item || !cJSON_AddItemToArray(array, item)) {
            cJSON_Delete(item);
            cJSON_Delete(array);
            return NULL;
        }
    }
    cJSON *body = cJSON_CreateObject();
    if (!body) {
        cJSON_Delete(array);
        return NULL;
    }
    if (!add_array_as_string(body, "type", array)) {
        cJSON_Delete(body);
        return NULL;
    }
    return body;
}

/* Builds {"ackList":"[{\"type\":...,\"ackId\":...}]"}. */
static cJSON *ack_body(const char *type, const char *ack_id)
{
    cJSON *item = cJSON_CreateObject();
    if (!item) return NULL;
    if (!cJSON_AddStringToObject(item, "type", type) ||
        !cJSON_AddStringToObject(item, "ackId", ack_id)) {
        cJSON_Delete(item);
        return NULL;
    }
    cJSON *array = cJSON_CreateArray();
    if (!array || !cJSON_AddItemToArray(array, item)) {
        cJSON_Delete(item);
        cJSON_Delete(array);
        return NULL;
    }
    cJSON *body = cJSON_CreateObject();
    if (!body) {
        cJSON_Delete(array);
        return NULL;
    }
    if (!add_array_as_string(body, "ackList", array)) {
        cJSON_Delete(body);
        return NULL;
    }
    return body;
}

/* The response is nested per type; anything else (an older server, a shape
 * change) is not something this entry point can use. */
static const cJSON *entry_of(const cJSON *result, const char *type)
{
    const cJSON *entry = cJSON_GetObjectItemCaseSensitive(result, type);
    return cJSON_IsObject(entry) ? entry : NULL;
}

/* ------------------------------------------------------------------------- */
/* timezone payload                                                          */
/* ------------------------------------------------------------------------- */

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

/* Copies ackId, which is present only when a config was sent. Absence is the
 * normal "nothing new" case and is silent; a present but unusable value is a
 * cloud-side shape change and is worth a warning. */
static void take_ack_id(const cJSON *entry, char *out, size_t cap)
{
    out[0] = '\0';
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(entry, "ackId");
    if (!v || cJSON_IsNull(v)) return;
    if (!cJSON_IsString(v) || !v->valuestring) {
        log_tag_warn("dyn_cfg", "ackId is not a string");
        return;
    }
    if (!v->valuestring[0]) return;
    if (strlen(v->valuestring) >= cap) {
        log_tag_warn("dyn_cfg", "ackId ignored (longer than %u bytes)",
                     (unsigned)cap - 1);
        return;
    }
    strcpy(out, v->valuestring);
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
static bool parse_interval(const cJSON *pair, tuya_dynamic_config_dst_interval_t *out)
{
    if (!cJSON_IsArray(pair) || cJSON_GetArraySize(pair) != 2) return false;
    return take_int64(cJSON_GetArrayItem(pair, 0), &out->start) &&
           take_int64(cJSON_GetArrayItem(pair, 1), &out->end);
}

/* Fills the timezone rule from the `config` object. An absent stdTimeZone or a
 * malformed one leaves the rule absent (returns false); dstIntervals is
 * independent and simply yields dst_count 0 when missing or empty. */
static bool parse_timezone(const cJSON *config, tuya_dynamic_config_timezone_t *out)
{
    const cJSON *tz = cJSON_GetObjectItemCaseSensitive(config, "stdTimeZone");
    if (!cJSON_IsString(tz) || !parse_offset(tz->valuestring, &out->std_offset_seconds)) {
        return false;
    }
    const cJSON *list = cJSON_GetObjectItemCaseSensitive(config, "dstIntervals");
    if (cJSON_IsArray(list)) {
        int n = cJSON_GetArraySize(list);
        for (int i = 0; i < n; ++i) {
            if (out->dst_count >= TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS) {
                log_tag_warn("dyn_cfg", "%d DST intervals clamped to %u", n,
                             (unsigned)TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS);
                break;
            }
            tuya_dynamic_config_dst_interval_t iv;
            if (parse_interval(cJSON_GetArrayItem(list, i), &iv)) {
                out->dst[out->dst_count++] = iv;
            } else {
                log_tag_warn("dyn_cfg", "DST interval %d malformed, skipped", i);
            }
        }
    }
    return true;
}

/* ------------------------------------------------------------------------- */
/* Public entry points                                                       */
/* ------------------------------------------------------------------------- */

int tuya_dynamic_config_time_get(iot_client_t *client,
                                 tuya_dynamic_config_time_t *out,
                                 iot_atop_rejection_t *rejection)
{
    if (!out) {
        if (rejection) memset(rejection, 0, sizeof(*rejection));
        return OPRT_INVALID_PARAMETER;
    }
    memset(out, 0, sizeof(*out));
    if (rejection) memset(rejection, 0, sizeof(*rejection));
    if (!client || !client->pal) return OPRT_INVALID_PARAMETER;

    static const char *const types[] = { DYN_CFG_TYPE_TIMEZONE };
    cJSON *body = get_body(types, sizeof(types) / sizeof(types[0]));
    if (!body) return OPRT_MALLOC_FAILED;

    iot_atop_json_response_t response = {0};
    int rc = iot_atop_call_json(client, DYN_CFG_GET_API, DYN_CFG_VERSION, body, &response);
    if (rejection) {
        snprintf(rejection->code, sizeof(rejection->code), "%s", response.error_code);
        snprintf(rejection->msg, sizeof(rejection->msg), "%s", response.error_msg);
    }
    if (rc == OPRT_OK) {
        const cJSON *entry = entry_of(response.result, DYN_CFG_TYPE_TIMEZONE);
        if (!entry ||
            !take_int64(cJSON_GetObjectItemCaseSensitive(entry, "time"),
                        &out->server_utc)) {
            rc = OPRT_INVALID_RESULT;
        } else {
            const cJSON *config = cJSON_GetObjectItemCaseSensitive(entry, "config");
            if (cJSON_IsObject(config)) {
                out->timezone_present = parse_timezone(config, &out->timezone);
            }
            if (out->timezone_present) {
                take_ack_id(entry, out->ack_id, sizeof(out->ack_id));
            }
        }
    }
    iot_atop_json_response_free(&response);
    if (rc != OPRT_OK) memset(out, 0, sizeof(*out));
    return rc;
}

int tuya_dynamic_config_time_ack(iot_client_t *client,
                                 const tuya_dynamic_config_time_t *ref,
                                 iot_atop_rejection_t *rejection)
{
    if (rejection) memset(rejection, 0, sizeof(*rejection));
    /* An empty id is "nothing to acknowledge", which is a caller mistake rather
     * than a transport failure: rejecting it keeps the app from acking a
     * response the cloud never offered. */
    if (!client || !client->pal || !ref || ref->ack_id[0] == '\0') {
        return OPRT_INVALID_PARAMETER;
    }

    cJSON *body = ack_body(DYN_CFG_TYPE_TIMEZONE, ref->ack_id);
    if (!body) return OPRT_MALLOC_FAILED;

    iot_atop_json_response_t response = {0};
    int rc = iot_atop_call_json(client, DYN_CFG_ACK_API, DYN_CFG_VERSION, body, &response);
    if (rejection) {
        snprintf(rejection->code, sizeof(rejection->code), "%s", response.error_code);
        snprintf(rejection->msg, sizeof(rejection->msg), "%s", response.error_msg);
    }
    iot_atop_json_response_free(&response);
    return rc;
}
