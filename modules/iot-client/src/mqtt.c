#include "mqtt.h"
/* Transport knob defaults (AGENTIC_KIT_MQTT_MAX_PACKET_SIZE etc.) live in
 * include/iot_client_config_defaults.h. */
#include "iot_internal.h"

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>

#include "core_mqtt.h"

// Shared TLS transport (mbedTLS lives entirely inside common/tls).
#include "tls.h"

// Network context structure definition with TLS support
struct NetworkContext {
    void *tcp_handle;
    bool use_tls;
    tls_t *tls;                  // NULL when use_tls is false
    struct mqtt_client *client;  // Pointer to parent mqtt_client for callback access
};

#define MAX_BROKER_HOST_LEN 64
#define MAX_CLIENT_ID_LEN   32
#define MAX_USERNAME_LEN    32
#define MAX_PASSWORD_LEN    20
#define MAX_TOPIC_LEN       64
#define MQTT_QOS_RECORD_COUNT 4
/* Integrator knobs with documented defaults; see iot_client_config_defaults.h. */
#define MQTT_PUBLISH_QUEUE_CAPACITY AGENTIC_KIT_MQTT_PUBLISH_QUEUE_CAPACITY
#define MQTT_PUBACK_LIVENESS_MS AGENTIC_KIT_MQTT_PUBACK_LIVENESS_MS

typedef struct {
    char topic[MAX_TOPIC_LEN];
    uint8_t *payload;
    size_t payload_len;
    mqtt_publish_completion_t completion;
} mqtt_queued_publish_t;

typedef struct {
    uint16_t packet_id;
    uint32_t timeout_ms;
    uint64_t sent_at_ms;
    iot_publish_ack_callback_t callback;
    void *user_data;
} mqtt_pending_publish_t;

// MQTT client structure
struct mqtt_client {
    MQTTContext_t mqtt_context;
    NetworkContext_t network_context;
    TransportInterface_t transport;
    MQTTFixedBuffer_t fixed_buffer;
    uint8_t *buffer;

    // QoS1 and QoS2 publish records
    MQTTPubAckInfo_t incoming_publish_records[MQTT_QOS_RECORD_COUNT];
    MQTTPubAckInfo_t outgoing_publish_records[MQTT_QOS_RECORD_COUNT];
    mqtt_pending_publish_t pending[MQTT_QOS_RECORD_COUNT];

    /* Producers share the queue. Only the processing thread touches MQTT state. */
    void *queue_mutex;
    mqtt_queued_publish_t queue[MQTT_PUBLISH_QUEUE_CAPACITY];
    size_t queue_head;
    size_t queue_count;

    char broker_host[MAX_BROKER_HOST_LEN];
    int broker_port;
    char client_id[MAX_CLIENT_ID_LEN];
    char username[MAX_USERNAME_LEN];
    char password[MAX_PASSWORD_LEN];
    char subscribe_topic[MAX_TOPIC_LEN];
    mqtt_message_callback_t message_callback;
    void *user_data;
    bool connected;               // Queue admission reads this under queue_mutex.
    /* Set when the link is known dead (a failed process loop). Kept separate
     * from `connected`, which still gates the teardown below: clearing that
     * instead would make mqtt_client_disconnect() return early and leak the TLS
     * context and the MQTT buffer. */
    bool link_dead;
    bool use_tls;
    const char *cacert;
    tls_cert_bundle_attach_fn cert_bundle_attach;
    const pal_t *pal;

    // SUBACK tracking
    volatile int suback_status;
};

static uint64_t (*s_timestamp_ms_func)(void) = NULL;

static uint32_t mqtt_get_time_ms(void) {
    if (s_timestamp_ms_func) {
        return (uint32_t)s_timestamp_ms_func();
    }
    return 0;
}

static int32_t transport_send(NetworkContext_t *pNetworkContext,
                              const void *pBuffer,
                              size_t bytesToSend) {
    if (!pNetworkContext) {
        return OPRT_UNINITIALIZED;
    }

    if (pNetworkContext->use_tls) {
        int r = tls_write(pNetworkContext->tls, (const uint8_t *)pBuffer,
                          bytesToSend, 30000 /* 30s */);
        if (r != TLS_OK) {
            IOT_LOGE("TLS write error");
            return OPRT_COMMUNICATION_ERROR;
        }
        return (int32_t)bytesToSend;
    } else {
        if (!pNetworkContext->tcp_handle) {
            return OPRT_COMMUNICATION_ERROR;
        }
        int bytes_sent = pNetworkContext->client->pal->tcp_send(
            pNetworkContext->tcp_handle, (const uint8_t *)pBuffer, bytesToSend,
            AGENTIC_KIT_MQTT_SEND_TIMEOUT_MS);
        if (bytes_sent == PAL_ERR_AGAIN) {
            return 0;
        }
        if (bytes_sent < 0) {
            IOT_LOGE("TCP send failed: %d", bytes_sent);
            return OPRT_COMMUNICATION_ERROR;
        }
        return (int32_t)bytes_sent;
    }
}

