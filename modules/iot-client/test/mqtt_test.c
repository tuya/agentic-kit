#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/wait.h>
#include <stdbool.h>

#include "mqtt.h"
#include "iot_client.h"
#include "iot_internal.h"
#include "log.h"
#include "test_log.h"

#define TEST_CLIENT_ID   "mqtt_test_client"
#define TEST_USERNAME    "test_user"
#define TEST_PASSWORD    "test_pass"
#define TEST_TOPIC_SUB   "test/sub"
#define TEST_TOPIC_PUB   "test/pub"

#define MOCK_BROKER_URL      "mqtt://127.0.0.1:11883"
#define MOCK_BROKER_URL_TLS  "ssl://127.0.0.1:18883"

static pid_t mock_pid = -1;
static pid_t mock_tls_pid = -1;
static char *g_cacert = NULL;
static int tests_run = 0;
static int tests_passed = 0;

static volatile bool g_msg_received = false;
static char g_msg_topic[256];
static uint8_t g_msg_payload[1024];
static size_t g_msg_payload_len = 0;

#define RUN_TEST(fn)                                       \
    do {                                                   \
        tests_run++;                                       \
        printf("\n--- [%d] %s ---\n", tests_run, #fn);     \
        if ((fn)() == 0) {                                 \
            tests_passed++;                                \
            printf("  PASS\n");                            \
        } else {                                           \
            printf("  FAIL\n");                            \
        }                                                  \
    } while (0)

static char *load_file(const pal_t *pal, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = pal->malloc(len + 1);
    if (buf) {
        size_t read_len = fread(buf, 1, len, f);
        if (read_len != (size_t)len) {
            pal->free(buf);
            fclose(f);
            return NULL;
        }
        buf[len] = '\0';
    }
    fclose(f);
    return buf;
}

/* ---------- Mock server lifecycle ---------- */

static int start_mock_server(void)
{
    mock_pid = fork();
    if (mock_pid == 0) {
        execlp(PYTHON3_EXEC, PYTHON3_EXEC, MQTT_MOCK_SCRIPT_PATH, NULL);
        perror("execlp failed");
        _exit(1);
    }
    if (mock_pid < 0) {
        perror("fork");
        return -1;
    }
    printf("MQTT mock server started (pid %d), waiting...\n", mock_pid);
    sleep(1);
    return OPRT_OK;
}

static int start_mock_tls_server(void)
{
    mock_tls_pid = fork();
    if (mock_tls_pid == 0) {
        setenv("MQTT_MOCK_USE_TLS", "1", 1);
        execlp(PYTHON3_EXEC, PYTHON3_EXEC, MQTT_MOCK_SCRIPT_PATH, NULL);
        perror("execlp failed");
        _exit(1);
    }
    if (mock_tls_pid < 0) {
        perror("fork");
        return -1;
    }
    printf("MQTT TLS mock server started (pid %d), waiting...\n", mock_tls_pid);
    sleep(1);
    return OPRT_OK;
}

static void stop_mock_server(void)
{
    if (mock_pid > 0) {
        printf("Stopping MQTT mock server (pid %d)...\n", mock_pid);
        kill(mock_pid, SIGTERM);
        waitpid(mock_pid, NULL, 0);
        mock_pid = -1;
    }
}

static void stop_mock_tls_server(void)
{
    if (mock_tls_pid > 0) {
        printf("Stopping MQTT TLS mock server (pid %d)...\n", mock_tls_pid);
        kill(mock_tls_pid, SIGTERM);
        waitpid(mock_tls_pid, NULL, 0);
        mock_tls_pid = -1;
    }
}

/* ---------- Message callback ---------- */

static void test_message_callback(const char *topic, size_t topic_len,
                                  const uint8_t *payload, size_t payload_len,
                                  void *user_data)
{
    (void)user_data;
    if (topic_len < sizeof(g_msg_topic)) {
        memcpy(g_msg_topic, topic, topic_len);
        g_msg_topic[topic_len] = '\0';
    }
    size_t copy_len = payload_len < sizeof(g_msg_payload) ? payload_len : sizeof(g_msg_payload);
    memcpy(g_msg_payload, payload, copy_len);
    g_msg_payload_len = copy_len;
    g_msg_received = true;
}

/* ---------- Test: NULL parameter validation ---------- */

static int test_create_null_params(void)
{
    mqtt_client *c = mqtt_client_create_with_config(NULL);
    if (c != NULL) {
        printf("  expected NULL from mqtt_client_create_with_config(NULL)\n");
        mqtt_client_destroy(c);
        return -1;
    }
    return OPRT_OK;
}

/* ---------- Test: create and destroy ---------- */

static int test_create_destroy(void)
{
    const pal_t *pal = get_default_pal();
    mqtt_client_config_t config = {
        .broker_url      = MOCK_BROKER_URL,
        .client_id       = TEST_CLIENT_ID,
        .password        = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback        = test_message_callback,
        .pal             = pal,
    };
    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  mqtt_client_create_with_config failed\n");
        return -1;
    }
    if (mqtt_client_is_connected(c)) {
        printf("  expected not connected after create\n");
        mqtt_client_destroy(c);
        return -1;
    }
    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: create with config ---------- */

static int test_create_with_config(void)
{
    const pal_t *pal = get_default_pal();
    mqtt_client_config_t config = {
        .broker_url = MOCK_BROKER_URL,
        .client_id = TEST_CLIENT_ID,
        .username = TEST_USERNAME,
        .password = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback = test_message_callback,
        .tls_config = NULL,
        .pal = pal,
    };

    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  mqtt_client_create_with_config failed\n");
        return -1;
    }
    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: connect / disconnect ---------- */

static int test_connect_disconnect(void)
{
    const pal_t *pal = get_default_pal();
    mqtt_client_config_t config = {
        .broker_url      = MOCK_BROKER_URL,
        .client_id       = TEST_CLIENT_ID,
        .password        = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback        = test_message_callback,
        .pal             = pal,
    };
    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  create failed\n");
        return -1;
    }

    if (mqtt_client_connect(c) != 0) {
        printf("  connect failed\n");
        mqtt_client_destroy(c);
        return -1;
    }
    if (!mqtt_client_is_connected(c)) {
        printf("  expected connected after connect\n");
        mqtt_client_destroy(c);
        return -1;
    }

    mqtt_client_disconnect(c);
    if (mqtt_client_is_connected(c)) {
        printf("  expected not connected after disconnect\n");
        mqtt_client_destroy(c);
        return -1;
    }

    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: subscribe ---------- */

static int test_subscribe(void)
{
    const pal_t *pal = get_default_pal();
    mqtt_client_config_t config = {
        .broker_url      = MOCK_BROKER_URL,
        .client_id       = TEST_CLIENT_ID,
        .password        = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback        = test_message_callback,
        .pal             = pal,
    };
    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) return -1;

    if (mqtt_client_connect(c) != 0) {
        printf("  connect failed\n");
        mqtt_client_destroy(c);
        return -1;
    }

    if (mqtt_client_subscribe(c) != 0) {
        printf("  subscribe failed\n");
        mqtt_client_destroy(c);
        return -1;
    }

    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: publish and receive echo ---------- */

static pthread_t mqtt_process_thread;
static unsigned mqtt_test_writes;
static unsigned mqtt_test_reads;
static bool mqtt_test_wrong_thread;
static bool mqtt_test_fail_write;
static uint64_t mqtt_test_clock_offset_ms;
static enum { MQTT_TEST_READ_SOCKET, MQTT_TEST_READ_AGAIN, MQTT_TEST_READ_EOF } mqtt_test_read_mode;

static uint64_t mqtt_test_time_ms(void)
{
    return get_default_pal()->time_ms() + mqtt_test_clock_offset_ms;
}

static int track_mqtt_send(void *handle, const uint8_t *data, size_t len, uint32_t timeout_ms)
{
    mqtt_test_writes++;
    mqtt_test_wrong_thread |= !pthread_equal(mqtt_process_thread, pthread_self());
    if (mqtt_test_fail_write) return PAL_ERR_NET;
    return get_default_pal()->tcp_send(handle, data, len, timeout_ms);
}

static int track_mqtt_receive(void *handle, uint8_t *data, size_t len, uint32_t timeout_ms)
{
    mqtt_test_reads++;
    mqtt_test_wrong_thread |= !pthread_equal(mqtt_process_thread, pthread_self());
    if (mqtt_test_read_mode == MQTT_TEST_READ_AGAIN) return PAL_ERR_AGAIN;
    if (mqtt_test_read_mode == MQTT_TEST_READ_EOF) return 0;
    return get_default_pal()->tcp_recv(handle, data, len, timeout_ms);
}

typedef struct {
    mqtt_client *client;
    int enqueue_result;
    int overflow_result;
    size_t echo_count;
    bool wrong_echo;
    unsigned failure_calls;
    bool send_failed;
} mqtt_queue_test_t;

static void record_queue_echo(const char *topic, size_t topic_len,
                              const uint8_t *data, size_t len, void *user_data)
{
    (void)topic;
    (void)topic_len;
    mqtt_queue_test_t *test = user_data;
    if (len != 1 || data[0] != (uint8_t)('a' + test->echo_count)) test->wrong_echo = true;
    test->echo_count++;
}

static void record_send_failure(uint16_t packet_id, iot_publish_ack_result_t result, void *user_data)
{
    mqtt_queue_test_t *test = user_data;
    test->failure_calls++;
    test->send_failed = packet_id != 0 && result == IOT_PUBLISH_ACK_SEND_FAILED;
}

static void *enqueue_on_worker(void *arg)
{
    mqtt_queue_test_t *test = arg;
    uint8_t payload;
    for (payload = 'a'; payload <= 'd'; payload++) {
        test->enqueue_result = mqtt_client_publish(test->client, TEST_TOPIC_PUB,
                                                   &payload, sizeof(payload));
        if (test->enqueue_result != OPRT_OK) return NULL;
    }
    test->overflow_result = mqtt_client_publish(test->client, TEST_TOPIC_PUB,
                                                &payload, sizeof(payload));
    return NULL;
}

static int test_process_thread_sends_queued_messages(void)
{
    pal_t pal = *get_default_pal();
    pal.tcp_send = track_mqtt_send;
    pal.tcp_recv = track_mqtt_receive;
    mqtt_process_thread = pthread_self();
    mqtt_queue_test_t test = {0};
    mqtt_client_config_t config = {
        .broker_url = MOCK_BROKER_URL,
        .client_id = TEST_CLIENT_ID,
        .password = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback = record_queue_echo,
        .user_data = &test,
        .pal = &pal,
    };
    test.client = mqtt_client_create_with_config(&config);
    int result = -1;
    if (!test.client || mqtt_client_connect(test.client) != OPRT_OK ||
        mqtt_client_subscribe(test.client) != OPRT_OK) goto cleanup;

    unsigned writes_before_enqueue = mqtt_test_writes;
    unsigned reads_before_enqueue = mqtt_test_reads;
    pthread_t worker;
    if (pthread_create(&worker, NULL, enqueue_on_worker, &test) != 0) goto cleanup;
    pthread_join(worker, NULL);
    if (mqtt_test_writes != writes_before_enqueue || mqtt_test_reads != reads_before_enqueue ||
        test.enqueue_result != OPRT_OK || test.overflow_result != OPRT_MQTT_QUEUE_FULL) {
        printf("  enqueue touched the transport or did not enforce queue capacity\n");
        goto cleanup;
    }

    for (unsigned attempt = 0; attempt < 12 && test.echo_count < 4; attempt++) {
        if (mqtt_client_process(test.client, 0) != OPRT_OK) goto cleanup;
    }
    if (test.echo_count != 4 || test.wrong_echo || mqtt_test_wrong_thread) {
        printf("  processing did not deliver owned payloads in order on the processing thread\n");
        goto cleanup;
    }

    uint8_t *payload = pal.malloc(1);
    if (!payload) goto cleanup;
    *payload = 'e';
    const mqtt_publish_completion_t completion = {
        .ack_timeout_ms = 5000,
        .ack_callback = record_send_failure,
        .user_data = &test,
    };
    int queued = mqtt_client_enqueue_publish(test.client, TEST_TOPIC_PUB, payload, 1, &completion);
    if (queued != OPRT_OK) {
        pal.free(payload);
        goto cleanup;
    }
    mqtt_test_fail_write = true;
    if (mqtt_client_process(test.client, 0) == OPRT_COMMUNICATION_ERROR &&
        test.failure_calls == 1 && test.send_failed && !mqtt_test_wrong_thread) result = 0;

cleanup:
    mqtt_client_destroy(test.client);
    mqtt_test_fail_write = false;
    return result;
}

typedef struct {
    unsigned calls;
    uint16_t packet_id;
    iot_publish_ack_result_t result;
} mqtt_ack_observation_t;

static void observe_mqtt_ack(uint16_t packet_id, iot_publish_ack_result_t result, void *user_data)
{
    mqtt_ack_observation_t *observed = user_data;
    observed->calls++;
    observed->packet_id = packet_id;
    observed->result = result;
}

static int enqueue_observed_publish(mqtt_client *client, mqtt_ack_observation_t *observed)
{
    const pal_t *pal = get_default_pal();
    uint8_t *payload = pal->malloc(1);
    if (!payload) return OPRT_MALLOC_FAILED;
    *payload = 'a';
    const mqtt_publish_completion_t completion = {
        .ack_timeout_ms = 5000,
        .ack_callback = observe_mqtt_ack,
        .user_data = observed,
    };
    int result = mqtt_client_enqueue_publish(client, TEST_TOPIC_PUB, payload, 1, &completion);
    if (result != OPRT_OK) pal->free(payload);
    return result;
}

static int check_blocked_publish_completion(bool peer_closes)
{
    pal_t pal = *get_default_pal();
    pal.tcp_recv = track_mqtt_receive;
    pal.time_ms = mqtt_test_time_ms;
    mqtt_process_thread = pthread_self();
    mqtt_client_config_t config = {
        .broker_url = MOCK_BROKER_URL,
        .client_id = TEST_CLIENT_ID,
        .password = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .pal = &pal,
    };
    mqtt_client *client = mqtt_client_create_with_config(&config);
    mqtt_ack_observation_t inflight = {0};
    mqtt_ack_observation_t queued = {0};
    int result = -1;
    if (!client || mqtt_client_connect(client) != OPRT_OK ||
        mqtt_client_subscribe(client) != OPRT_OK) goto cleanup;
    if (enqueue_observed_publish(client, &inflight) != OPRT_OK) goto cleanup;
    const uint8_t payload = 'b';
    for (unsigned i = 0; i < 3; i++) {
        if (mqtt_client_publish(client, TEST_TOPIC_PUB, &payload, 1) != OPRT_OK) goto cleanup;
    }

    /* Prevent all PUBACKs from reaching coreMQTT and fill its four QoS slots. */
    mqtt_test_read_mode = MQTT_TEST_READ_AGAIN;
    if (mqtt_client_process(client, 0) != OPRT_OK || inflight.calls ||
        enqueue_observed_publish(client, &queued) != OPRT_OK) goto cleanup;

    mqtt_test_clock_offset_ms = 6000;
    if (peer_closes) {
        mqtt_test_read_mode = MQTT_TEST_READ_EOF;
    } else {
        if (mqtt_client_process(client, 0) != OPRT_OK || queued.calls ||
            inflight.calls != 1 || inflight.result != IOT_PUBLISH_ACK_TIMEOUT) goto cleanup;
        mqtt_test_clock_offset_ms = 31000;
    }

    if (mqtt_client_process(client, 0) != OPRT_COMMUNICATION_ERROR ||
        mqtt_client_is_connected(client) || queued.calls != 1 || queued.packet_id != 0 ||
        queued.result != IOT_PUBLISH_ACK_DISCONNECTED || inflight.calls != 1 ||
        inflight.packet_id == 0 || inflight.result != (peer_closes ? IOT_PUBLISH_ACK_DISCONNECTED
                                                                 : IOT_PUBLISH_ACK_TIMEOUT) ||
        mqtt_client_publish(client, TEST_TOPIC_PUB, &payload, 1) != OPRT_UNINITIALIZED) goto cleanup;
    result = 0;

cleanup:
    mqtt_client_destroy(client);
    if (result != 0) printf("  blocked publishes did not complete correctly on connection closure\n");
    mqtt_test_read_mode = MQTT_TEST_READ_SOCKET;
    mqtt_test_clock_offset_ms = 0;
    return result;
}

static int test_missing_pubacks_close_connection(void)
{
    return check_blocked_publish_completion(false);
}

static int test_peer_eof_completes_queued_publishes(void)
{
    return check_blocked_publish_completion(true);
}

static int test_publish_receive(void)
{
    const pal_t *pal = get_default_pal();
    mqtt_client_config_t config = {
        .broker_url      = MOCK_BROKER_URL,
        .client_id       = TEST_CLIENT_ID,
        .password        = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback        = test_message_callback,
        .pal             = pal,
    };
    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) return -1;

    if (mqtt_client_connect(c) != 0) {
        printf("  connect failed\n");
        mqtt_client_destroy(c);
        return -1;
    }

    if (mqtt_client_subscribe(c) != 0) {
        printf("  subscribe failed\n");
        mqtt_client_destroy(c);
        return -1;
    }

    const char *msg = "hello mqtt test";
    if (mqtt_client_publish(c, TEST_TOPIC_PUB,
                            (const uint8_t *)msg, strlen(msg)) != 0) {
        printf("  publish failed\n");
        mqtt_client_destroy(c);
        return -1;
    }

    g_msg_received = false;
    int retries = 20;
    while (!g_msg_received && retries-- > 0) {
        int rc = mqtt_client_process(c, 100);
        if (rc != 0) break;
        usleep(50000);
    }

    if (!g_msg_received) {
        printf("  did not receive echo message\n");
        mqtt_client_destroy(c);
        return -1;
    }

    if (strcmp(g_msg_topic, TEST_TOPIC_SUB) != 0) {
        printf("  unexpected topic: %s (expected %s)\n", g_msg_topic, TEST_TOPIC_SUB);
        mqtt_client_destroy(c);
        return -1;
    }

    if (g_msg_payload_len != strlen(msg) ||
        memcmp(g_msg_payload, msg, strlen(msg)) != 0) {
        printf("  unexpected payload\n");
        mqtt_client_destroy(c);
        return -1;
    }

    printf("  echo topic: %s, payload: %.*s\n",
           g_msg_topic, (int)g_msg_payload_len, g_msg_payload);

    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: connect failure (bad password) ---------- */

static int test_connect_auth_fail(void)
{
    const pal_t *pal = get_default_pal();
    mqtt_client_config_t config = {
        .broker_url      = MOCK_BROKER_URL,
        .client_id       = TEST_CLIENT_ID,
        .password        = "wrong_password",
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback        = test_message_callback,
        .pal             = pal,
    };
    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  create failed\n");
        return -1;
    }

    int ret = mqtt_client_connect(c);
    if (ret == 0) {
        printf("  expected connect to fail with bad password\n");
        mqtt_client_destroy(c);
        return -1;
    }
    printf("  connect correctly failed with ret=%d (bad credentials)\n", ret);

    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: the broker's refusal reason reaches the log ---------- */

/* coreMQTT knows which of the five MQTT 3.1.1 refusal reasons the broker sent,
 * but only says so through its Log* macros. Those expand to nothing unless the
 * build picks up common/core_mqtt_config.h, and nothing else in this suite
 * notices if it stops doing so: test_connect_auth_fail passes either way, since
 * it only asserts that connect failed.
 *
 * So assert the routing itself. Without it the caller is left with a bare
 * MQTTServerRefused and no way to tell "wrong password" from "device unbound in
 * the cloud" -- which is the whole reason the wiring exists. */

/* The capture itself lives in the compile-time sink (test_log.h): the
 * window appends each dispatched line here -- va_copy/truncation
 * discipline included -- and keeps stderr readable. */
static char log_capture[4096];

static int test_connack_reason_is_logged(void)
{
    const pal_t *pal = get_default_pal();
    mqtt_client_config_t config = {
        .broker_url      = MOCK_BROKER_URL,
        .client_id       = TEST_CLIENT_ID,
        .password        = "wrong_password",   /* mock answers CONNACK code 4 */
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback        = test_message_callback,
        .pal             = pal,
    };
    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  create failed\n");
        return -1;
    }

    test_log_capture_begin(log_capture, sizeof log_capture);
    int ret = mqtt_client_connect(c);
    test_log_capture_end();

    int result = 0;
    if (ret == 0) {
        printf("  expected connect to fail with bad password\n");
        result = -1;
    }

    /* coreMQTT's own words, routed through common/core_mqtt_config.h. */
    if (strstr(log_capture, "bad user name or password") == NULL) {
        printf("  the broker's refusal reason never reached the log --\n");
        printf("  is MQTT_DO_NOT_USE_CUSTOM_CONFIG back, or common/ off coreMQTT's include path?\n");
        result = -1;
    }
    /* And the SDK's own line names the status symbolically. This must match the
     * message too, not just the enum name: coreMQTT itself logs "MQTT connection
     * failed with status = MQTTServerRefused", captured by the same window, so a
     * bare search for the enum name passes even with mqtt.c back on a raw "%d". */
    if (strstr(log_capture, "MQTT_Connect failed: MQTTServerRefused") == NULL) {
        printf("  the SDK's own log line lost the symbolic status name\n");
        result = -1;
    }

    mqtt_client_destroy(c);
    return result;
}

