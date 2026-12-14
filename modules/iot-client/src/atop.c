#include "atop.h"
#include "atop_base.h"
#include "cJSON.h"
#include "iot_internal.h"
#include "cipher_wrapper.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <inttypes.h>



/* ============================================================================
 * ATOP Service Implementation (based on atop_base)
 * ============================================================================ */

#define CAD_VER       "1.0.3"
#define CD_VER        "1.0.0"
#define ATTRIBUTE_OTA (11)

static bool atop_time_zone_id_is_valid(const char *time_zone_id)
{
    if (time_zone_id == NULL) {
        return true;
    }
    size_t len = strspn(time_zone_id, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789/_+.-");
    return len <= IOT_TIME_ZONE_ID_MAX_LEN && time_zone_id[len] == '\0';
}

/**
 * @brief Sends an activate request to the ATOP service.
 *
 * This function sends an activate request to the ATOP service using the
 * provided request parameters.
 *
 * @param request The activate request parameters.
 * @param response The response structure to store the result.
 * @return Returns OPRT_OK if the request is successful, otherwise returns an
 * error code.
 */
int atop_activate_request(const pal_t *pal, const activite_request_t *request, activite_response_t *response)
{
    if (request == NULL || response == NULL) {
        IOT_LOGE("atop_activate_request: request or response is NULL");
        return OPRT_INVALID_PARAMETER;
    }

    const char *token = request->opensdk ? "open_sdk" : request->token;
    if (!token || !token[0]) {
        IOT_LOGE("atop_activate_request: invalid parameter 'token'");
        return OPRT_INVALID_PARAMETER;
    }

    #define CHECK_STR_PARAM(field) \
        if (request->field == NULL || request->field[0] == '\0') { \
            IOT_LOGE("atop_activate_request: invalid parameter '%s'", #field); \
            return OPRT_INVALID_PARAMETER; \
        }
    CHECK_STR_PARAM(sw_ver);
    CHECK_STR_PARAM(product_key);
    CHECK_STR_PARAM(pv);
    CHECK_STR_PARAM(bv);
    CHECK_STR_PARAM(authkey);
    CHECK_STR_PARAM(uuid);
    #undef CHECK_STR_PARAM

    const char *time_zone_id = request->time_zone_id;
    if (!atop_time_zone_id_is_valid(time_zone_id)) {
        IOT_LOGE("atop_activate_request: invalid time zone ID");
        return OPRT_INVALID_PARAMETER;
    }

    int rt = OPRT_OK;

    /* post data */
    #define ACTIVATE_POST_BUFFER_LEN (255)
    const char *opensdk_option = request->opensdk ? ",\\\"opensdk\\\":true" : "";
    char time_zone_option[sizeof(",\\\"timeZoneId\\\":\\\"\\\"") + IOT_TIME_ZONE_ID_MAX_LEN] = "";
    if (time_zone_id && time_zone_id[0]) {
        snprintf(time_zone_option, sizeof(time_zone_option), ",\\\"timeZoneId\\\":\\\"%s\\\"", time_zone_id);
    }
    size_t prealloc_size = ACTIVATE_POST_BUFFER_LEN + strlen(opensdk_option) + strlen(time_zone_option);

    if (request->devid) {
        prealloc_size += strlen(request->devid) + 10;
    }

    if (request->modules) {
        prealloc_size += strlen(request->modules) + 10;
    }

    if (request->feature) {
        prealloc_size += strlen(request->feature) + 10;
    }

    if (request->skill_param) {
        prealloc_size += strlen(request->skill_param) + 10;
    }

    if (request->firmware_key) {
        prealloc_size += strlen(request->firmware_key) + 10;
    }
    if (request->sdk_version) {
        prealloc_size += strlen(request->sdk_version) + 24;
    }

    char *buffer = (char *)pal->malloc(prealloc_size);
    if (NULL == buffer) {
        IOT_LOGE("post buffer malloc fail");
        return OPRT_MALLOC_FAILED;
    }
    uint32_t timestamp = (uint32_t)(pal->wal_clock_time() / 1000U);

    /* activate JSON format */
    size_t offset = 0;
    size_t remain = prealloc_size;

    /* Requires params */
    int write_len = snprintf(buffer + offset, remain,
                             "{\"token\":\"%s\",\"softVer\":\"%s\",\"productKey\":\"%s\",\"protocolVer\":\"%s\","
                             "\"baselineVer\":\"%s\"",
                             token, request->sw_ver, request->product_key, request->pv, request->bv);
    if (write_len < 0 || (size_t)write_len >= remain) {
        pal->free(buffer);
        return OPRT_COMMUNICATION_ERROR;
    }
    offset += (size_t)write_len;
    remain = prealloc_size - offset;

    /* option params */
    if (request->sdk_version && request->sdk_version[0]) {
        write_len = snprintf(buffer + offset, remain,
                             ",\"options\":\"{\\\"otaChannel\\\":0,\\\"sdkFullVer\\\":\\\"%s\\\",",
                             request->sdk_version);
    } else {
        write_len = snprintf(buffer + offset, remain, ",\"options\":\"{\\\"otaChannel\\\":0,");
    }
    if (write_len < 0 || (size_t)write_len >= remain) {
        pal->free(buffer);
        return OPRT_COMMUNICATION_ERROR;
    }
    offset += (size_t)write_len;
    remain = prealloc_size - offset;

    if (request->firmware_key && request->firmware_key[0]) {
        write_len = snprintf(buffer + offset, remain, "\\\"isFK\\\":true");
    } else {
        write_len = snprintf(buffer + offset, remain, "\\\"isFK\\\":false");
    }
    if (write_len < 0 || (size_t)write_len >= remain) {
        pal->free(buffer);
        return OPRT_COMMUNICATION_ERROR;
    }
    offset += (size_t)write_len;
    remain = prealloc_size - offset;

    write_len = snprintf(buffer + offset, remain, "%s%s}\"", opensdk_option, time_zone_option);
    if (write_len < 0 || (size_t)write_len >= remain) {
        pal->free(buffer);
        return OPRT_COMMUNICATION_ERROR;
    }
    offset += (size_t)write_len;
    remain = prealloc_size - offset;

    /* firmware_key */
    if (request->firmware_key && request->firmware_key[0]) {
        write_len = snprintf(buffer + offset, remain, ",\"productKeyStr\":\"%s\"", request->firmware_key);
        if (write_len < 0 || (size_t)write_len >= remain) {
            pal->free(buffer);
            return OPRT_COMMUNICATION_ERROR;
        }
        offset += (size_t)write_len;
        remain = prealloc_size - offset;
    }

    /* Activated atop */
    if (request->devid && strlen(request->devid) > 0) {
        write_len = snprintf(buffer + offset, remain, ",\"devId\":\"%s\"", request->devid);
        if (write_len < 0 || (size_t)write_len >= remain) {
            pal->free(buffer);
            return OPRT_COMMUNICATION_ERROR;
        }
        offset += (size_t)write_len;
        remain = prealloc_size - offset;
    }

    /* modules */
    if (request->modules && strlen(request->modules) > 0) {
        write_len = snprintf(buffer + offset, remain, ",\"modules\":\"%s\"", request->modules);
        if (write_len < 0 || (size_t)write_len >= remain) {
            pal->free(buffer);
            return OPRT_COMMUNICATION_ERROR;
        }
        offset += (size_t)write_len;
        remain = prealloc_size - offset;
    }

    /* feature */
    if (request->feature && strlen(request->feature) > 0) {
        write_len = snprintf(buffer + offset, remain, ",\"feature\":\"%s\"", request->feature);
        if (write_len < 0 || (size_t)write_len >= remain) {
            pal->free(buffer);
            return OPRT_COMMUNICATION_ERROR;
        }
        offset += (size_t)write_len;
        remain = prealloc_size - offset;
    }

    /* skill_param */
    if (request->skill_param && strlen(request->skill_param) > 0) {
        write_len = snprintf(buffer + offset, remain, ",\"skillParam\":\"%s\"", request->skill_param);
        if (write_len < 0 || (size_t)write_len >= remain) {
            pal->free(buffer);
            return OPRT_COMMUNICATION_ERROR;
        }
        offset += (size_t)write_len;
        remain = prealloc_size - offset;
    }

    /* default support device OTA */
    write_len = snprintf(buffer + offset, remain, ",\"devAttribute\":%u", 1 << ATTRIBUTE_OTA);
    if (write_len < 0 || (size_t)write_len >= remain) {
        pal->free(buffer);
        return OPRT_COMMUNICATION_ERROR;
    }
    offset += (size_t)write_len;
    remain = prealloc_size - offset;

    write_len =
        snprintf(buffer + offset, remain, ",\"cadVer\":\"%s\",\"cdVer\":\"%s\",\"t\":%" PRIu32 "}", CAD_VER, CD_VER,
                 timestamp);
    if (write_len < 0 || (size_t)write_len >= remain) {
        pal->free(buffer);
        return OPRT_COMMUNICATION_ERROR;
    }
    offset += (size_t)write_len;

    IOT_LOGI("POST JSON:%s", buffer);

    /* atop_base_request object construct */
    atop_base_request_t atop_request = {.uuid = request->uuid,
                                        .key = request->authkey,
                                        .path = "/d.json",
                                        .timestamp = timestamp,
                                        .api = "thing.device.opensdk.active",
                                        .version = "2.0",
                                        .data = (void *)buffer,
                                        .datalen = offset,
                                        .user_data = request->user_data,
                                        .host = request->host,
                                        .port = request->port,
                                        .cacert = request->cacert,
                                        .cert_bundle_attach = request->cert_bundle_attach};

    /* ATOP service request send */
    /* Stack-allocated like the other ATOP service calls; atop_base_response_free
     * still releases the detached cJSON `result` subtree. Heap-allocating it was
     * the lone inconsistency here and leaked `buffer` if that malloc failed. */
    atop_base_response_t atop_response = {0};
    rt = atop_base_request(pal, &atop_request, &atop_response);
    pal->free(buffer);
    if (OPRT_OK != rt) {
        IOT_LOGE("atop_base_request error:%d", rt);
        return rt;
    }

    cJSON *result = atop_response.result;
    if (result == NULL) {
        IOT_LOGE("activate response no result");
        atop_base_response_free(pal, &atop_response);
        return OPRT_COMMUNICATION_ERROR;
    }

    memset(response, 0, sizeof(activite_response_t));

    response->devid = pal_strdup(pal, cJSON_GetStringValue(cJSON_GetObjectItem(result, "devId")));
    response->secret_key = pal_strdup(pal, cJSON_GetStringValue(cJSON_GetObjectItem(result, "secKey")));
    response->local_key = pal_strdup(pal, cJSON_GetStringValue(cJSON_GetObjectItem(result, "localKey")));
    response->product_key = pal_strdup(pal, cJSON_GetStringValue(cJSON_GetObjectItem(result, "productKey")));
    response->pv = pal_strdup(pal, cJSON_GetStringValue(cJSON_GetObjectItem(result, "pv")));
    response->bv = pal_strdup(pal, cJSON_GetStringValue(cJSON_GetObjectItem(result, "bv")));
    response->uuid = pal_strdup(pal, cJSON_GetStringValue(cJSON_GetObjectItem(result, "uuid")));
    response->schema_id = pal_strdup(pal, cJSON_GetStringValue(cJSON_GetObjectItem(result, "schemaId")));
    response->schema = pal_strdup(pal, cJSON_GetStringValue(cJSON_GetObjectItem(result, "schema")));

    if (!response->devid || !response->secret_key || !response->local_key) {
        IOT_LOGE("activate response missing required fields");
        atop_activate_response_free(pal, response);
        atop_base_response_free(pal, &atop_response);
        return OPRT_COMMUNICATION_ERROR;
    }

    atop_base_response_free(pal, &atop_response);
    return rt;
}

void atop_activate_response_free(const pal_t *pal, activite_response_t *response)
{
    if (response == NULL) {
        return;
    }
    pal->free((void *)response->devid);
    pal->free((void *)response->secret_key);
    pal->free((void *)response->local_key);
    pal->free((void *)response->product_key);
    pal->free((void *)response->pv);
    pal->free((void *)response->bv);
    pal->free((void *)response->uuid);
    pal->free((void *)response->schema_id);
    pal->free((void *)response->schema);
    memset(response, 0, sizeof(activite_response_t));
}

/* ============================================================================
 * Device Meta Save Service Implementation
 * ============================================================================ */

#define ATOP_DEVICE_META_SAVE "tuya.device.meta.save"

int atop_device_meta_save(const pal_t *pal, const device_meta_save_request_t *request, device_meta_save_response_t *response)
{
    if (request == NULL || response == NULL) {
        IOT_LOGE("atop_device_meta_save: request or response is NULL");
        return OPRT_INVALID_PARAMETER;
    }

    if (request->devid == NULL || request->devid[0] == '\0' ||
        request->key == NULL || request->key[0] == '\0' ||
        request->sdk_version == NULL || request->sdk_version[0] == '\0') {
        IOT_LOGE("atop_device_meta_save: devid, key, or sdk_version is empty");
        return OPRT_INVALID_PARAMETER;
    }

    memset(response, 0, sizeof(device_meta_save_response_t));

    uint32_t timestamp = (uint32_t)(pal->wal_clock_time() / 1000U);

    /* {"t":12345,"metas":"{\"smain_network_sdk_full_version\":\"agentic-kit 0.1\"}"} */
    size_t post_len = 64 + strlen(request->sdk_version) * 2;
    char *post_data = (char *)pal->malloc(post_len);
    if (post_data == NULL) {
        IOT_LOGE("atop_device_meta_save: malloc failed");
        return OPRT_MALLOC_FAILED;
    }
    int write_len = snprintf(post_data, post_len,
        "{\"t\":%" PRIu32 ",\"metas\":\"{\\\"main_network_sdk_full_version\\\":\\\"%s\\\"}\"}",
        timestamp, request->sdk_version);
    if (write_len < 0 || (size_t)write_len >= post_len) {
        pal->free(post_data);
        return OPRT_COMMUNICATION_ERROR;
    }

    IOT_LOGD("device meta save post data:%s", post_data);

    atop_base_request_t atop_request = {
        .devid = request->devid,
        .key = request->key,
        .path = "/d.json",
        .timestamp = timestamp,
        .api = ATOP_DEVICE_META_SAVE,
        .version = "1.0",
        .data = (void *)post_data,
        .datalen = strlen(post_data),
        .user_data = NULL,
        .host = request->host,
        .port = request->port,
        .cacert = request->cacert,
        .cert_bundle_attach = request->cert_bundle_attach,
    };

    atop_base_response_t atop_response = {0};
    int rt = atop_base_request(pal, &atop_request, &atop_response);
    pal->free(post_data);

    if (rt != OPRT_OK) {
        IOT_LOGE("atop_device_meta_save request error:%d", rt);
        atop_base_response_free(pal, &atop_response);
        return rt;
    }

    cJSON *result = atop_response.result;
    if (result == NULL) {
        IOT_LOGE("atop_device_meta_save: no result");
        atop_base_response_free(pal, &atop_response);
        return OPRT_COMMUNICATION_ERROR;
    }

    response->success = true;
    atop_base_response_free(pal, &atop_response);
    return OPRT_OK;
}

/* ============================================================================
 * QR Code Info Service Implementation
 * ============================================================================ */

#define ATOP_QRCODE_INFO_GET "tuya.device.qrcode.info.get"

/**
 * @brief Get QR code info from Tuya cloud
 *
 * @param[in]  request  Request parameters (uuid, authkey, app_id, type)
 * @param[out] response Response containing QR code URL (caller must free url)
 * @return OPRT_OK on success, error code on failure
 */
int atop_qrcode_info_get(const pal_t *pal, const qrcode_info_request_t *request, qrcode_info_response_t *response)
{
    if (request == NULL || response == NULL) {
        IOT_LOGE("atop_qrcode_info_get: request or response is NULL");
        return OPRT_INVALID_PARAMETER;
    }

    if (request->authkey == NULL || request->authkey[0] == '\0') {
        IOT_LOGE("atop_qrcode_info_get: authkey is empty");
        return OPRT_INVALID_PARAMETER;
    }

    memset(response, 0, sizeof(qrcode_info_response_t));

    uint32_t timestamp = (uint32_t)(pal->wal_clock_time() / 1000U);

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        IOT_LOGE("atop_qrcode_info_get: failed to create JSON object");
        return OPRT_MALLOC_FAILED;
    }

    const char *app_id = (request->app_id != NULL) ? request->app_id : "";
    cJSON_AddStringToObject(root, "appId", app_id);
    cJSON_AddNumberToObject(root, "t", timestamp);
    cJSON_AddNumberToObject(root, "type", request->type);

    char *post_data = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (post_data == NULL) {
        IOT_LOGE("atop_qrcode_info_get: failed to print JSON");
        return OPRT_MALLOC_FAILED;
    }

    IOT_LOGD("qrcode info post data:%s", post_data);

    atop_base_request_t atop_request = {
        .uuid = request->uuid,
        .key = request->authkey,
        .path = "/d.json",
        .timestamp = timestamp,
        .api = ATOP_QRCODE_INFO_GET,
        .version = "1.1",
        .data = (void *)post_data,
        .datalen = strlen(post_data),
        .user_data = NULL,
        .host = request->host,
        .port = request->port,
        .cacert = request->cacert,
        .cert_bundle_attach = request->cert_bundle_attach,
    };

    atop_base_response_t atop_response = {0};
    int rt = atop_base_request(pal, &atop_request, &atop_response);
    cJSON_free(post_data);

    if (rt != OPRT_OK) {
        IOT_LOGE("atop_qrcode_info_get request error:%d", rt);
        atop_base_response_free(pal,&atop_response);
        return rt;
    }

    cJSON *result = atop_response.result;
    if (result == NULL) {
        IOT_LOGE("atop_qrcode_info_get: no result");
        atop_base_response_free(pal,&atop_response);
        return OPRT_COMMUNICATION_ERROR;
    }

    cJSON *short_url = cJSON_GetObjectItem(result, "shortUrl");
    if (short_url == NULL || !cJSON_IsString(short_url)) {
        IOT_LOGE("atop_qrcode_info_get: missing short_url in result");
        atop_base_response_free(pal,&atop_response);
        return OPRT_INVALID_RESULT;
    }
    response->short_url = pal_strdup(pal, short_url->valuestring);

    atop_base_response_free(pal,&atop_response);

    if (response->short_url == NULL) {
        IOT_LOGE("atop_qrcode_info_get: failed to allocate memory for short_url");
        return OPRT_MALLOC_FAILED;
    }

    IOT_LOGD("qrcode info short_url: %s", response->short_url);
    return OPRT_OK;
}

/* ============================================================================
 * AI Configuration Service Implementation
 * ============================================================================ */

#define AI_ATOP_THING_AGENT_TOKEN_GET "thing.ai.agent.token.get"

/**
 * @brief Gets AI configuration information from Tuya cloud.
 *
 * This function sends a request to get AI configuration information including
 * server hosts, ports, credentials, and other connection parameters.
 *
 * @param request The request parameters (devid, key, agent_code).
 * @param config Output structure to store the configuration (caller must free using atop_ai_config_free).
 * @return Returns OPRT_OK if the request is successful, otherwise returns an error code.
 */
int atop_ai_token_get(const pal_t *pal, const ai_token_request_t *request, ai_token_response_t *response)
{
    if (request == NULL || response == NULL) {
        return OPRT_INVALID_PARAMETER;
    }

    if (request->devid == NULL || request->key == NULL ||
        request->devid[0] == '\0' || request->key[0] == '\0') {
        return OPRT_INVALID_PARAMETER;
    }

    memset(response, 0, sizeof(ai_token_response_t));

    int rt = OPRT_OK;
    uint32_t timestamp = (uint32_t)(pal->wal_clock_time() / 1000U);
    // Create request JSON
    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        IOT_LOGE("Failed to create JSON object");
        return OPRT_MALLOC_FAILED;
    }

    const char *agent_code = (request->agent_code != NULL) ? request->agent_code : "";
    cJSON_AddStringToObject(root, "agentCode", agent_code);
    cJSON_AddNumberToObject(root, "t", (double)timestamp);

    char *post_data = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (post_data == NULL) {
        IOT_LOGE("Failed to print JSON");
        return OPRT_MALLOC_FAILED;
    }

    IOT_LOGD("post data:%s", post_data);

    // Prepare atop_base_request
    atop_base_request_t atop_request = {
        .devid = request->devid,
        .key = request->key,
        .path = "/d.json",
        .timestamp = timestamp,
        .api = AI_ATOP_THING_AGENT_TOKEN_GET,
        .version = "1.0",
        .data = (void *)post_data,
        .datalen = strlen(post_data),
        .user_data = NULL,
        .host = request->host,
        .port = request->port,
        .cacert = request->cacert,
        .cert_bundle_attach = request->cert_bundle_attach,
    };

    atop_base_response_t atop_response = {0};
    rt = atop_base_request(pal, &atop_request, &atop_response);

    pal->free(post_data);

    if (rt != OPRT_OK) {
        /* Carry the cloud's verdict out. Without this the caller sees only
         * OPRT_ATOP_BUSINESS_ERROR, and "device removed from the cloud",
         * "privacy agreement unsigned" and "no agent configured" become the
         * same number — they need opposite handling. */
        snprintf(response->rejection.code, sizeof(response->rejection.code), "%s",
                 atop_response.error_code);
        snprintf(response->rejection.msg, sizeof(response->rejection.msg), "%s",
                 atop_response.error_msg);
        IOT_LOGE("http post err, rt:%d", rt);
        atop_base_response_free(pal,&atop_response);
        return rt;
    }

    cJSON *result = atop_response.result;
    if (result == NULL) {
        IOT_LOGE("http post err, no result");
        atop_base_response_free(pal,&atop_response);
        return OPRT_COMMUNICATION_ERROR;
    }

    if (cJSON_IsString(result)) {
        response->token = pal_strdup(pal, result->valuestring);
    } else {
        char *json_str = cJSON_PrintUnformatted(result);
        if (json_str) {
            response->token = pal_strdup(pal, json_str);
            cJSON_free(json_str);
        }
    }
    atop_base_response_free(pal, &atop_response);

    if (response->token == NULL) {
        IOT_LOGE("Failed to allocate token");
        return OPRT_MALLOC_FAILED;
    }

    IOT_LOGD("token: [%zu chars, prefix=%.4s...]",
              strlen(response->token),
              strlen(response->token) >= 4 ? response->token : "----");
    return OPRT_OK;
}