// Transport interface receive function (supports both TCP and TLS)
static int32_t transport_recv(NetworkContext_t *pNetworkContext,
                              void *pBuffer,
                              size_t bytesToRecv) {
    if (!pNetworkContext) {
        return OPRT_UNINITIALIZED;
    }

    if (pNetworkContext->use_tls) {
        int n = tls_read(pNetworkContext->tls, (uint8_t *)pBuffer, bytesToRecv,
                         AGENTIC_KIT_MQTT_RECV_TIMEOUT_MS);
        if (n == TLS_ERR_AGAIN) {
            return OPRT_OK;   // no data within timeout: coreMQTT polls again
        }
        if (n <= 0) {
            // n<0: TLS error. n==0: graceful peer close_notify — tls_read maps
            // no-data to TLS_ERR_AGAIN, so 0 here always means the peer closed.
            // Must surface as an error: returning 0 would look like an idle poll
            // and the dead link would only be noticed at the keepalive timeout.
            IOT_LOGE("TLS read error/closed (n=%d)", n);
            return OPRT_COMMUNICATION_ERROR;
        }
        return n;   // >0 bytes
    } else {
        if (!pNetworkContext->tcp_handle) {
            return OPRT_COMMUNICATION_ERROR;
        }
        int bytes_received = pNetworkContext->client->pal->tcp_recv(
            pNetworkContext->tcp_handle, (uint8_t *)pBuffer, bytesToRecv,
            AGENTIC_KIT_MQTT_RECV_TIMEOUT_MS);
        if (bytes_received == PAL_ERR_AGAIN) {
            return OPRT_OK;
        }
        if (bytes_received < 0) {
            IOT_LOGE("TCP recv failed: %d", bytes_received);
            return OPRT_COMMUNICATION_ERROR;
        }
        if (bytes_received == 0) {
            /* 0 is EOF per the PAL contract (pal.h) -- the peer closed. Same
             * reasoning as the TLS branch above: handing coreMQTT a 0 reads as
             * an idle poll, so a dropped link would go unnoticed until the
             * 60 s keepalive expired. This branch used to be the asymmetric
             * one; only mqtt_disable_tls=true builds ever reached it. */
            IOT_LOGE("TCP peer closed the connection");
            return OPRT_COMMUNICATION_ERROR;
        }
        return (int32_t)bytes_received;
    }
}

// Parse broker URL (tcp://host:port)
static int parse_broker_url(const char *url, char *host, int *port) {
    const char *host_start = strstr(url, "://");
    if (!host_start) {
        return OPRT_INVALID_PARAMETER;
    }
    host_start += 3;

    const char *port_start = strchr(host_start, ':');
    if (!port_start) {
        return OPRT_INVALID_PARAMETER;
    }

    size_t host_len = port_start - host_start;
    if (host_len >= MAX_BROKER_HOST_LEN) {
        return OPRT_INVALID_PARAMETER;
    }

    strncpy(host, host_start, host_len);
    host[host_len] = '\0';

    *port = atoi(port_start + 1);
    return OPRT_OK;
}

// Establish TCP connection to broker (non-TLS)
static void *connect_to_broker(mqtt_client *client) {
    void *handle = client->pal->tcp_connect(client->broker_host, (uint16_t)client->broker_port,
                                            AGENTIC_KIT_MQTT_CONNECT_TIMEOUT_MS);
    if (!handle) {
        IOT_LOGE("Failed to connect to broker %s:%d", client->broker_host, client->broker_port);
        return NULL;
    }
    IOT_LOGI("TCP connection established to %s:%d", client->broker_host, client->broker_port);
    return handle;
}

// Returns: OPRT_OK on success, OPRT_TLS_HANDSHAKE_FAILED on failure.
static int connect_to_broker_tls(NetworkContext_t *network_ctx, const char *host, int port,
                                 const char *cacert, tls_cert_bundle_attach_fn cert_bundle_attach) {
    bool has_cacert = (cacert && cacert[0] != '\0');
    if (!has_cacert && !cert_bundle_attach) {
        IOT_LOGW("No CA certificate provided - server verification disabled");
    }

    tls_config_t cfg = {
        .host         = host,
        .port         = (uint16_t)port,
        .sni          = host,
        .cacert       = has_cacert ? cacert : NULL,
        .cert_bundle_attach = cert_bundle_attach,
        .verify       = TLS_VERIFY_NONE,   // no CA -> no verification (legacy behaviour)
        .force_tls12  = true,
        .ciphersuites = tls_ciphersuites_tuya_default(),
        .connect_timeout_ms = AGENTIC_KIT_MQTT_CONNECT_TIMEOUT_MS,
        .pal          = network_ctx->client->pal,
    };

    network_ctx->tls = tls_connect(&cfg);
    if (!network_ctx->tls) {
        IOT_LOGE("Failed to establish TLS connection to %s:%d", host, port);
        return OPRT_TLS_HANDSHAKE_FAILED;
    }
    network_ctx->use_tls = true;
    IOT_LOGI("TLS connection established to %s:%d", host, port);
    return OPRT_OK;
}