/* ---------- Test: a closed peer is reported, not polled forever ---------- */

/* transport_recv() must translate EOF into an error. The PAL contract (pal.h)
 * defines a 0 from tcp_recv as EOF, but coreMQTT reads a 0 from the transport as
 * "nothing to read right now" -- so handing it straight through means a dropped
 * link goes unnoticed until the 60 s keepalive expires. The TLS branch always
 * got this right and says so in a comment; the TCP branch (mqtt_disable_tls=true)
 * did not, until this test was written.
 *
 * Killing the broker mid-session is what a dropped link looks like from here.
 * The teardown that follows also walks mqtt_client_disconnect()'s dead-link
 * path, which is worth exercising even though its DISCONNECT suppression cannot
 * be asserted here: a just-killed peer usually still absorbs one send, so the
 * failure coreMQTT would log does not reliably occur against a mock. */
static int test_closed_peer_is_reported(void)
{
    const pal_t *pal = get_default_pal();
    mqtt_client_config_t config = {
        .broker_url      = MOCK_BROKER_URL,
        .client_id       = TEST_CLIENT_ID,
        .password        = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback        = test_message_callback,
        .pal             = pal,
    };
    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  create failed\n");
        return -1;
    }
    if (mqtt_client_connect(c) != 0) {
        printf("  connect failed\n");
        mqtt_client_destroy(c);
        return -1;
    }

    stop_mock_server();          /* the link dies under us */

    int result = 0;
    /* Drive the loop until it notices. One call is usually enough; a few gives
     * the socket time to report the peer going away. */
    int rc = OPRT_OK;
    for (int i = 0; i < 20 && rc == OPRT_OK; i++) {
        rc = mqtt_client_process(c, 100);
    }
    if (rc == OPRT_OK) {
        printf("  the process loop never noticed the peer had closed --\n");
        printf("  does transport_recv() still hand coreMQTT a bare 0 on EOF?\n");
        mqtt_client_destroy(c);
        start_mock_server();
        return -1;
    }

    /* The teardown an app's reconnect loop performs. Asserted only to not crash
     * or hang; see the note above on why the DISCONNECT suppression itself is
     * not observable against a mock. */
    mqtt_client_disconnect(c);
    if (mqtt_client_is_connected(c)) {
        printf("  still reports connected after disconnect\n");
        result = -1;
    }

    mqtt_client_destroy(c);
    start_mock_server();         /* restore for the tests that follow */
    return result;
}

