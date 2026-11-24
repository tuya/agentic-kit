#include "iot_client_message.h"
#include "mqtt.h"
#include "cipher_wrapper.h"
#include "iot_internal.h"
#include "iot_dp_internal.h"
#include "iot_ai_ctrl.h"
#include "cJSON.h"

#include <string.h>
#include <stdio.h>

static void mqtt_message_handler(const char *topic, size_t topic_len,
                                 const uint8_t *payload, size_t payload_len,
                                 void *user_data)
{
    iot_client_t *client = (iot_client_t *)user_data;
    if (!client) return;   /* DP dispatch may run even with no raw message_callback */

    uint8_t *decrypted = (uint8_t *)client->pal->malloc(payload_len);
    if (!decrypted) {
        IOT_LOGE("Failed to allocate buffer for MQTT message decryption");
        return;
    }

    size_t decrypted_len = 0;
    int ret = pv23_decrypt(client->pal, payload, payload_len,
                           (const uint8_t *)client->local_key,
                           decrypted, &decrypted_len);
    if (ret == 0 && decrypted_len > 0) {
        /* Check for cloud device-remove (protocol 11) before DP dispatch:
         * reset notices must work in loose mode (no schema) and must not
         * leak into the DP layer or raw message callback. */
        if (iot_client_message_handle_reset(client, decrypted, decrypted_len)) {
            /* consumed: reset notices never reach the DP layer or raw callback */
        } else if (iot_client_message_handle_ota_confirm(client, decrypted, decrypted_len)) {
            /* consumed: APP-confirmed OTA notices never reach the DP/raw path */
        } else if (iot_ai_ctrl_dispatch(client, decrypted, decrypted_len)) {
            /* consumed: AI control notices never reach the DP/raw path */
        } else if (!iot_dp_dispatch_downlink(client, topic, topic_len, decrypted, decrypted_len)
            && client->message_callback) {
            client->message_callback(topic, topic_len, decrypted, decrypted_len);
        }
    } else {
        /* Decryption failed: never feed raw ciphertext to the DP parser. */
        IOT_LOGW("pv23_decrypt failed (ret=%d), forwarding raw payload", ret);
        if (client->message_callback) {
            client->message_callback(topic, topic_len, payload, payload_len);
        }
    }

    client->pal->free(decrypted);
}

bool iot_client_message_handle_reset(iot_client_t *client,
                                     const uint8_t *bytes, size_t len)
{
    if (!client || !bytes || len == 0) return false;

    cJSON *root = cJSON_ParseWithLength((const char *)bytes, len);
    if (!root) return false;

    cJSON *jproto = cJSON_GetObjectItem(root, "protocol");
    if (!cJSON_IsNumber(jproto) || jproto->valueint != IOT_PROTO_GW_RESET) {
        cJSON_Delete(root);
        return false;
    }

    /* Not opted in: leave protocol 11 on the raw message_callback path,
     * as v0.1.0-v0.3.0 did. */
    if (!client->reset_callback) {
        cJSON_Delete(root);
        return false;
    }

    /* data.gwId: the removed device id. TuyaOpen only logs it; we defensively
     * consume-but-skip if it doesn't match our devid (broker anomaly). */
    cJSON *data = cJSON_GetObjectItem(root, "data");
    if (data) {
        cJSON *jgw = cJSON_GetObjectItem(data, "gwId");
        if (jgw && cJSON_IsString(jgw) && client->devid[0] != '\0') {
            if (strcmp(jgw->valuestring, client->devid) != 0) {
                IOT_LOGW("reset: gwId mismatch (got '%s', expected '%s') — consumed, not ours",
                         jgw->valuestring, client->devid);
                cJSON_Delete(root);
                return true;
            }
        }
    }

    /* Classify: root-level "type":"reset_factory" → factory, else unbind.
     * Mirrors TuyaOpen tuya_iot.c:316-322 (type is on the root object, not
     * inside data). */
    iot_reset_type_t type = IOT_RESET_REMOTE_UNBIND;
    cJSON *jtype = cJSON_GetObjectItem(root, "type");
    if (jtype && cJSON_IsString(jtype) &&
        strcmp(jtype->valuestring, "reset_factory") == 0) {
        type = IOT_RESET_REMOTE_FACTORY;
    }

    IOT_LOGW("reset: device-remove notice received (type=%s)",
             type == IOT_RESET_REMOTE_FACTORY ? "factory" : "unbind");

    client->reset_callback(type, client->reset_user_data);

    cJSON_Delete(root);
    return true;
}