static void tls_cleanup(NetworkContext_t *ctx)
{
    if (!ctx->tls) {
        return;
    }
    tls_close(ctx->tls);   // sends close_notify, closes the socket, frees state
    ctx->tls = NULL;
    ctx->tcp_handle = NULL;
}

/* Retire the Packet ID on ACK or close before invoking its callback. */
static void mqtt_complete_pending(mqtt_client *client, size_t i,
                                  iot_publish_ack_result_t result)
{
    mqtt_pending_publish_t completed = client->pending[i];
    client->pending[i] = (mqtt_pending_publish_t){0};
    if (completed.callback) {
        completed.callback(completed.packet_id, result, completed.user_data);
    }
}

static void mqtt_event_callback(MQTTContext_t *pMqttContext,
                                MQTTPacketInfo_t *pPacketInfo,
                                MQTTDeserializedInfo_t *pDeserializedInfo) {
    NetworkContext_t *pNetworkContext = (NetworkContext_t *)pMqttContext->transportInterface.pNetworkContext;
    if (!pNetworkContext || !pNetworkContext->client) {
        IOT_LOGW("mqtt_event_callback: invalid network context");
        return;
    }

    mqtt_client *client = pNetworkContext->client;

    IOT_LOGD("MQTT event callback: packet type = 0x%02X", pPacketInfo->type);

    if ((pPacketInfo->type & 0xF0U) == MQTT_PACKET_TYPE_PUBLISH) {
        MQTTPublishInfo_t *pPublish = pDeserializedInfo->pPublishInfo;
        IOT_LOGI("Received PUBLISH: topic=%.*s, payload_len=%u",
                 (int)pPublish->topicNameLength, pPublish->pTopicName, (unsigned)pPublish->payloadLength);
        if (client->message_callback) {
            client->message_callback(pPublish->pTopicName, pPublish->topicNameLength,
                                   pPublish->pPayload, pPublish->payloadLength,
                                   client->user_data);
        }
    } else if (pPacketInfo->type == MQTT_PACKET_TYPE_SUBACK) {
        // Parse SUBACK: remaining data contains packet_id (2 bytes) + return codes
        // pPacketInfo->pRemainingData points to variable header + payload
        if (pPacketInfo->remainingLength >= 3) {
            // Skip packet ID (2 bytes), get first return code
            uint8_t return_code = pPacketInfo->pRemainingData[2];
            if (return_code == 0x80) {
                IOT_LOGE("Received SUBACK with failure code 0x%02X", return_code);
                client->suback_status = return_code;
            } else {
                IOT_LOGI("Received SUBACK with granted QoS %d", return_code);
                client->suback_status = 0;
            }
        } else {
            IOT_LOGW("Received SUBACK with invalid length");
            client->suback_status = 0x80;
        }
    } else if (pPacketInfo->type == MQTT_PACKET_TYPE_PINGRESP) {
        /* MQTT_ReceiveLoop delivers validated PINGRESPs to the callback. */
        pMqttContext->waitingForPingResp = false;
    } else if (pPacketInfo->type == MQTT_PACKET_TYPE_PUBACK) {
        uint16_t packet_id = pDeserializedInfo->packetIdentifier;
        IOT_LOGD("Received PUBACK (packet id=%u)", (unsigned)packet_id);
        for (size_t i = 0; i < MQTT_QOS_RECORD_COUNT; i++) {
            mqtt_pending_publish_t *pending = &client->pending[i];
            if (pending->packet_id == packet_id) {
                /* The broker's confirmation is in hand, so report RECEIVED even
                 * when the deadline has passed: the deadline is evaluated again
                 * below only for entries whose PUBACK never arrived, and a
                 * confirmation that races the deadline must not read as a
                 * timeout (the app would re-send an accepted message). */
                mqtt_complete_pending(client, i, IOT_PUBLISH_ACK_RECEIVED);
                break;
            }
        }
    }
}

