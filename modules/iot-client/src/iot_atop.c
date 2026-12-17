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

static int check_params(const iot_client_t *client, const char *api,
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
                                  uint32_t timestamp,
                                  atop_base_response_t *response)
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

    int rc = atop_base_request(client->pal, &atop_request, response);
    if (rc != OPRT_OK) {
        IOT_LOGE("iot_atop_call(%s v%s) failed: %d", api, version, rc);
    }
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

    int rc = check_params(client, request->api, request->version);
    if (rc != OPRT_OK) {
        return rc;
    }
    const char *body = (request->data != NULL && request->data[0] != '\0')
                           ? request->data
                           : "{}";
    uint32_t timestamp = (uint32_t)(client->pal->wal_clock_time() / 1000U);
    atop_base_response_t atop_response = {0};
    rc = iot_atop_call_internal(client, request->api, request->version, body,
                                timestamp, &atop_response);
    response->server_time = atop_response.t;
    snprintf(response->error_code, sizeof(response->error_code), "%s",
             atop_response.error_code);
    snprintf(response->error_msg, sizeof(response->error_msg), "%s",
             atop_response.error_msg);
    if (rc == OPRT_OK && atop_response.result && !cJSON_IsNull(atop_response.result)) {
        response->result = cJSON_PrintUnformatted(atop_response.result);
        if (!response->result) rc = OPRT_MALLOC_FAILED;
    }
    atop_base_response_free(client->pal, &atop_response);
    return rc;
}

int iot_atop_call_json(iot_client_t *client, const char *api, const char *version,
                       cJSON *data, iot_atop_json_response_t *response)
{
    if (!response) {
        cJSON_Delete(data);
        return OPRT_INVALID_PARAMETER;
    }
    memset(response, 0, sizeof(*response));
    int rc = check_params(client, api, version);
    if (rc != OPRT_OK) {
        cJSON_Delete(data);
        return rc;
    }
    if (!data) {
        data = cJSON_CreateObject();
        if (!data) return OPRT_MALLOC_FAILED;
    }
    if (!cJSON_IsObject(data)) {
        cJSON_Delete(data);
        return OPRT_INVALID_PARAMETER;
    }

    /* The cloud requires the data timestamp to equal the signed URL timestamp.
     * Source both from this one PAL read so a second-boundary rollover cannot
     * produce two different values. */
    uint32_t utc_sec = (uint32_t)(client->pal->wal_clock_time() / 1000U);
    cJSON_DeleteItemFromObjectCaseSensitive(data, "t");
    if (!cJSON_AddNumberToObject(data, "t", (double)utc_sec)) {
        cJSON_Delete(data);
        return OPRT_MALLOC_FAILED;
    }

    char *json_data = cJSON_PrintUnformatted(data);
    cJSON_Delete(data);
    if (!json_data) return OPRT_MALLOC_FAILED;

    atop_base_response_t atop_response = {0};
    rc = iot_atop_call_internal(client, api, version, json_data, utc_sec, &atop_response);
    cJSON_free(json_data);

    response->server_time = atop_response.t;
    snprintf(response->error_code, sizeof(response->error_code), "%s",
             atop_response.error_code);
    snprintf(response->error_msg, sizeof(response->error_msg), "%s",
             atop_response.error_msg);
    if (rc == OPRT_OK && atop_response.result && !cJSON_IsNull(atop_response.result)) {
        response->result = atop_response.result;
        atop_response.result = NULL;
    }
    atop_base_response_free(client->pal, &atop_response);
    return rc;
}

void iot_atop_json_response_free(iot_atop_json_response_t *response)
{
    if (!response) return;
    cJSON_Delete(response->result);
    memset(response, 0, sizeof(*response));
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