/* ============================================================================
 * Newest Schema Query Service Implementation
 * ============================================================================ */

#define ATOP_SCHEMA_NEWEST_GET "tuya.device.schema.newest.get"

/* Treat NULL / "" / "[]" / "{}" as "no schema returned". */
static bool schema_str_is_empty(const char *s)
{
    return (s == NULL || s[0] == '\0' || strcmp(s, "[]") == 0 || strcmp(s, "{}") == 0);
}

int atop_schema_newest_get(const pal_t *pal, const schema_newest_request_t *request, schema_newest_response_t *response)
{
    if (request == NULL || response == NULL) {
        IOT_LOGE("atop_schema_newest_get: request or response is NULL");
        return OPRT_INVALID_PARAMETER;
    }
    if (request->devid == NULL || request->devid[0] == '\0' ||
        request->key == NULL || request->key[0] == '\0' ||
        request->schema_id == NULL || request->schema_id[0] == '\0') {
        IOT_LOGE("atop_schema_newest_get: devid, key, or schema_id is empty");
        return OPRT_INVALID_PARAMETER;
    }

    memset(response, 0, sizeof(schema_newest_response_t));

    uint32_t timestamp = (uint32_t)(pal->wal_clock_time() / 1000U);

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        IOT_LOGE("atop_schema_newest_get: failed to create JSON object");
        return OPRT_MALLOC_FAILED;
    }
    cJSON_AddStringToObject(root, "schemaId", request->schema_id);
    cJSON_AddStringToObject(root, "version", (request->version != NULL) ? request->version : "");
    if (request->node_id != NULL && request->node_id[0] != '\0') {
        cJSON_AddStringToObject(root, "nodeId", request->node_id);
    }
    cJSON_AddNumberToObject(root, "t", (double)timestamp);

    char *post_data = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (post_data == NULL) {
        IOT_LOGE("atop_schema_newest_get: failed to print JSON");
        return OPRT_MALLOC_FAILED;
    }

    IOT_LOGD("schema newest get post data:%s", post_data);

    atop_base_request_t atop_request = {
        .devid = request->devid,
        .key = request->key,
        .path = "/d.json",
        .timestamp = timestamp,
        .api = ATOP_SCHEMA_NEWEST_GET,
        .version = "1.0",
        .data = (void *)post_data,
        .datalen = strlen(post_data),
        .user_data = NULL,
        .host = request->host,
        .port = request->port,
        .cacert = request->cacert,
        .cert_bundle_attach = request->cert_bundle_attach,
    };

    atop_base_response_t atop_response = {0};
    int rt = atop_base_request(pal, &atop_request, &atop_response);
    cJSON_free(post_data);

    if (rt != OPRT_OK) {
        IOT_LOGE("atop_schema_newest_get request error:%d", rt);
        atop_base_response_free(pal, &atop_response);
        return rt;
    }

    cJSON *result = atop_response.result;
    if (result == NULL) {
        /* No result object => treat as "no newer schema". */
        atop_base_response_free(pal, &atop_response);
        return OPRT_OK;
    }

    /* The cloud may return the schema as a JSON string, an array, or an object
     * that wraps it under a "schema" field. Be tolerant of all three. */
    cJSON *schema_item = result;
    if (cJSON_IsObject(result)) {
        cJSON *wrapped = cJSON_GetObjectItem(result, "schema");
        if (wrapped != NULL) {
            schema_item = wrapped;
        }
    }

    if (cJSON_IsString(schema_item)) {
        const char *s = schema_item->valuestring;
        if (!schema_str_is_empty(s)) {
            response->schema = pal_strdup(pal, s);
            response->updated = (response->schema != NULL);
        }
    } else if (cJSON_IsArray(schema_item)) {
        if (cJSON_GetArraySize(schema_item) > 0) {
            char *s = cJSON_PrintUnformatted(schema_item);
            if (s != NULL) {
                response->schema = pal_strdup(pal, s);
                cJSON_free(s);
                response->updated = (response->schema != NULL);
            }
        }
    } else if (cJSON_IsObject(schema_item)) {
        if (schema_item->child != NULL) {
            char *s = cJSON_PrintUnformatted(schema_item);
            if (s != NULL) {
                response->schema = pal_strdup(pal, s);
                cJSON_free(s);
                response->updated = (response->schema != NULL);
            }
        }
    }

    atop_base_response_free(pal, &atop_response);

    if (response->updated) {
        IOT_LOGI("atop_schema_newest_get: newer schema received (%zu bytes)",
                 strlen(response->schema));
    } else {
        IOT_LOGD("atop_schema_newest_get: no newer schema");
    }
    return OPRT_OK;
}