// Create MQTT client with full configuration
mqtt_client *mqtt_client_create_with_config(const mqtt_client_config_t *config) {
    if (!config) {
        IOT_LOGE("Invalid parameters for MQTT client creation");
        return NULL;
    }
    if (!config->pal) {
        IOT_LOGE("mqtt_client_create_with_config: config->pal is NULL");
        return NULL;
    }
    if (!config->broker_url || !config->client_id ||
        !config->password || !config->subscribe_topic) {
        IOT_LOGE("Invalid parameters for MQTT client creation");
        return NULL;
    }

    const pal_t *pal = config->pal;
    mqtt_client *client = (mqtt_client *)pal->malloc(sizeof(mqtt_client));
    if (!client) {
        IOT_LOGE("Failed to allocate memory for MQTT client");
        return NULL;
    }
    memset(client, 0, sizeof(mqtt_client));
    client->pal = pal;

    // Parse broker URL
    if (parse_broker_url(config->broker_url, client->broker_host, &client->broker_port) != 0) {
        IOT_LOGE("Failed to parse broker URL: %s", config->broker_url);
        client->pal->free(client);
        return NULL;
    }

    // Detect if TLS should be used
    client->use_tls = (strncmp(config->broker_url, "mqtts://", 8) == 0 ||
                       strncmp(config->broker_url, "ssl://", 6) == 0);

    if (client->use_tls) {
        if (config->tls_config && config->tls_config->cacert && config->tls_config->cacert[0] != '\0') {
            client->cacert = config->tls_config->cacert;
            IOT_LOGI("TLS enabled with CA cert PEM");
        } else {
            client->cacert = NULL;
            if (config->tls_config && config->tls_config->cert_bundle_attach) {
                IOT_LOGI("TLS enabled with platform cert bundle");
            } else {
                IOT_LOGW("TLS enabled without CA certificate - server verification disabled");
            }
        }
        if (config->tls_config)
            client->cert_bundle_attach = config->tls_config->cert_bundle_attach;
    }

    // Copy client configuration
    strncpy(client->client_id, config->client_id, sizeof(client->client_id) - 1);
    client->client_id[sizeof(client->client_id) - 1] = '\0';
    // Use separate username if provided, otherwise use client_id
    if (config->username && strlen(config->username) > 0) {
        strncpy(client->username, config->username, sizeof(client->username) - 1);
    } else {
        strncpy(client->username, config->client_id, sizeof(client->username) - 1);
    }
    client->username[sizeof(client->username) - 1] = '\0';
    strncpy(client->password, config->password, sizeof(client->password) - 1);
    client->password[sizeof(client->password) - 1] = '\0';
    strncpy(client->subscribe_topic, config->subscribe_topic, sizeof(client->subscribe_topic) - 1);
    client->subscribe_topic[sizeof(client->subscribe_topic) - 1] = '\0';
    client->message_callback = config->callback;
    client->user_data = config->user_data;
    client->connected = false;

    // Buffer is lazy-allocated on connect to avoid 4 KB inline footprint
    client->buffer = NULL;
    client->fixed_buffer.pBuffer = NULL;
    client->fixed_buffer.size = 0;

    // Setup transport interface
    client->queue_mutex = pal->mutex_create();
    if (!client->queue_mutex) {
        IOT_LOGE("Failed to create MQTT publish queue mutex");
        pal->free(client);
        return NULL;
    }

    client->transport.send = transport_send;
    client->transport.recv = transport_recv;
    client->transport.pNetworkContext = &client->network_context;
    IOT_LOGI("MQTT client created for broker %s:%d (TLS: %s), clientId: %s, username: %s",
             client->broker_host, client->broker_port, client->use_tls ? "yes" : "no",
             client->client_id, client->username);
    return client;
}

// Release the lazy MQTT fixed buffer; safe to call when buffer is already NULL.
static void release_mqtt_buffer(mqtt_client *client) {
    if (!client->buffer) {
        return;
    }
    client->pal->free(client->buffer);
    client->buffer = NULL;
    client->fixed_buffer.pBuffer = NULL;
    client->fixed_buffer.size = 0;
}

/* Record what an MQTTStatus says about the transport underneath, for the
 * DISCONNECT-suppression check in mqtt_client_disconnect().
 *
 * Only these three mean the socket is gone. MQTTBadResponse (a malformed packet
 * arrived) and MQTTIllegalState (QoS bookkeeping hit an impossible state) are
 * protocol faults on a perfectly healthy socket -- suppressing the DISCONNECT
 * for those strands the session on the broker until the 60 s keepalive expires,
 * and since the clientId is the devid, the next reconnect races that stale
 * session.
 *
 * A completed exchange clears the flag again, which matters just as much: the
 * flag is read at teardown, possibly long after the failure, so latch-only
 * would let one transient error the caller retried past suppress the DISCONNECT
 * for the rest of a demonstrably live session -- the same race from the other
 * end. Every call site reports its status, success included. */