/* ---------- Test: subscribe failure ---------- */

static int test_subscribe_fail(void)
{
    const pal_t *pal = get_default_pal();
    mqtt_client_config_t config = {
        .broker_url      = MOCK_BROKER_URL,
        .client_id       = TEST_CLIENT_ID,
        .password        = TEST_PASSWORD,
        .subscribe_topic = "fail/rejected_topic",
        .callback        = test_message_callback,
        .pal             = pal,
    };
    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  create failed\n");
        return -1;
    }

    if (mqtt_client_connect(c) != 0) {
        printf("  connect failed\n");
        mqtt_client_destroy(c);
        return -1;
    }

    int ret = mqtt_client_subscribe(c);
    if (ret == 0) {
        printf("  expected subscribe to fail for fail/ topic\n");
        mqtt_client_destroy(c);
        return -1;
    }
    printf("  subscribe correctly failed with ret=%d\n", ret);

    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: TLS certificate verification failure ---------- */

static const char *WRONG_CA_CERT =
    "-----BEGIN CERTIFICATE-----\n"
    "MIIBkTCB+wIJAKHBfpegoBjZMA0GCSqGSIb3DQEBCwUAMBExDzANBgNVBAMMBnVu\n"
    "dXNlZDAeFw0yMzAxMDEwMDAwMDBaFw0zMzAxMDEwMDAwMDBaMBExDzANBgNVBAMM\n"
    "BnVudXNlZDBcMA0GCSqGSIb3DQEBAQUAA0sAMEgCQQC7o96FCEcJl6sdquBvzWJg\n"
    "J9m3vO1QqOPNPEtuV1Gb7rlqU1Vq7i7pKXLVfXi6vT9rQ5TSieqF8MEpJBnNlQu1\n"
    "AgMBAAGjUzBRMB0GA1UdDgQWBBQWzTnvkMp8dB7W5VpJfJMZr3S9ejAfBgNVHSME\n"
    "GDAWgBQWzTnvkMp8dB7W5VpJfJMZr3S9ejAPBgNVHRMBAf8EBTADAQH/MA0GCSqG\n"
    "SIb3DQEBCwUAA0EAHcKnbNz/L5bOCjY9dOGz+oDi4sNGj9xLD3kzxNviY9eUH6ne\n"
    "tAgG7r3pYFGuhQ+A1hHRNL8hNrlkk8L6EjVlJA==\n"
    "-----END CERTIFICATE-----\n";

