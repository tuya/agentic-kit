/**
 * @file iot_atop.c
 * @brief Public generic ATOP call — thin, deliberately untyped layer over
 *        atop_base_request().
 *
 * Everything hard (URL signing, AES-GCM body encryption, TLS, envelope parsing)
 * already lives in atop_base.c. This file exists to make that capability a
 * supported public API rather than a reachable internal one: it sources the
 * credentials and endpoint from iot_client_t so the caller never handles the
 * secret key, and it converts the internal cJSON result into a plain JSON
 * string so cJSON stays out of the public ABI.
 *
 * Follows the same host-resolution pattern as iot_ota.c.
 */

#include "iot_atop.h"

#include "atop_base.h"
#include "cJSON.h"
#include "iot_internal.h"   /* IOT_DEFAULT_PORT */
#include "iot_dp_internal.h"       /* iot_client_resolve_atop_host */

#include <stdio.h>
#include <string.h>

/* The public buffers mirror the internal envelope buffers. Static-assert rather
 * than re-deriving one from the other, so a future widening of either side
 * fails the build instead of silently truncating the cloud's error code. */
_Static_assert(IOT_ATOP_ERROR_CODE_LEN >= ATOP_ERROR_CODE_LEN,
               "public error_code buffer must not truncate the envelope's");
_Static_assert(IOT_ATOP_ERROR_MSG_LEN >= ATOP_ERROR_MSG_LEN,
               "public error_msg buffer must not truncate the envelope's");

#define IOT_ATOP_MIN_VALID_UTC_MS UINT64_C(1700000000000)

/* A generic call forwards the caller's body untouched, so the only thing worth
 * checking locally is that it is a JSON object at all. Catching a typo here
 * saves an HTTPS round trip, and the cloud's rejection reason for malformed
 * input is far less specific than "your JSON does not parse". */
static int atop_body_is_json_object(const char *data)
{
    /* require_null_terminated: plain cJSON_Parse() stops at the first complete
     * value and would wave through "{}garbage" -- exactly the snprintf-slip
     * class this check exists to catch locally. */
    cJSON *root = cJSON_ParseWithOpts(data, NULL, 1);
    if (root == NULL) {
        return OPRT_INVALID_PARAMETER;
    }
    bool is_object = cJSON_IsObject(root);
    cJSON_Delete(root);
    return is_object ? OPRT_OK : OPRT_INVALID_PARAMETER;
}

static int iot_atop_validate_call(const iot_client_t *client, const char *api,
                                  const char *version)
{
    if (!client || !client->pal) {
        IOT_LOGE("iot_atop_call: client and PAL are required");
        return OPRT_INVALID_PARAMETER;
    }
    if (!api || !api[0] || !version || !version[0]) {
        IOT_LOGE("iot_atop_call: api and version are required");
        return OPRT_INVALID_PARAMETER;
    }
    if (!client->devid[0] || !client->secret_key[0]) {
        IOT_LOGE("iot_atop_call: client has no device credentials yet");
        return OPRT_UNINITIALIZED;
    }
    return OPRT_OK;
}

/* Sends a previously validated, serialized JSON object. The caller owns any
 * object-shape validation: the text API parses once for compatibility, while
 * the cJSON API already has an object and skips that redundant parse. */
static int iot_atop_call_internal(iot_client_t *client, const char *api,
                                  const char *version, const char *body,
                                  uint32_t timestamp, cJSON **result,
                                  iot_atop_rejection_t *rejection,
                                  int32_t *server_time)
{
    char host[64] = {0};
    uint16_t port = IOT_DEFAULT_PORT;
    iot_client_resolve_atop_host(client, host, sizeof(host), &port);

    atop_base_request_t atop_request = {
        .path      = "/d.json",
        .key       = client->secret_key,
        .api       = api,
        .version   = version,
        .devid     = client->devid,
        .timestamp = timestamp,
        .data      = (void *)body,
        .datalen   = strlen(body),
        .host      = host[0] ? host : NULL,
        .port      = port,
        .cacert    = client->cacert,
        .cert_bundle_attach = client->cert_bundle_attach,
    };

    atop_base_response_t atop_response = {0};
    int rc = atop_base_request(client->pal, &atop_request, &atop_response);
    snprintf(rejection->code, sizeof(rejection->code), "%s", atop_response.error_code);
    snprintf(rejection->msg, sizeof(rejection->msg), "%s", atop_response.error_msg);
    *server_time = atop_response.t;

    if (rc == OPRT_OK && atop_response.result && !cJSON_IsNull(atop_response.result)) {
        *result = atop_response.result;
        atop_response.result = NULL;
    }
    if (rc != OPRT_OK) {
        IOT_LOGE("iot_atop_call(%s v%s) failed: %d", api, version, rc);
    }
    atop_base_response_free(client->pal, &atop_response);
    return rc;
}