static void mqtt_note_transport_state(mqtt_client *client, MQTTStatus_t status)
{
    if (status == MQTTRecvFailed || status == MQTTSendFailed ||
        status == MQTTKeepAliveTimeout) {
        client->link_dead = true;
    } else if (status == MQTTSuccess || status == MQTTNeedMoreBytes) {
        client->link_dead = false;
    }
}

/* Unwind a half-built connection: drop the transport, hand back the MQTT buffer.
 * Shared by the three failure points that sit between a live socket and a usable
 * MQTT session (Init, InitStatefulQoS, Connect), which were three byte-identical
 * copies -- a fix applied to one of them could silently miss the other two.
 * Returns the error so each site stays a single `return`. */
static int mqtt_abort_connect(mqtt_client *client)
{
    if (client->use_tls) {
        tls_cleanup(&client->network_context);
    } else {
        client->pal->tcp_close(client->network_context.tcp_handle);
        client->network_context.tcp_handle = NULL;
    }
    release_mqtt_buffer(client);
    return OPRT_COMMUNICATION_ERROR;
}

// Connect to MQTT broker
int mqtt_client_connect(mqtt_client *client) {
    if (!client) {
        return OPRT_INVALID_PARAMETER;
    }

    s_timestamp_ms_func = client->pal->time_ms;

    // Allocate the MQTT fixed buffer on demand (freed on disconnect/destroy)
    if (!client->buffer) {
        client->buffer = client->pal->malloc(AGENTIC_KIT_MQTT_MAX_PACKET_SIZE);
        if (!client->buffer) {
            IOT_LOGE("Failed to allocate MQTT buffer (%u bytes)", AGENTIC_KIT_MQTT_MAX_PACKET_SIZE);
            return OPRT_MALLOC_FAILED;
        }
        client->fixed_buffer.pBuffer = client->buffer;
        client->fixed_buffer.size = AGENTIC_KIT_MQTT_MAX_PACKET_SIZE;
    }

    // Set client pointer in network context for callback access
    client->network_context.client = client;

    // Establish connection (TCP or TLS)
    if (client->use_tls) {
        int tls_ret = connect_to_broker_tls(&client->network_context, client->broker_host,
                                            client->broker_port, client->cacert,
                                            client->cert_bundle_attach);
        if (tls_ret != 0) {
            release_mqtt_buffer(client);
            return tls_ret;
        }
    } else {
        client->network_context.tcp_handle = connect_to_broker(client);
        if (!client->network_context.tcp_handle) {
            release_mqtt_buffer(client);
            return OPRT_COMMUNICATION_ERROR;
        }
        client->network_context.use_tls = false;
    }

    // Initialize MQTT context
    MQTTStatus_t status = MQTT_Init(&client->mqtt_context, &client->transport,
                                    mqtt_get_time_ms, mqtt_event_callback, &client->fixed_buffer);
    if (status != MQTTSuccess) {
        IOT_LOGE("MQTT_Init failed: %s (%d)", MQTT_Status_strerror(status), status);
        return mqtt_abort_connect(client);
    }

    // Initialize QoS1 and QoS2 support
    status = MQTT_InitStatefulQoS(&client->mqtt_context,
                                   client->outgoing_publish_records,
                                   MQTT_QOS_RECORD_COUNT,
                                   client->incoming_publish_records,
                                   MQTT_QOS_RECORD_COUNT);
    if (status != MQTTSuccess) {
        IOT_LOGE("MQTT_InitStatefulQoS failed: %s (%d)", MQTT_Status_strerror(status), status);
        return mqtt_abort_connect(client);
    }
    IOT_LOGI("QoS1 and QoS2 support initialized");

    // Setup CONNECT packet
    MQTTConnectInfo_t connect_info = {0};
    connect_info.cleanSession = true;
    connect_info.keepAliveSeconds = 60;
    connect_info.pClientIdentifier = client->client_id;
    connect_info.clientIdentifierLength = strlen(client->client_id);
    connect_info.pUserName = client->username;
    connect_info.userNameLength = strlen(client->username);
    connect_info.pPassword = client->password;
    connect_info.passwordLength = strlen(client->password);

    IOT_LOGI("MQTT CONNECT packet:");
    IOT_LOGI("  clientId : [%u] %s", (unsigned)connect_info.clientIdentifierLength, connect_info.pClientIdentifier);
    IOT_LOGI("  username : [%u] %s", (unsigned)connect_info.userNameLength, connect_info.pUserName);
    IOT_LOGI("  password : [%u] ****", (unsigned)connect_info.passwordLength);
    IOT_LOGI("  keepAlive: %u s, cleanSession: %d", connect_info.keepAliveSeconds, connect_info.cleanSession);

    bool sessionPresent = false;
    status = MQTT_Connect(&client->mqtt_context, &connect_info, NULL,
                         AGENTIC_KIT_MQTT_SEND_TIMEOUT_MS, &sessionPresent);

    if (status != MQTTSuccess) {
        IOT_LOGE("MQTT_Connect failed: %s (%d)", MQTT_Status_strerror(status), status);
        return mqtt_abort_connect(client);
    }

    client->pal->mutex_lock(client->queue_mutex);
    client->connected = true;
    client->pal->mutex_unlock(client->queue_mutex);
    client->link_dead = false;
    IOT_LOGI("Successfully connected to MQTT broker");
    return OPRT_OK;
}