void atop_schema_newest_response_free(const pal_t *pal, schema_newest_response_t *response)
{
    if (response == NULL) {
        return;
    }
    if (response->schema != NULL) {
        pal->free(response->schema);
    }
    memset(response, 0, sizeof(schema_newest_response_t));
}

/* ============================================================================
 * OTA Service Implementation
 * ============================================================================ */

#define ATOP_DEVICE_UPGRADE_GET         "tuya.device.upgrade.get"
#define ATOP_DEVICE_VERSIONS_UPDATE     "tuya.device.versions.update"
#define ATOP_DEVICE_UPGRADE_STATUS_UPD  "tuya.device.upgrade.status.update"

int atop_upgrade_get(const pal_t *pal, const ota_upgrade_request_t *request, ota_upgrade_response_t *response)
{
    if (request == NULL || response == NULL) {
        IOT_LOGE("atop_upgrade_get: request or response is NULL");
        return OPRT_INVALID_PARAMETER;
    }
    if (request->devid == NULL || request->devid[0] == '\0' ||
        request->key == NULL || request->key[0] == '\0') {
        IOT_LOGE("atop_upgrade_get: devid or key is empty");
        return OPRT_INVALID_PARAMETER;
    }

    memset(response, 0, sizeof(ota_upgrade_response_t));

    uint32_t timestamp = (uint32_t)(pal->wal_clock_time() / 1000U);

    cJSON *root = cJSON_CreateObject();
    if (root == NULL) {
        IOT_LOGE("atop_upgrade_get: failed to create JSON object");
        return OPRT_MALLOC_FAILED;
    }
    cJSON_AddNumberToObject(root, "type", request->channel);
    cJSON_AddNumberToObject(root, "t", (double)timestamp);

    char *post_data = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (post_data == NULL) {
        IOT_LOGE("atop_upgrade_get: failed to print JSON");
        return OPRT_MALLOC_FAILED;
    }

    IOT_LOGD("upgrade get post data:%s", post_data);

    atop_base_request_t atop_request = {
        .devid = request->devid,
        .key = request->key,
        .path = "/d.json",
        .timestamp = timestamp,
        .api = ATOP_DEVICE_UPGRADE_GET,
        .version = "4.4",
        .data = (void *)post_data,
        .datalen = strlen(post_data),
        .user_data = NULL,
        .host = request->host,
        .port = request->port,
        .cacert = request->cacert,
        .cert_bundle_attach = request->cert_bundle_attach,
    };

    atop_base_response_t atop_response = {0};
    int rt = atop_base_request(pal, &atop_request, &atop_response);
    cJSON_free(post_data);

    if (rt != OPRT_OK) {
        IOT_LOGE("atop_upgrade_get request error:%d", rt);
        atop_base_response_free(pal, &atop_response);
        return rt;
    }

    cJSON *result = atop_response.result;
    if (result == NULL) {
        /* success=true but result=null → cloud has no upgrade configured for this device */
        IOT_LOGD("atop_upgrade_get: no upgrade available");
        atop_base_response_free(pal, &atop_response);
        return OPRT_OK;   /* no-upgrade is success; response->has_upgrade stays false */
    }

    /* The result object contains firmware upgrade info.
     * Prefer cdnUrl (standard HTTPS with public CA) over httpsUrl
     * (self-signed cert on a non-standard port, needs IoT-DNS CA). */
    const char *url_fields[] = {"cdnUrl", "httpsUrl"};
    const char *chosen_url = NULL;
    for (size_t i = 0; i < sizeof(url_fields) / sizeof(url_fields[0]); i++) {
        cJSON *item = cJSON_GetObjectItem(result, url_fields[i]);
        if (item != NULL && cJSON_IsString(item) && item->valuestring[0] != '\0') {
            chosen_url = item->valuestring;
            break;
        }
    }
    if (chosen_url == NULL) {
        IOT_LOGD("atop_upgrade_get: no cdnUrl/httpsUrl (no upgrade)");
        atop_base_response_free(pal, &atop_response);
        return OPRT_OK;   /* no-upgrade is success; response->has_upgrade stays false */
    }

    response->has_upgrade = true;
    response->url = pal_strdup(pal, chosen_url);

    cJSON *ver = cJSON_GetObjectItem(result, "version");
    if (ver != NULL && cJSON_IsString(ver)) {
        response->version = pal_strdup(pal, ver->valuestring);
    }

    cJSON *size = cJSON_GetObjectItem(result, "size");
    if (size != NULL && cJSON_IsString(size)) {
        response->file_size = atol(size->valuestring);
    } else if (size != NULL && cJSON_IsNumber(size)) {
        response->file_size = (long)size->valuedouble;
    }

    cJSON *type = cJSON_GetObjectItem(result, "type");
    if (type != NULL && cJSON_IsNumber(type)) {
        response->channel = type->valueint;
    } else {
        response->channel = request->channel;
    }

    cJSON *md5 = cJSON_GetObjectItem(result, "md5");
    if (md5 != NULL && cJSON_IsString(md5)) {
        response->md5 = pal_strdup(pal, md5->valuestring);
    }

    cJSON *hmac = cJSON_GetObjectItem(result, "hmac");
    if (hmac != NULL && cJSON_IsString(hmac)) {
        response->hmac = pal_strdup(pal, hmac->valuestring);
    }

    atop_base_response_free(pal, &atop_response);

    IOT_LOGI("atop_upgrade_get: upgrade available, version=%s, size=%ld",
             response->version ? response->version : "?", response->file_size);
    return OPRT_OK;
}