static int test_connect_tls_cert_fail(void)
{
    const pal_t *pal = get_default_pal();
    mqtt_tls_config_t tls_config = {
        .cacert = WRONG_CA_CERT,
    };
    mqtt_client_config_t config = {
        .broker_url = MOCK_BROKER_URL_TLS,
        .client_id = TEST_CLIENT_ID,
        .username = TEST_USERNAME,
        .password = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback = test_message_callback,
        .tls_config = &tls_config,
        .pal = pal,
    };

    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  create failed\n");
        return -1;
    }

    int ret = mqtt_client_connect(c);
    if (ret == 0) {
        printf("  expected TLS failure with wrong CA cert, but got success\n");
        mqtt_client_destroy(c);
        return -1;
    }
    printf("  connect correctly failed with ret=%d (TLS cert verification)\n", ret);

    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: TLS connect + MQTT auth failure (leak regression) ---------- */

static int test_connect_tls_auth_fail(void)
{
    const pal_t *pal = get_default_pal();
    if (!g_cacert) {
        printf("  skipped (no CA certificate loaded)\n");
        return OPRT_OK;
    }

    mqtt_tls_config_t tls_config = {
        .cacert = g_cacert,
    };
    mqtt_client_config_t config = {
        .broker_url = MOCK_BROKER_URL_TLS,
        .client_id = TEST_CLIENT_ID,
        .username = TEST_USERNAME,
        .password = "wrong_password",
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback = test_message_callback,
        .tls_config = &tls_config,
        .pal = pal,
    };

    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  create failed\n");
        return -1;
    }

    int ret = mqtt_client_connect(c);
    if (ret == 0) {
        printf("  expected MQTT auth failure over TLS, but got success\n");
        mqtt_client_destroy(c);
        return -1;
    }
    printf("  connect correctly failed with ret=%d (TLS ok, MQTT auth rejected)\n", ret);

    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: TLS handshake failure (plain TCP server) ---------- */