// Subscribe to topic
int mqtt_client_subscribe(mqtt_client *client) {
    if (!client) {
        return OPRT_INVALID_PARAMETER;
    }
    if (!client->connected) {
        return OPRT_UNINITIALIZED;
    }

    MQTTSubscribeInfo_t subscribe_info = {0};
    subscribe_info.qos = MQTTQoS1;
    subscribe_info.pTopicFilter = client->subscribe_topic;
    subscribe_info.topicFilterLength = strlen(client->subscribe_topic);

    // Reset SUBACK status before subscribe
    client->suback_status = -1;

    uint16_t packet_id = MQTT_GetPacketId(&client->mqtt_context);
    MQTTStatus_t status = MQTT_Subscribe(&client->mqtt_context, &subscribe_info, 1, packet_id);
    mqtt_note_transport_state(client, status);

    if (status != MQTTSuccess) {
        IOT_LOGE("MQTT_Subscribe failed: %s (%d)", MQTT_Status_strerror(status), status);
        return OPRT_COMMUNICATION_ERROR;
    }

    IOT_LOGI("Subscribe request sent for topic: %s, waiting for SUBACK...", client->subscribe_topic);

    int retries = 50;
    while (retries-- > 0) {
        status = MQTT_ProcessLoop(&client->mqtt_context);
        mqtt_note_transport_state(client, status);
        if (status == MQTTSuccess) {
            if (client->suback_status == 0) {
                IOT_LOGI("Successfully subscribed to topic: %s", client->subscribe_topic);
                return OPRT_OK;
            }
            if (client->suback_status > 0) {
                IOT_LOGE("Subscription rejected by broker: code 0x%02X", client->suback_status);
                return OPRT_COMMUNICATION_ERROR;
            }
        } else if (status != MQTTNeedMoreBytes) {
            IOT_LOGE("MQTT_ProcessLoop failed while waiting for SUBACK: %s (%d)", MQTT_Status_strerror(status), status);
            return OPRT_COMMUNICATION_ERROR;
        }
        usleep(100000);
    }

    IOT_LOGE("Timeout waiting for SUBACK");
    return OPRT_COMMUNICATION_ERROR;
}

int mqtt_client_enqueue_publish(mqtt_client *client, const char *topic,
                                uint8_t *message, size_t message_len,
                                const mqtt_publish_completion_t *completion)
{
    if (!client || !topic || (!message && message_len) ||
        (completion && completion->ack_callback && completion->sent_callback)) {
        return OPRT_INVALID_PARAMETER;
    }
    if (message_len > AGENTIC_KIT_MQTT_MAX_PACKET_SIZE) {
        return OPRT_MQTT_PAYLOAD_TOO_LARGE;
    }
    size_t topic_len = strlen(topic);
    if (topic_len == 0 || topic_len >= MAX_TOPIC_LEN) {
        return OPRT_INVALID_PARAMETER;
    }

    const pal_t *pal = client->pal;
    pal->mutex_lock(client->queue_mutex);
    if (!client->connected) {
        pal->mutex_unlock(client->queue_mutex);
        return OPRT_UNINITIALIZED;
    }
    if (client->queue_count == MQTT_PUBLISH_QUEUE_CAPACITY) {
        pal->mutex_unlock(client->queue_mutex);
        return OPRT_MQTT_QUEUE_FULL;
    }
    size_t tail = (client->queue_head + client->queue_count) % MQTT_PUBLISH_QUEUE_CAPACITY;
    mqtt_queued_publish_t *queued = &client->queue[tail];
    *queued = (mqtt_queued_publish_t){
        .payload = message,
        .payload_len = message_len,
    };
    if (completion) queued->completion = *completion;
    memcpy(queued->topic, topic, topic_len + 1);
    client->queue_count++;
    pal->mutex_unlock(client->queue_mutex);
    return OPRT_OK;
}

int mqtt_client_publish(mqtt_client *client, const char *topic,
                        const uint8_t *message, size_t message_len)
{
    if (!client || !topic || (!message && message_len)) {
        return OPRT_INVALID_PARAMETER;
    }
    if (message_len > AGENTIC_KIT_MQTT_MAX_PACKET_SIZE) {
        return OPRT_MQTT_PAYLOAD_TOO_LARGE;
    }
    uint8_t *copy = NULL;
    if (message_len) {
        copy = client->pal->malloc(message_len);
        if (!copy) return OPRT_MALLOC_FAILED;
        memcpy(copy, message, message_len);
    }
    int result = mqtt_client_enqueue_publish(client, topic, copy, message_len, NULL);
    if (result != OPRT_OK) client->pal->free(copy);
    return result;
}