int iot_atop_call(iot_client_t *client,
                  const iot_atop_request_t *request,
                  iot_atop_response_t *response)
{
    if (response == NULL) {
        return OPRT_INVALID_PARAMETER;
    }
    /* Zero before any other validation: early returns must never leave stale
     * cloud data for the caller to inspect or free. */
    memset(response, 0, sizeof(*response));
    if (request == NULL) {
        return OPRT_INVALID_PARAMETER;
    }

    int rc = iot_atop_validate_call(client, request->api, request->version);
    if (rc != OPRT_OK) {
        return rc;
    }
    const char *body = (request->data != NULL && request->data[0] != '\0')
                           ? request->data
                           : "{}";
    rc = atop_body_is_json_object(body);
    if (rc != OPRT_OK) {
        IOT_LOGE("iot_atop_call: data is not a JSON object");
        return rc;
    }
    uint32_t timestamp = (uint32_t)(client->pal->wal_clock_time() / 1000U);
    cJSON *result = NULL;
    iot_atop_rejection_t rejection = {0};
    int32_t server_time = 0;
    rc = iot_atop_call_internal(client, request->api, request->version, body,
                                timestamp, &result, &rejection, &server_time);
    response->server_time = server_time;
    snprintf(response->error_code, sizeof(response->error_code), "%s", rejection.code);
    snprintf(response->error_msg, sizeof(response->error_msg), "%s", rejection.msg);
    if (rc == OPRT_OK && result) {
        response->result = cJSON_PrintUnformatted(result);
        if (!response->result) rc = OPRT_MALLOC_FAILED;
    }
    cJSON_Delete(result);
    return rc;
}
int iot_atop_call_json(iot_client_t *client, const char *api, const char *version,
                       cJSON *body, cJSON **result, iot_atop_rejection_t *rejection)
{
    if (result) *result = NULL;
    if (rejection) memset(rejection, 0, sizeof(*rejection));
    int rc = iot_atop_validate_call(client, api, version);
    if (rc != OPRT_OK) {
        cJSON_Delete(body);
        return rc;
    }
    if (!result || !body || !cJSON_IsObject(body)) {
        cJSON_Delete(body);
        return OPRT_INVALID_PARAMETER;
    }

    /* The cloud requires the body timestamp to equal the signed URL timestamp.
     * Source both from this one PAL read so a second-boundary rollover cannot
     * produce two different values. */
    uint64_t utc_ms = client->pal->wal_clock_time();
    if (utc_ms < IOT_ATOP_MIN_VALID_UTC_MS) {
        cJSON_Delete(body);
        return OPRT_UNINITIALIZED;
    }
    uint32_t utc_sec = (uint32_t)(utc_ms / 1000U);
    cJSON_DeleteItemFromObjectCaseSensitive(body, "t");
    if (!cJSON_AddNumberToObject(body, "t", (double)utc_sec)) {
        cJSON_Delete(body);
        return OPRT_MALLOC_FAILED;
    }

    char *data = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    if (!data) return OPRT_MALLOC_FAILED;

    int32_t server_time = 0;
    rc = iot_atop_call_internal(client, api, version, data, utc_sec,
                                result, rejection, &server_time);
    cJSON_free(data);
    return rc;
}

void iot_atop_response_free(iot_client_t *client, iot_atop_response_t *response)
{
    if (client == NULL || client->pal == NULL || response == NULL) {
        return;
    }
    if (response->result != NULL) {
        client->pal->free(response->result);
    }
    memset(response, 0, sizeof(*response));
}