static int test_connect_tls_handshake_fail(void)
{
    const pal_t *pal = get_default_pal();
    if (!g_cacert) {
        printf("  skipped (no CA certificate loaded)\n");
        return OPRT_OK;
    }

    mqtt_tls_config_t tls_config = {
        .cacert = g_cacert,
    };
    mqtt_client_config_t config = {
        .broker_url = "ssl://127.0.0.1:11883",
        .client_id = TEST_CLIENT_ID,
        .username = TEST_USERNAME,
        .password = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback = test_message_callback,
        .tls_config = &tls_config,
        .pal = pal,
    };

    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  create failed\n");
        return -1;
    }

    int ret = mqtt_client_connect(c);
    if (ret == 0) {
        printf("  expected TLS handshake failure against plain TCP server\n");
        mqtt_client_destroy(c);
        return -1;
    }
    printf("  connect correctly failed with ret=%d (TLS handshake failed)\n", ret);

    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: TLS TCP connection failure (unreachable host) ---------- */

static int test_connect_tls_unreachable(void)
{
    const pal_t *pal = get_default_pal();
    if (!g_cacert) {
        printf("  skipped (no CA certificate loaded)\n");
        return OPRT_OK;
    }

    mqtt_tls_config_t tls_config = {
        .cacert = g_cacert,
    };
    mqtt_client_config_t config = {
        .broker_url = "ssl://127.0.0.1:19999",
        .client_id = TEST_CLIENT_ID,
        .username = TEST_USERNAME,
        .password = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .callback = test_message_callback,
        .tls_config = &tls_config,
        .pal = pal,
    };

    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  create failed\n");
        return -1;
    }

    int ret = mqtt_client_connect(c);
    if (ret == 0) {
        printf("  expected connection failure to unreachable TLS host\n");
        mqtt_client_destroy(c);
        return -1;
    }
    printf("  connect correctly failed with ret=%d (TLS unreachable)\n", ret);

    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: connect failure (bad URL) ---------- */