static bool mqtt_take_publish(mqtt_client *client, mqtt_queued_publish_t *queued)
{
    const pal_t *pal = client->pal;
    pal->mutex_lock(client->queue_mutex);
    bool available = client->queue_count != 0;
    if (available) {
        *queued = client->queue[client->queue_head];
        client->queue[client->queue_head] = (mqtt_queued_publish_t){0};
        client->queue_head = (client->queue_head + 1) % MQTT_PUBLISH_QUEUE_CAPACITY;
        client->queue_count--;
    }
    pal->mutex_unlock(client->queue_mutex);
    return available;
}

static MQTTStatus_t mqtt_send_queued_publishes(mqtt_client *client)
{
    for (size_t i = 0; i < MQTT_QOS_RECORD_COUNT; i++) {
        mqtt_pending_publish_t *pending = &client->pending[i];
        if (pending->packet_id) continue;

        mqtt_queued_publish_t queued;
        if (!mqtt_take_publish(client, &queued)) break;

        MQTTPublishInfo_t publish_info = {
            .qos = MQTTQoS1,
            .pTopicName = queued.topic,
            .topicNameLength = strlen(queued.topic),
            .pPayload = queued.payload,
            .payloadLength = queued.payload_len,
        };
        uint16_t packet_id = MQTT_GetPacketId(&client->mqtt_context);
        MQTTStatus_t status = MQTT_Publish(&client->mqtt_context, &publish_info, packet_id);
        mqtt_note_transport_state(client, status);
        uint64_t sent_at_ms = status == MQTTSuccess ? client->pal->time_ms() : 0;
        client->pal->free(queued.payload);
        const mqtt_publish_completion_t *completion = &queued.completion;
        if (completion->sent_callback) {
            completion->sent_callback(status == MQTTSuccess, completion->user_data);
        }

        if (status != MQTTSuccess) {
            IOT_LOGE("MQTT_Publish failed: %s (%d)", MQTT_Status_strerror(status), status);
            if (completion->ack_callback) {
                completion->ack_callback(packet_id, IOT_PUBLISH_ACK_SEND_FAILED, completion->user_data);
            }
            return status;
        }

        *pending = (mqtt_pending_publish_t){
            .packet_id = packet_id,
            .timeout_ms = completion->ack_timeout_ms,
            .sent_at_ms = sent_at_ms,
            .callback = completion->ack_callback,
            .user_data = completion->ack_callback ? completion->user_data : NULL,
        };
        IOT_LOGD("Published message to topic: %s", queued.topic);
    }
    return MQTTSuccess;
}

static bool mqtt_expire_publish_acks(mqtt_client *client)
{
    uint64_t ages_ms[MQTT_QOS_RECORD_COUNT] = {0};
    uint64_t oldest_age_ms = 0;
    uint64_t now_ms = client->pal->time_ms();
    bool stalled = false;
    for (size_t i = 0; i < MQTT_QOS_RECORD_COUNT; i++) {
        const mqtt_pending_publish_t *pending = &client->pending[i];
        if (!pending->packet_id) continue;
        ages_ms[i] = now_ms - pending->sent_at_ms;
        if (ages_ms[i] > oldest_age_ms) oldest_age_ms = ages_ms[i];
        stalled |= ages_ms[i] >= MQTT_PUBACK_LIVENESS_MS;
    }

    /* A delayed poll can cross several deadlines. Expire callbacks only
     * through the first connection deadline, then close the remaining ones. */
    uint64_t overdue_ms = stalled ? oldest_age_ms - MQTT_PUBACK_LIVENESS_MS : 0;
    for (size_t i = 0; i < MQTT_QOS_RECORD_COUNT; i++) {
        mqtt_pending_publish_t *pending = &client->pending[i];
        if (pending->callback && ages_ms[i] >= overdue_ms &&
            ages_ms[i] - overdue_ms >= pending->timeout_ms) {
            /* Keep the Packet ID reserved while the session can receive a late PUBACK. */
            mqtt_pending_publish_t expired = *pending;
            pending->callback = NULL;
            pending->user_data = NULL;
            expired.callback(expired.packet_id, IOT_PUBLISH_ACK_TIMEOUT, expired.user_data);
        }
    }
    return stalled;
}

static int32_t mqtt_receive_buffered_only(NetworkContext_t *network, void *buffer, size_t length)
{
    (void)network;
    (void)buffer;
    (void)length;
    return 0;
}