bool iot_client_message_handle_ota_confirm(iot_client_t *client,
                                            const uint8_t *bytes, size_t len)
{
    if (!client || !bytes || len == 0) return false;

    cJSON *root = cJSON_ParseWithLength((const char *)bytes, len);
    if (!root) return false;

    cJSON *jproto = cJSON_GetObjectItem(root, "protocol");
    if (!cJSON_IsNumber(jproto) || jproto->valueint != IOT_PROTO_UPGRADE_REQUEST) {
        cJSON_Delete(root);
        return false;
    }

    /* Not opted in: preserve the pre-callback behavior and expose protocol 15
     * to the raw message_callback for applications that parse it themselves. */
    if (!client->ota_confirm_callback) {
        cJSON_Delete(root);
        return false;
    }

    /* TuyaOpen treats a missing firmwareType as the main firmware channel.
     * A malformed value follows the same default rather than rejecting an
     * otherwise-authenticated cloud notice. */
    int channel = 0;
    cJSON *data = cJSON_GetObjectItem(root, "data");
    cJSON *jchannel = data ? cJSON_GetObjectItem(data, "firmwareType") : NULL;
    if (cJSON_IsNumber(jchannel)) {
        channel = jchannel->valueint;
    }

    IOT_LOGI("ota confirm: app-confirmed upgrade notice received (channel=%d)", channel);
    client->ota_confirm_callback(channel, client->ota_confirm_user_data);

    cJSON_Delete(root);
    return true;
}

static int iot_client_message_try_connect(iot_client_t *client)
{
    /* Connect is rare (not a hot path); the subscribe topic lives on the stack
     * for the call -- mqtt_client_create_with_config copies it (mqtt.c:327), so
     * no malloc/free is needed. */
    char subscribe_topic[64];
    int sn_ret = snprintf(subscribe_topic, sizeof(subscribe_topic),
             "smart/device/in/%s", client->devid);
    if (sn_ret < 0 || (size_t)sn_ret >= (int)sizeof(subscribe_topic)) {
        IOT_LOGE("Failed to build subscribe topic: %d", sn_ret);
        return OPRT_COMMUNICATION_ERROR;
    }

    char password[17] = {0};
    int md5_ret = iot_md5_password(client->secret_key, password);
    if (md5_ret != 0) {
        IOT_LOGE("iot_md5_password failed: %d", md5_ret);
        return OPRT_COMMUNICATION_ERROR;
    }

    mqtt_tls_config_t tls_cfg = { .cacert = client->cacert,
                                  .cert_bundle_attach = client->cert_bundle_attach };
    mqtt_client_config_t mqtt_cfg = {
        .broker_url = client->mqtt_url,
        .client_id = client->devid,
        .username = client->devid,
        .password = password,
        .subscribe_topic = subscribe_topic,
        .callback = mqtt_message_handler,
        .user_data = client,
        .tls_config = &tls_cfg,
        .pal = client->pal,
    };

    client->mqtt = mqtt_client_create_with_config(&mqtt_cfg);
    if (!client->mqtt) {
        IOT_LOGE("Failed to create MQTT client");
        return OPRT_COMMUNICATION_ERROR;
    }

    int ret = mqtt_client_connect(client->mqtt);
    if (ret != 0) {
        IOT_LOGE("Failed to connect to MQTT broker: %d", ret);
        mqtt_client_destroy(client->mqtt);
        client->mqtt = NULL;
        return (ret == OPRT_TLS_HANDSHAKE_FAILED) ? OPRT_TLS_HANDSHAKE_FAILED
                                                  : OPRT_COMMUNICATION_ERROR;
    }

    if (mqtt_client_subscribe(client->mqtt) != 0) {
        IOT_LOGE("Failed to subscribe to %s", subscribe_topic);
        mqtt_client_destroy(client->mqtt);
        client->mqtt = NULL;
        return OPRT_COMMUNICATION_ERROR;
    }

    IOT_LOGI("MQTT connected and subscribed to %s", subscribe_topic);
    return OPRT_OK;
}