static int test_connect_bad_url(void)
{
    const pal_t *pal = get_default_pal();
    mqtt_client_config_t config = {
        .broker_url      = "tcp://127.0.0.1:19999",
        .client_id       = TEST_CLIENT_ID,
        .password        = TEST_PASSWORD,
        .subscribe_topic = TEST_TOPIC_SUB,
        .pal             = pal,
    };
    mqtt_client *c = mqtt_client_create_with_config(&config);
    if (!c) {
        printf("  create failed\n");
        return -1;
    }

    if (mqtt_client_connect(c) == 0) {
        printf("  expected connect to fail on bad port\n");
        mqtt_client_destroy(c);
        return -1;
    }

    mqtt_client_destroy(c);
    return OPRT_OK;
}

/* ---------- Test: operations on NULL client ---------- */

static int test_null_client_ops(void)
{
    if (mqtt_client_connect(NULL) == 0) {
        printf("  connect(NULL) should return error\n");
        return -1;
    }
    if (mqtt_client_subscribe(NULL) == 0) {
        printf("  subscribe(NULL) should return error\n");
        return -1;
    }
    if (mqtt_client_publish(NULL, "t", (const uint8_t *)"m", 1) == 0) {
        printf("  publish(NULL) should return error\n");
        return -1;
    }
    if (mqtt_client_process(NULL, 100) == 0) {
        printf("  process(NULL) should return error\n");
        return -1;
    }
    if (mqtt_client_is_connected(NULL) != false) {
        printf("  is_connected(NULL) should return false\n");
        return -1;
    }
    mqtt_client_disconnect(NULL);
    mqtt_client_destroy(NULL);
    return OPRT_OK;
}