static MQTTStatus_t mqtt_drain_received_packets(MQTTContext_t *context)
{
    while (context->index != 0) {
        MQTTPacketInfo_t packet = {0};
        MQTTStatus_t status = MQTT_ProcessIncomingPacketTypeAndLength(
            context->networkBuffer.pBuffer, &context->index, &packet);
        if (status == MQTTNeedMoreBytes) return MQTTSuccess;
        if (status != MQTTSuccess) return status;
        if (packet.remainingLength > context->index - packet.headerLength) return MQTTSuccess;

        /* coreMQTT normally reads before parsing. These complete packets
         * already arrived, so process them without polling the transport or
         * running keepalive on an artificial idle read. */
        TransportRecv_t receive = context->transportInterface.recv;
        context->transportInterface.recv = mqtt_receive_buffered_only;
        status = MQTT_ReceiveLoop(context);
        context->transportInterface.recv = receive;
        if (status != MQTTSuccess) return status;
    }
    return MQTTSuccess;
}

static MQTTStatus_t mqtt_process_receive_batch(MQTTContext_t *context)
{
    MQTTStatus_t status = mqtt_drain_received_packets(context);
    if (status == MQTTSuccess) {
        status = MQTT_ProcessLoop(context);
    }
    return status == MQTTSuccess ? mqtt_drain_received_packets(context) : status;
}

// Process MQTT events
int mqtt_client_process(mqtt_client *client, uint32_t timeout_ms) {
    (void)timeout_ms;
    if (!client) {
        return OPRT_INVALID_PARAMETER;
    }
    if (!client->connected) {
        return OPRT_UNINITIALIZED;
    }
    MQTTStatus_t status = mqtt_send_queued_publishes(client);
    if (status == MQTTSuccess) {
        status = mqtt_process_receive_batch(&client->mqtt_context);
        mqtt_note_transport_state(client, status);
        if (status != MQTTSuccess && status != MQTTNeedMoreBytes) {
            IOT_LOGE("MQTT_ProcessLoop failed: %s (%d)", MQTT_Status_strerror(status), status);
        }
    }

    if (client->link_dead) {
        mqtt_client_disconnect(client);
        return OPRT_COMMUNICATION_ERROR;
    }
    if (mqtt_expire_publish_acks(client)) {
        IOT_LOGW("Closing MQTT connection after %u ms without PUBACK", MQTT_PUBACK_LIVENESS_MS);
        mqtt_client_disconnect(client);
        return OPRT_COMMUNICATION_ERROR;
    }

    return status == MQTTSuccess || status == MQTTNeedMoreBytes ? OPRT_OK : OPRT_COMMUNICATION_ERROR;
}

// Disconnect
void mqtt_client_disconnect(mqtt_client *client) {
    if (!client || !client->connected) {
        return;
    }

    client->pal->mutex_lock(client->queue_mutex);
    client->connected = false;
    client->pal->mutex_unlock(client->queue_mutex);

    /* A DISCONNECT on a link the process loop already found dead cannot arrive.
     * It is not merely useless: coreMQTT reports the failed send at ERROR level,
     * so an app reconnecting on a flaky network would log two errors per cycle
     * for an ordinary teardown. Everything below still runs -- the socket and
     * buffer must be released either way. */
    if (!client->link_dead) {
        MQTT_Disconnect(&client->mqtt_context);
    }

    if (client->use_tls) {
        tls_cleanup(&client->network_context);
    } else {
        if (client->network_context.tcp_handle) {
            client->pal->tcp_close(client->network_context.tcp_handle);
            client->network_context.tcp_handle = NULL;
        }
    }

    release_mqtt_buffer(client);

    mqtt_queued_publish_t queued;
    while (mqtt_take_publish(client, &queued)) {
        client->pal->free(queued.payload);
        const mqtt_publish_completion_t *completion = &queued.completion;
        if (completion->sent_callback) completion->sent_callback(false, completion->user_data);
        if (completion->ack_callback) {
            completion->ack_callback(0, IOT_PUBLISH_ACK_DISCONNECTED, completion->user_data);
        }
    }
    for (size_t i = 0; i < MQTT_QOS_RECORD_COUNT; i++) {
        mqtt_complete_pending(client, i, IOT_PUBLISH_ACK_DISCONNECTED);
    }

    IOT_LOGI("Disconnected from MQTT broker");
}

// Destroy client
void mqtt_client_destroy(mqtt_client *client) {
    if (!client) {
        return;
    }

    if (client->connected) {
        mqtt_client_disconnect(client);
    }

    const pal_t *pal = client->pal;
    pal->mutex_destroy(client->queue_mutex);
    pal->free(client);
}

// Check if connected
bool mqtt_client_is_connected(mqtt_client *client) {
    return client && client->connected;
}