void atop_upgrade_get_response_free(const pal_t *pal, ota_upgrade_response_t *response)
{
    if (response == NULL) {
        return;
    }
    if (response->version) pal->free(response->version);
    if (response->url)     pal->free(response->url);
    if (response->md5)     pal->free(response->md5);
    if (response->hmac)    pal->free(response->hmac);
    memset(response, 0, sizeof(ota_upgrade_response_t));
}

int atop_version_update(const pal_t *pal, const ota_version_update_request_t *request)
{
    if (request == NULL) {
        return OPRT_INVALID_PARAMETER;
    }
    if (request->devid == NULL || request->devid[0] == '\0' ||
        request->key == NULL || request->key[0] == '\0' ||
        request->sw_ver == NULL || request->sw_ver[0] == '\0') {
        IOT_LOGE("atop_version_update: devid, key, or sw_ver is empty");
        return OPRT_INVALID_PARAMETER;
    }

    const char *pv = (request->pv != NULL && request->pv[0] != '\0') ? request->pv : "2.3";
    const char *bv = (request->bv != NULL && request->bv[0] != '\0') ? request->bv : "2.0";

    uint32_t timestamp = (uint32_t)(pal->wal_clock_time() / 1000U);

    /* versions is a JSON string (doubly-escaped) containing an array */
    #define VER_UPDATE_BUF_LEN 256
    char *post_data = (char *)pal->malloc(VER_UPDATE_BUF_LEN);
    if (post_data == NULL) {
        IOT_LOGE("atop_version_update: malloc failed");
        return OPRT_MALLOC_FAILED;
    }

    int write_len = snprintf(post_data, VER_UPDATE_BUF_LEN,
        "{\"versions\":\"[{\\\"otaChannel\\\":%d,\\\"protocolVer\\\":\\\"%s\\\","
        "\\\"baselineVer\\\":\\\"%s\\\",\\\"softVer\\\":\\\"%s\\\"}]\",\"t\":%" PRIu32 "}",
        request->channel, pv, bv, request->sw_ver, timestamp);
    if (write_len < 0 || (size_t)write_len >= VER_UPDATE_BUF_LEN) {
        IOT_LOGE("atop_version_update: failed to build post data, write_len=%d", write_len);
        pal->free(post_data);
        return OPRT_COMMUNICATION_ERROR;
    }

    IOT_LOGD("version update post data:%s", post_data);

    atop_base_request_t atop_request = {
        .devid = request->devid,
        .key = request->key,
        .path = "/d.json",
        .timestamp = timestamp,
        .api = ATOP_DEVICE_VERSIONS_UPDATE,
        .version = "4.1",
        .data = (void *)post_data,
        .datalen = strlen(post_data),
        .user_data = NULL,
        .host = request->host,
        .port = request->port,
        .cacert = request->cacert,
        .cert_bundle_attach = request->cert_bundle_attach,
    };

    atop_base_response_t atop_response = {0};
    int rt = atop_base_request(pal, &atop_request, &atop_response);
    pal->free(post_data);

    if (rt != OPRT_OK) {
        IOT_LOGE("atop_version_update request error:%d", rt);
        atop_base_response_free(pal, &atop_response);
        return rt;
    }

    /* OPRT_OK from atop_base_request() implies success == true -- a rejected
     * envelope now returns OPRT_ATOP_BUSINESS_ERROR and is caught above. */
    atop_base_response_free(pal, &atop_response);

    IOT_LOGD("atop_version_update: success");
    return OPRT_OK;
}