/* ---------- main ---------- */

int main(void)
{
    setbuf(stdout, NULL);
    setbuf(stderr, NULL);

    printf("========== MQTT Test Suite ==========\n");

    const pal_t *pal = get_default_pal();
    iot_init(pal);

    g_cacert = load_file(pal, TEST_CONFIG_DIR "/root_cert.pem");
    if (!g_cacert) {
        fprintf(stderr, "Warning: Failed to load CA certificate from %s\n",
                TEST_CONFIG_DIR "/root_cert.pem");
    }

    if (start_mock_server() != 0) {
        fprintf(stderr, "Failed to start MQTT mock server\n");
        return 1;
    }

    if (start_mock_tls_server() != 0) {
        fprintf(stderr, "Failed to start MQTT TLS mock server\n");
        stop_mock_server();
        return 1;
    }

    RUN_TEST(test_create_null_params);
    RUN_TEST(test_null_client_ops);
    RUN_TEST(test_create_destroy);
    RUN_TEST(test_create_with_config);
    RUN_TEST(test_connect_disconnect);
    RUN_TEST(test_subscribe);
    RUN_TEST(test_publish_receive);
    RUN_TEST(test_process_thread_sends_queued_messages);
    RUN_TEST(test_missing_pubacks_close_connection);
    RUN_TEST(test_peer_eof_completes_queued_publishes);
    RUN_TEST(test_connect_auth_fail);
    RUN_TEST(test_connack_reason_is_logged);
    RUN_TEST(test_closed_peer_is_reported);
    RUN_TEST(test_subscribe_fail);
    RUN_TEST(test_connect_tls_cert_fail);
    RUN_TEST(test_connect_tls_auth_fail);
    RUN_TEST(test_connect_tls_handshake_fail);
    RUN_TEST(test_connect_tls_unreachable);
    RUN_TEST(test_connect_bad_url);

    stop_mock_tls_server();
    stop_mock_server();

    pal->free(g_cacert);

    printf("\n========== Results: %d/%d passed ==========\n",
           tests_passed, tests_run);
    return (tests_passed == tests_run) ? 0 : 1;
}