int iot_client_message_connect(iot_client_t *client)
{
    if (!client || client->mqtt_url[0] == '\0' || client->devid[0] == '\0') {
        return OPRT_INVALID_PARAMETER;
    }

    /* Already connected is success, not a reason to build a second link.
     * iot_client_message_try_connect() assigns client->mqtt unconditionally, so
     * without this the previous mqtt client, its packet buffer and its open
     * socket leak with no handle left to free them. Easy to hit now that
     * iot_client_connect() is public and documented as *the* way to bring the
     * link up: an app that also left mqtt_auto_connect true calls it on an
     * already-connected client. To force a fresh link, disconnect first. */
    if (client->mqtt && mqtt_client_is_connected(client->mqtt)) {
        IOT_LOGW("iot_client_message_connect: already connected, ignoring "
                 "(call iot_client_disconnect() first to reconnect)");
        return OPRT_OK;
    }

    iot_client_message_disconnect(client);
    return iot_client_message_try_connect(client);
}

void iot_client_message_disconnect(iot_client_t *client)
{
    if (client && client->mqtt) {
        mqtt_client_destroy(client->mqtt);
        client->mqtt = NULL;
    }
}

int iot_client_message_process(iot_client_t *client, uint32_t timeout_ms)
{
    if (!client || !client->mqtt) {
        return OPRT_UNINITIALIZED;
    }
    return mqtt_client_process(client->mqtt, timeout_ms);
}

#define PV23_OVERHEAD 40 /* AAD(12) + IV(12) + TAG(16) */

static int iot_client_message_enqueue(iot_client_t *client,
                                      const uint8_t *data, size_t data_len,
                                      const mqtt_publish_completion_t *completion)
{
    if (!client || !client->mqtt) {
        return OPRT_UNINITIALIZED;
    }
    if (!data || data_len == 0) {
        return OPRT_INVALID_PARAMETER;
    }
    if (data_len > SIZE_MAX - PV23_OVERHEAD ||
        data_len + PV23_OVERHEAD > AGENTIC_KIT_MQTT_MAX_PACKET_SIZE) {
        return OPRT_MQTT_PAYLOAD_TOO_LARGE;
    }

    size_t enc_buf_len = data_len + PV23_OVERHEAD;
    uint8_t *encrypted = (uint8_t *)client->pal->malloc(enc_buf_len);
    if (!encrypted) {
        IOT_LOGE("Failed to allocate buffer for message encryption");
        return OPRT_MALLOC_FAILED;
    }

    size_t encrypted_len = 0;
    int ret = pv23_encrypt(client->pal, data, data_len,
                           (const uint8_t *)client->local_key,
                           encrypted, &encrypted_len);
    if (ret != 0) {
        IOT_LOGE("pv23_encrypt failed: %d", ret);
        client->pal->free(encrypted);
        return OPRT_COMMUNICATION_ERROR;
    }

    /* Outbound topic is a short fixed format (prefix 17 + devid <=31 < 64);
     * build it on the stack per publish (no persistent field), matching the
     * subscribe topic in iot_client_message_try_connect. The publish path
     * already mallocs the ciphertext, so a stack snprintf adds no churn. */
    char pub_topic[64];
    int sn = snprintf(pub_topic, sizeof(pub_topic),
                      "smart/device/out/%s", client->devid);
    if (sn < 0 || (size_t)sn >= sizeof(pub_topic)) {
        IOT_LOGE("Failed to build publish topic: %d", sn);
        client->pal->free(encrypted);
        return OPRT_COMMUNICATION_ERROR;
    }

    ret = mqtt_client_enqueue_publish(client->mqtt, pub_topic, encrypted, encrypted_len, completion);
    if (ret != OPRT_OK) {
        client->pal->free(encrypted);
        return ret;
    }

    IOT_LOGD("Queued encrypted message to %s (%u bytes)",
              pub_topic, (unsigned)encrypted_len);
    return OPRT_OK;
}

int iot_client_message_publish(iot_client_t *client,
                               const uint8_t *data, size_t data_len)
{
    return iot_client_message_enqueue(client, data, data_len, NULL);
}

int iot_client_message_publish_with_ack(iot_client_t *client,
                                       const uint8_t *data, size_t data_len,
                                       uint32_t ack_timeout_ms,
                                       iot_publish_ack_callback_t callback,
                                       void *user_data)
{
    const mqtt_publish_completion_t completion = {
        .ack_timeout_ms = ack_timeout_ms,
        .ack_callback = callback,
        .user_data = user_data,
    };
    return iot_client_message_enqueue(client, data, data_len, &completion);
}

int iot_client_message_publish_with_sent_callback(iot_client_t *client,
                                                 const uint8_t *data, size_t data_len,
                                                 mqtt_publish_sent_callback_t callback,
                                                 void *user_data)
{
    const mqtt_publish_completion_t completion = {
        .sent_callback = callback,
        .user_data = user_data,
    };
    return iot_client_message_enqueue(client, data, data_len, &completion);
}