int atop_upgrade_status_update(const pal_t *pal, const ota_status_update_request_t *request)
{
    if (request == NULL) {
        return OPRT_INVALID_PARAMETER;
    }
    if (request->devid == NULL || request->devid[0] == '\0' ||
        request->key == NULL || request->key[0] == '\0') {
        IOT_LOGE("atop_upgrade_status_update: devid or key is empty");
        return OPRT_INVALID_PARAMETER;
    }

    uint32_t timestamp = (uint32_t)(pal->wal_clock_time() / 1000U);

    #define STATUS_UPD_BUF_LEN 128
    char *post_data = (char *)pal->malloc(STATUS_UPD_BUF_LEN);
    if (post_data == NULL) {
        IOT_LOGE("atop_upgrade_status_update: malloc failed");
        return OPRT_MALLOC_FAILED;
    }

    int write_len = snprintf(post_data, STATUS_UPD_BUF_LEN,
        "{\"type\":%d,\"upgradeStatus\":%d,\"t\":%" PRIu32 "}",
        request->channel, (int)request->status, timestamp);
    if (write_len < 0 || (size_t)write_len >= STATUS_UPD_BUF_LEN) {
        pal->free(post_data);
        return OPRT_COMMUNICATION_ERROR;
    }

    IOT_LOGD("upgrade status update post data:%s", post_data);

    atop_base_request_t atop_request = {
        .devid = request->devid,
        .key = request->key,
        .path = "/d.json",
        .timestamp = timestamp,
        .api = ATOP_DEVICE_UPGRADE_STATUS_UPD,
        .version = "4.1",
        .data = (void *)post_data,
        .datalen = strlen(post_data),
        .user_data = NULL,
        .host = request->host,
        .port = request->port,
        .cacert = request->cacert,
        .cert_bundle_attach = request->cert_bundle_attach,
    };

    atop_base_response_t atop_response = {0};
    int rt = atop_base_request(pal, &atop_request, &atop_response);
    pal->free(post_data);

    if (rt != OPRT_OK) {
        IOT_LOGE("atop_upgrade_status_update request error:%d", rt);
        atop_base_response_free(pal, &atop_response);
        return rt;
    }

    /* OPRT_OK from atop_base_request() implies success == true -- a rejected
     * envelope now returns OPRT_ATOP_BUSINESS_ERROR and is caught above. */
    atop_base_response_free(pal, &atop_response);

    IOT_LOGD("atop_upgrade_status_update: success (channel=%d, status=%d)",
              request->channel, (int)request->status);
    return OPRT_OK;
}
