#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>
#include <errno.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "iot_client.h"
#include "iot_client_message.h"
#include "iot_internal.h"
#include "iot_internal.h"


#define TEST_DEVID      "test_device_msg_001"
#define TEST_SECRET_KEY "abcdef1234567890"
#define TEST_LOCAL_KEY  "0123456789abcdef"
#define TEST_MQTT_URL   "mqtts://127.0.0.1:11885"

#define RAW_TEST_MESSAGE "{\"type\":\"test\",\"payload\":\"hello_from_mock\"}"

/* ATOP mock (version-report tests). The mock decrypts with the sec_key from
 * test/config/atop.conf whenever a devId is present, so the client must sign
 * with exactly this key. */
#define ATOP_MOCK_PORT    8443
#define ATOP_MOCK_SEC_KEY "1234567890abcdef"

static pid_t mock_pid = -1;
static pid_t mock_invalid_pid = -1;
static pid_t mock_wrongkey_pid = -1;
static pid_t atop_mock_pid = -1;
static char g_record_path[96] = {0};
static int tests_run = 0;
static int tests_passed = 0;
static char *g_cacert = NULL;

#define MOCK_PORT_NORMAL     11885
#define MOCK_PORT_INVALID    11886
#define MOCK_PORT_WRONGKEY   11887

static volatile int cb_called = 0;
static char cb_topic[256] = {0};
static uint8_t cb_data[4096] = {0};
static size_t cb_data_len = 0;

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

/* ---------- helpers ---------- */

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

static void reset_callback_state(void)
{
    cb_called = 0;
    memset(cb_topic, 0, sizeof(cb_topic));
    memset(cb_data, 0, sizeof(cb_data));
    cb_data_len = 0;
}

static void test_message_callback(const char *topic, size_t topic_len,
                                  const uint8_t *data, size_t data_len)
{
    cb_called++;
    size_t tlen = topic_len < sizeof(cb_topic) - 1 ? topic_len : sizeof(cb_topic) - 1;
    memcpy(cb_topic, topic, tlen);
    cb_topic[tlen] = '\0';

    size_t dlen = data_len < sizeof(cb_data) ? data_len : sizeof(cb_data);
    memcpy(cb_data, data, dlen);
    cb_data_len = dlen;

    printf("  [CALLBACK] topic=%s, data_len=%zu, data=%.*s\n",
           cb_topic, cb_data_len, (int)cb_data_len, cb_data);
}

static volatile int ota_confirm_cb_called = 0;
static int ota_confirm_cb_channel = -1;
static void *ota_confirm_cb_user_data = NULL;

static volatile int ai_ctrl_cb_called = 0;
static char ai_ctrl_cb_type[64] = {0};
static char ai_ctrl_cb_data[256] = {0};

static void test_ai_ctrl_callback(const char *type, const char *json_data,
                                  size_t data_len, void *user_data)
{
    (void)user_data;
    ai_ctrl_cb_called++;
    snprintf(ai_ctrl_cb_type, sizeof(ai_ctrl_cb_type), "%s", type ? type : "");
    size_t n = data_len < sizeof(ai_ctrl_cb_data) - 1
                 ? data_len : sizeof(ai_ctrl_cb_data) - 1;
    if (json_data && n > 0) memcpy(ai_ctrl_cb_data, json_data, n);
    ai_ctrl_cb_data[n] = '\0';
}

static void reset_ai_ctrl_callback_state(void)
{
    ai_ctrl_cb_called = 0;
    ai_ctrl_cb_type[0] = '\0';
    ai_ctrl_cb_data[0] = '\0';
}

static void test_ota_confirm_callback(int channel, void *user_data)
{
    ota_confirm_cb_called++;
    ota_confirm_cb_channel = channel;
    ota_confirm_cb_user_data = user_data;
}

static void reset_ota_confirm_callback_state(void)
{
    ota_confirm_cb_called = 0;
    ota_confirm_cb_channel = -1;
    ota_confirm_cb_user_data = NULL;
}

static int wait_for_port(int port)
{
    for (int i = 0; i < 50; i++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return -1;

        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons((uint16_t)port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

        int ret = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
        close(fd);
        if (ret == 0) return OPRT_OK;
        usleep(20000);
    }
    return -1;
}

static int wait_for_callback(iot_client_t *client, int max_attempts)
{
    for (int i = 0; i < max_attempts && cb_called == 0; i++) {
        int ret = iot_client_message_process(client, 50);
        if (ret != OPRT_OK) return ret;
    }
    return cb_called > 0 ? OPRT_OK : -1;
}

/* ---------- mock lifecycle ---------- */

static int start_mock(void)
{
    mock_pid = fork();
    if (mock_pid == 0) {
        execlp(PYTHON3_EXEC, PYTHON3_EXEC, MESSAGE_MOCK_PATH, NULL);
        perror("execlp message mock failed");
        _exit(1);
    }
    if (mock_pid < 0) {
        perror("fork message mock");
        return -1;
    }
    printf("Message mock started (pid %d)\n", mock_pid);
    return wait_for_port(MOCK_PORT_NORMAL);
}

static int start_mock_invalid_format(void)
{
    mock_invalid_pid = fork();
    if (mock_invalid_pid == 0) {
        setenv("MESSAGE_MOCK_TYPE", "invalid_format", 1);
        setenv("MESSAGE_MOCK_PORT", "11886", 1);
        execlp(PYTHON3_EXEC, PYTHON3_EXEC, MESSAGE_MOCK_PATH, NULL);
        perror("execlp message mock (invalid) failed");
        _exit(1);
    }
    if (mock_invalid_pid < 0) {
        perror("fork message mock (invalid)");
        return -1;
    }
    printf("Message mock (invalid format) started (pid %d)\n", mock_invalid_pid);
    return wait_for_port(MOCK_PORT_INVALID);
}

static int start_mock_wrong_key(void)
{
    mock_wrongkey_pid = fork();
    if (mock_wrongkey_pid == 0) {
        setenv("MESSAGE_MOCK_TYPE", "wrong_key_encrypted", 1);
        setenv("MESSAGE_MOCK_PORT", "11887", 1);
        execlp(PYTHON3_EXEC, PYTHON3_EXEC, MESSAGE_MOCK_PATH, NULL);
        perror("execlp message mock (wrongkey) failed");
        _exit(1);
    }
    if (mock_wrongkey_pid < 0) {
        perror("fork message mock (wrongkey)");
        return -1;
    }
    printf("Message mock (wrong key) started (pid %d)\n", mock_wrongkey_pid);
    return wait_for_port(MOCK_PORT_WRONGKEY);
}

static void stop_mock(void)
{
    if (mock_pid > 0) {
        printf("Stopping message mock (pid %d)...\n", mock_pid);
        kill(mock_pid, SIGTERM);
        waitpid(mock_pid, NULL, 0);
        mock_pid = -1;
    }
}

static void stop_mock_invalid(void)
{
    if (mock_invalid_pid > 0) {
        printf("Stopping message mock invalid (pid %d)...\n", mock_invalid_pid);
        kill(mock_invalid_pid, SIGTERM);
        waitpid(mock_invalid_pid, NULL, 0);
        mock_invalid_pid = -1;
    }
}

static void stop_mock_wrongkey(void)
{
    if (mock_wrongkey_pid > 0) {
        printf("Stopping message mock wrongkey (pid %d)...\n", mock_wrongkey_pid);
        kill(mock_wrongkey_pid, SIGTERM);
        waitpid(mock_wrongkey_pid, NULL, 0);
        mock_wrongkey_pid = -1;
    }
}

static int start_atop_mock(void)
{
    snprintf(g_record_path, sizeof(g_record_path),
             "/tmp/atop_mock_record_%d.txt", (int)getpid());
    unlink(g_record_path);

    atop_mock_pid = fork();
    if (atop_mock_pid == 0) {
        setenv("ATOP_MOCK_USE_SSL", "1", 1);
        setenv("ATOP_MOCK_PORT", "8443", 1);
        setenv("ATOP_MOCK_RECORD_FILE", g_record_path, 1);
        execlp(PYTHON3_EXEC, PYTHON3_EXEC, ATOP_MOCK_PATH, NULL);
        perror("execlp atop mock failed");
        _exit(1);
    }
    if (atop_mock_pid < 0) {
        perror("fork atop mock");
        return -1;
    }
    printf("ATOP mock started (pid %d, port %u)\n", atop_mock_pid, ATOP_MOCK_PORT);
    return wait_for_port(ATOP_MOCK_PORT);
}

static void stop_atop_mock(void)
{
    if (atop_mock_pid > 0) {
        printf("Stopping ATOP mock (pid %d)...\n", atop_mock_pid);
        kill(atop_mock_pid, SIGTERM);
        waitpid(atop_mock_pid, NULL, 0);
        atop_mock_pid = -1;
    }
    if (g_record_path[0] != '\0') {
        unlink(g_record_path);
    }
}

/* Count how often the ATOP mock recorded an attempt at the given API. A
 * missing file means the mock recorded nothing yet (it creates the file
 * lazily on the first request) — the same answer as a zero count. */
static int count_report_attempts(const char *api)
{
    FILE *f = fopen(g_record_path, "r");
    if (!f) {
        return 0;
    }
    int count = 0;
    char line[96];
    size_t api_len = strlen(api);
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, api, api_len) == 0 &&
            (line[api_len] == '\n' || line[api_len] == '\r' || line[api_len] == '\0')) {
            count++;
        }
    }
    fclose(f);
    return count;
}

/* A stack client shaped like the one iot_client_init() returns, minus the
 * DNS / activation path in front of it (same technique as the session-token
 * suite): https_url points the ATOP host at the mock, so the version reports
 * land there without any real-network DNS query. */
static void shape_report_client(iot_client_t *client)
{
    memset(client, 0, sizeof(*client));
    client->pal = get_default_pal();
    strncpy(client->devid, TEST_DEVID, sizeof(client->devid) - 1);
    strncpy(client->secret_key, ATOP_MOCK_SEC_KEY, sizeof(client->secret_key) - 1);
    snprintf(client->https_url, sizeof(client->https_url),
             "https://127.0.0.1:%u", ATOP_MOCK_PORT);
    client->cacert = g_cacert;
}

/* ---------- Test 1: raw message (pv23_decrypt fails, raw forwarded) ---------- */

static int test_raw_message(void)
{
    reset_callback_state();

    const pal_t *pal = get_default_pal();
    iot_client_t *client = (iot_client_t *)pal->malloc(sizeof(iot_client_t));
    if (!client) return -1;
    memset(client, 0, sizeof(iot_client_t));
    client->pal = pal;

    strncpy((char *)client->devid, TEST_DEVID, sizeof(client->devid) - 1);
    strncpy((char *)client->secret_key, TEST_SECRET_KEY, sizeof(client->secret_key) - 1);
    strncpy((char *)client->local_key, TEST_LOCAL_KEY, sizeof(client->local_key) - 1);
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", TEST_MQTT_URL);
    client->cacert = g_cacert;
    client->message_callback = test_message_callback;

    int ret = iot_client_message_connect(client);
    if (ret != OPRT_OK) {
        printf("  iot_client_message_connect failed: %d\n", ret);
        pal->free(client);
        return -1;
    }

    wait_for_callback(client, 30);

    iot_client_message_disconnect(client);

    int result = -1;
    if (cb_called < 1) {
        printf("  callback not called\n");
    } else {
        char expected_topic[256];
        snprintf(expected_topic, sizeof(expected_topic), "smart/device/in/%s", TEST_DEVID);
        if (strcmp(cb_topic, expected_topic) != 0) {
            printf("  topic mismatch: expected '%s', got '%s'\n", expected_topic, cb_topic);
        } else if (cb_data_len != strlen(RAW_TEST_MESSAGE) ||
                   memcmp(cb_data, RAW_TEST_MESSAGE, cb_data_len) != 0) {
            printf("  data mismatch: expected '%s', got '%.*s'\n",
                   RAW_TEST_MESSAGE, (int)cb_data_len, cb_data);
        } else {
            printf("  topic: %s\n", cb_topic);
            printf("  data : %.*s\n", (int)cb_data_len, cb_data);
            result = 0;
        }
    }

    /* don't free mqtt_url/cacert — they point to static/global data */
    client->mqtt_url[0] = '\0';
    client->cacert = NULL;
    pal->free(client);
    return result;
}

/* ---------- Test 2: invalid format message (decryption fails, raw forwarded) ---------- */

static int test_invalid_format_message(void)
{
    reset_callback_state();

    const pal_t *pal = get_default_pal();
    iot_client_t *client = (iot_client_t *)pal->malloc(sizeof(iot_client_t));
    if (!client) return -1;
    memset(client, 0, sizeof(iot_client_t));
    client->pal = pal;

    strncpy((char *)client->devid, TEST_DEVID, sizeof(client->devid) - 1);
    strncpy((char *)client->secret_key, TEST_SECRET_KEY, sizeof(client->secret_key) - 1);
    strncpy((char *)client->local_key, TEST_LOCAL_KEY, sizeof(client->local_key) - 1);
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", "mqtts://127.0.0.1:11886");
    client->cacert = g_cacert;
    client->message_callback = test_message_callback;

    int ret = iot_client_message_connect(client);
    if (ret != OPRT_OK) {
        printf("  iot_client_message_connect failed: %d\n", ret);
        pal->free(client);
        return -1;
    }

    wait_for_callback(client, 30);

    iot_client_message_disconnect(client);

    int result = -1;
    if (cb_called < 1) {
        printf("  callback not called\n");
    } else {
        printf("  callback called with raw data (len=%zu)\n", cb_data_len);
        if (cb_data_len > 0) {
            printf("  invalid format message correctly forwarded as raw\n");
            result = 0;
        }
    }

    client->mqtt_url[0] = '\0';
    client->cacert = NULL;
    pal->free(client);
    return result;
}

/* ---------- Test 3: wrong key decryption failure ---------- */

static int test_decrypt_fail_wrong_key(void)
{
    reset_callback_state();

    const pal_t *pal = get_default_pal();
    iot_client_t *client = (iot_client_t *)pal->malloc(sizeof(iot_client_t));
    if (!client) return -1;
    memset(client, 0, sizeof(iot_client_t));
    client->pal = pal;

    strncpy((char *)client->devid, TEST_DEVID, sizeof(client->devid) - 1);
    strncpy((char *)client->secret_key, TEST_SECRET_KEY, sizeof(client->secret_key) - 1);
    strncpy((char *)client->local_key, TEST_LOCAL_KEY, sizeof(client->local_key) - 1);
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", "mqtts://127.0.0.1:11887");
    client->cacert = g_cacert;
    client->message_callback = test_message_callback;

    int ret = iot_client_message_connect(client);
    if (ret != OPRT_OK) {
        printf("  iot_client_message_connect failed: %d\n", ret);
        pal->free(client);
        return -1;
    }

    wait_for_callback(client, 30);

    iot_client_message_disconnect(client);

    int result = -1;
    if (cb_called < 1) {
        printf("  callback not called\n");
    } else {
        printf("  callback called with raw data (len=%zu)\n", cb_data_len);
        if (cb_data_len > 0) {
            printf("  wrong-key encrypted message correctly forwarded as raw\n");
            result = 0;
        }
    }

    client->mqtt_url[0] = '\0';
    client->cacert = NULL;
    pal->free(client);
    return result;
}

/* ---------- Test 4: encrypted message (pv23 encrypt→echo→decrypt) ---------- */

static int test_encrypted_message(void)
{
    reset_callback_state();

    const pal_t *pal = get_default_pal();
    iot_client_t *client = (iot_client_t *)pal->malloc(sizeof(iot_client_t));
    if (!client) return -1;
    memset(client, 0, sizeof(iot_client_t));
    client->pal = pal;

    strncpy((char *)client->devid, TEST_DEVID, sizeof(client->devid) - 1);
    strncpy((char *)client->secret_key, TEST_SECRET_KEY, sizeof(client->secret_key) - 1);
    strncpy((char *)client->local_key, TEST_LOCAL_KEY, sizeof(client->local_key) - 1);
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", TEST_MQTT_URL);
    client->cacert = g_cacert;
    client->message_callback = test_message_callback;

    int ret = iot_client_message_connect(client);
    if (ret != OPRT_OK) {
        printf("  iot_client_message_connect failed: %d\n", ret);
        pal->free(client);
        return -1;
    }

    wait_for_callback(client, 20);
    reset_callback_state();

    /* Publish plaintext via iot_client_message_publish (encrypts internally) */
    const char *plaintext = "{\"cmd\":\"encrypted_test\"}";
    size_t pt_len = strlen(plaintext);

    ret = iot_client_message_publish(client,
                                     (const uint8_t *)plaintext, pt_len);
    if (ret != OPRT_OK) {
        printf("  iot_client_message_publish failed: %d\n", ret);
        iot_client_message_disconnect(client);
        client->mqtt_url[0] = '\0';
        client->cacert = NULL;
        pal->free(client);
        return -1;
    }

    wait_for_callback(client, 30);

    iot_client_message_disconnect(client);

    int result = -1;
    if (cb_called < 1) {
        printf("  callback not called for encrypted message\n");
    } else if (cb_data_len != pt_len || memcmp(cb_data, plaintext, pt_len) != 0) {
        printf("  decrypted data mismatch: expected '%s', got '%.*s'\n",
               plaintext, (int)cb_data_len, cb_data);
    } else {
        printf("  decrypted: %.*s\n", (int)cb_data_len, cb_data);
        result = 0;
    }

    client->mqtt_url[0] = '\0';
    client->cacert = NULL;
    pal->free(client);
    return result;
}

/* ---------- Init version reports (ATOP mock + request recorder) ---------- */

static int test_report_init_versions_null_params(void)
{
    iot_client_t client;
    shape_report_client(&client);
    iot_client_config_t cfg = {0};

    if (iot_client_report_init_versions(NULL, &cfg) != OPRT_INVALID_PARAMETER) {
        printf("  expected OPRT_INVALID_PARAMETER for NULL client\n");
        return -1;
    }
    if (iot_client_report_init_versions(&client, NULL) != OPRT_INVALID_PARAMETER) {
        printf("  expected OPRT_INVALID_PARAMETER for NULL config\n");
        return -1;
    }
    return 0;
}

/* Default (flag false): BOTH init reports must reach the ATOP mock — asserted
 * via the recorder, not via a non-NULL client, so a dropped or broken report
 * fails the test instead of passing green. */
static int test_report_init_versions_reports_both(void)
{
    unlink(g_record_path);
    iot_client_t client;
    shape_report_client(&client);
    strcpy(client.devid, "ci_report_tz");
    strcpy(client.time_zone_id, "Asia/Shanghai");
    iot_client_config_t cfg = {0};
    cfg.sw_ver = "1.0.0-msgtest";

    int rt = iot_client_report_init_versions(&client, &cfg);
    if (rt != OPRT_OK) {
        printf("  expected OPRT_OK, got %d\n", rt);
        return -1;
    }

    /* Existence first, so a broken recorder (silent OSError) reads as its own
     * failure instead of blurring into "reports never attempted". */
    if (access(g_record_path, F_OK) != 0) {
        printf("  record file %s missing — recorder broken or no request recorded\n",
               g_record_path);
        return -1;
    }

    int metas = count_report_attempts("tuya.device.meta.save");
    int versions = count_report_attempts("tuya.device.versions.update");
    if (metas != 1 || versions != 1) {
        printf("  expected 1 meta.save + 1 versions.update attempt, got %d + %d\n",
               metas, versions);
        return -1;
    }
    return 0;
}

/* skip_version_report=true: NEITHER report may be attempted. */
static int test_report_init_versions_skipped_by_flag(void)
{
    unlink(g_record_path);
    iot_client_t client;
    shape_report_client(&client);
    iot_client_config_t cfg = {0};
    cfg.skip_version_report = true;

    int rt = iot_client_report_init_versions(&client, &cfg);
    if (rt != OPRT_OK) {
        printf("  expected OPRT_OK, got %d\n", rt);
        return -1;
    }

    int metas = count_report_attempts("tuya.device.meta.save");
    int versions = count_report_attempts("tuya.device.versions.update");
    if (metas != 0 || versions != 0) {
        printf("  expected no attempts, got %d meta.save + %d versions.update\n",
               metas, versions);
        return -1;
    }
    return 0;
}

/* Empty devid: both wrappers reject at their parameter checks, so nothing may
 * reach the network even with the flag unset. */
static int test_report_init_versions_empty_devid_attempts_nothing(void)
{
    unlink(g_record_path);
    iot_client_t client;
    shape_report_client(&client);
    client.devid[0] = '\0';
    iot_client_config_t cfg = {0};

    int rt = iot_client_report_init_versions(&client, &cfg);
    if (rt == OPRT_OK) {
        printf("  expected an error return (both reports rejected), got OPRT_OK\n");
        return -1;
    }

    int metas = count_report_attempts("tuya.device.meta.save");
    int versions = count_report_attempts("tuya.device.versions.update");
    if (metas != 0 || versions != 0) {
        printf("  expected no attempts, got %d meta.save + %d versions.update\n",
               metas, versions);
        return -1;
    }
    return 0;
}

/* ---------- Test 5: auto-connect (the default) must short-circuit when there is no mqtt_url ---------- */

static int test_iot_client_init_autoconnect_no_url(void)
{
    /* Empty devid skips DNS resolution, so mqtt_url stays NULL. The new
     * auto-connect branch (`client->mqtt_url && !config->mqtt_disable_auto_connect`)
     * must safely short-circuit — returning a usable, disconnected client
     * instead of crashing or attempting a connect with NULL URL. */
    iot_client_config_t cfg = {0};
    /* Nothing set: auto-connect is the default. */

    iot_client_t *client = iot_client_init(&cfg);
    if (!client) {
        printf("  iot_client_init returned NULL\n");
        return -1;
    }

    int result = 0;
    if (client->mqtt_url[0] != '\0') {
        printf("  expected mqtt_url unset (no devid → DNS skipped), got '%s'\n", client->mqtt_url);
        result = -1;
    }
    if (client->mqtt != NULL) {
        printf("  expected mqtt=NULL (auto-connect must short-circuit on NULL URL)\n");
        result = -1;
    }
    iot_client_deinit(client);
    return result;
}

/* ---------- Test 6: iot_client_init with auto-connect disabled also stays disconnected ---------- */

static int test_iot_client_init_no_autoconnect(void)
{
    iot_client_config_t cfg = {0};
    cfg.mqtt_disable_auto_connect = true;

    iot_client_t *client = iot_client_init(&cfg);
    if (!client) {
        printf("  iot_client_init returned NULL\n");
        return -1;
    }

    int result = 0;
    if (client->mqtt != NULL) {
        printf("  expected mqtt=NULL (auto_connect disabled)\n");
        result = -1;
    }
    iot_client_deinit(client);
    return result;
}

/* [7] init copies the APP-confirmed OTA callback and its user data */
static int test_iot_client_init_copies_ota_confirm_config(void)
{
    static char user_data;
    iot_client_config_t cfg = {0};
    cfg.ota_confirm_callback = test_ota_confirm_callback;
    cfg.ota_confirm_user_data = &user_data;

    iot_client_t *client = iot_client_init(&cfg);
    if (!client) {
        printf("  iot_client_init returned NULL\n");
        return -1;
    }

    int result = 0;
    if (client->ota_confirm_callback != test_ota_confirm_callback) {
        printf("  ota_confirm_callback was not copied\n");
        result = -1;
    }
    if (client->ota_confirm_user_data != &user_data) {
        printf("  ota_confirm_user_data was not copied\n");
        result = -1;
    }
    iot_client_deinit(client);
    return result;
}

/* [8] the public connect/disconnect wrappers reach the message layer.
 *
 * They exist because iot_client_message_connect() lives in a src-private
 * header: with mqtt_disable_auto_connect set, an app built against the
 * installed headers had no way to bring the link up, and no way to
 * re-establish a dropped one -- while iot_client.h's own config comment told
 * it to call exactly that function. A NULL-client check alone would pass
 * against an empty stub too, so the forwarding is pinned on a verdict only
 * the callee reaches: the missing mqtt_url/devid rejection. */
static int test_public_connect_wrappers_forward(void)
{
    int result = 0;

    if (iot_client_connect(NULL) != OPRT_INVALID_PARAMETER) {
        printf("  iot_client_connect(NULL) must return OPRT_INVALID_PARAMETER\n");
        result = -1;
    }
    iot_client_disconnect(NULL);   /* must be a safe no-op, per the header */

    /* Empty devid skips DNS, so mqtt_url stays unset. That state is rejected
     * only inside iot_client_message_connect(), and without ever opening a
     * socket -- so the verdict below proves the call was forwarded. */
    iot_client_config_t cfg = {0};
    cfg.mqtt_disable_auto_connect = true;
    iot_client_t *client = iot_client_init(&cfg);
    if (!client) {
        printf("  iot_client_init returned NULL\n");
        return -1;
    }

    if (iot_client_connect(client) != OPRT_INVALID_PARAMETER) {
        printf("  connect on a client with no mqtt_url/devid should be rejected\n");
        result = -1;
    }
    if (iot_client_connect(client) != iot_client_message_connect(client)) {
        printf("  public wrapper disagrees with the private entry point\n");
        result = -1;
    }

    /* Never-connected client, disconnected twice: no-op both times. */
    iot_client_disconnect(client);
    iot_client_disconnect(client);
    if (client->mqtt != NULL) {
        printf("  expected mqtt=NULL after disconnect on an unconnected client\n");
        result = -1;
    }

    iot_client_deinit(client);
    return result;
}

/* [9] connect on an already-connected client must not build a second link.
 *
 * iot_client_message_try_connect() assigns client->mqtt unconditionally, so a
 * second pass overwrites the handle and leaks the previous mqtt client, its
 * packet buffer and its open socket -- with nothing left pointing at them. Easy
 * to reach now that iot_client_connect() is public and documented as the way to
 * bring the link up: an app that also left auto-connect enabled calls it on a
 * client that is already connected.
 *
 * Asserting the handle is unchanged is what pins it; the leak itself shows up
 * under test/run_leaks_check.sh. */
static int test_connect_twice_keeps_one_link(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *client = (iot_client_t *)pal->malloc(sizeof(iot_client_t));
    if (!client) return -1;
    memset(client, 0, sizeof(iot_client_t));
    client->pal = pal;
    strncpy((char *)client->devid, TEST_DEVID, sizeof(client->devid) - 1);
    strncpy((char *)client->secret_key, TEST_SECRET_KEY, sizeof(client->secret_key) - 1);
    strncpy((char *)client->local_key, TEST_LOCAL_KEY, sizeof(client->local_key) - 1);
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", TEST_MQTT_URL);
    client->cacert = g_cacert;

    int result = 0;
    if (iot_client_connect(client) != OPRT_OK) {
        printf("  first connect failed\n");
        pal->free(client);
        return -1;
    }
    void *first = client->mqtt;
    if (first == NULL) {
        printf("  connect reported success but left mqtt NULL\n");
        result = -1;
    }

    /* Second call: success, and the same link. */
    if (iot_client_connect(client) != OPRT_OK) {
        printf("  second connect should report OPRT_OK (already connected)\n");
        result = -1;
    }
    if (client->mqtt != first) {
        printf("  second connect replaced the mqtt handle -- the first one leaked\n");
        result = -1;
    }

    iot_client_disconnect(client);
    if (client->mqtt != NULL) {
        printf("  disconnect left mqtt non-NULL\n");
        result = -1;
    }
    client->mqtt_url[0] = '\0';
    pal->free(client);
    return result;
}

/* ---------- Reset callback tests (network-free, plaintext input) ---------- */

static volatile int reset_cb_called = 0;
static int reset_cb_type = -1;   /* int, not iot_reset_type_t: -1 sentinel + %d printing */

static void test_reset_callback(iot_reset_type_t type, void *user_data)
{
    (void)user_data;
    reset_cb_called++;
    reset_cb_type = type;
}

static iot_client_t *make_bare_client(const pal_t *pal, const char *devid)
{
    iot_client_t *client = (iot_client_t *)pal->malloc(sizeof(iot_client_t));
    if (!client) return NULL;
    memset(client, 0, sizeof(iot_client_t));
    client->pal = pal;
    if (devid) strncpy(client->devid, devid, sizeof(client->devid) - 1);
    return client;
}

typedef struct {
    unsigned calls;
    uint16_t packet_id;
    iot_publish_ack_result_t result;
} publish_ack_observation_t;

static void record_publish_ack(uint16_t packet_id, iot_publish_ack_result_t result,
                               void *user_data)
{
    publish_ack_observation_t *observation = user_data;
    observation->calls++;
    observation->packet_id = packet_id;
    observation->result = result;
}

static uint64_t publish_clock_offset_ms;

static uint64_t publish_test_time_ms(void)
{
    return get_default_pal()->time_ms() + publish_clock_offset_ms;
}

/* Holds inbound bytes back (PAL_ERR_AGAIN) so a PUBACK the mock already sent
 * stays unread past a deadline -- only the expiry pass may then classify it. */
static bool publish_hold_reads;

static int publish_test_receive(void *handle, uint8_t *data, size_t len,
                                uint32_t timeout_ms)
{
    if (publish_hold_reads) return PAL_ERR_AGAIN;
    return get_default_pal()->tcp_recv(handle, data, len, timeout_ms);
}

static int test_publish_ack_results(void)
{
    static const uint8_t payload[] = "{\"cmd\":\"publish_ack_test\"}";
    static const uint8_t oversized[AGENTIC_KIT_MQTT_MAX_PACKET_SIZE] = {0};
    const size_t payload_len = sizeof(payload) - 1;
    pal_t pal = *get_default_pal();
    pal.time_ms = publish_test_time_ms;
    pal.tcp_recv = publish_test_receive;
    publish_clock_offset_ms = 0;
    iot_client_t *client = make_bare_client(&pal, TEST_DEVID);
    if (!client) return -1;
    strncpy(client->secret_key, TEST_SECRET_KEY, sizeof(client->secret_key) - 1);
    strncpy(client->local_key, TEST_LOCAL_KEY, sizeof(client->local_key) - 1);
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", TEST_MQTT_URL);
    client->cacert = g_cacert;

    publish_ack_observation_t expired = {0};
    publish_ack_observation_t received = {0};
    publish_ack_observation_t disconnected = {0};
    int result = -1;

    if (iot_client_connect(client) != OPRT_OK) goto cleanup;
    if (iot_client_publish(client, oversized, sizeof(oversized)) != OPRT_MQTT_PAYLOAD_TOO_LARGE ||
        iot_client_publish_with_ack(client, oversized, sizeof(oversized), 500,
                                    record_publish_ack, &expired) != OPRT_MQTT_PAYLOAD_TOO_LARGE) {
        printf("  the queue slot limit must include encryption overhead\n");
        goto cleanup;
    }
    if (iot_client_publish_with_ack(client, payload, payload_len, 500,
                                    record_publish_ack, &expired) != OPRT_OK ||
        iot_client_publish_with_ack(client, payload, payload_len, 5000,
                                    record_publish_ack, &received) != OPRT_OK) {
        printf("  could not queue both QoS 1 publishes\n");
        goto cleanup;
    }
    if (expired.calls || received.calls) {
        printf("  publish completed before MQTT processing\n");
        goto cleanup;
    }

    /* Hold every PUBACK back past the 500 ms deadline, so the expiry pass --
     * not receipt timing -- classifies the first publish. A PUBACK racing the
     * deadline is RECEIVED's business (pinned in the mqtt suite); TIMEOUT here
     * must come from the expiry pass alone. */
    publish_hold_reads = true;
    if (iot_client_process(client, 100) != OPRT_OK) goto cleanup;
    publish_clock_offset_ms += 600;
    if (iot_client_process(client, 100) != OPRT_OK) goto cleanup;
    if (expired.calls != 1 || expired.result != IOT_PUBLISH_ACK_TIMEOUT ||
        !expired.packet_id) {
        printf("  the expired publish did not report TIMEOUT from the expiry pass\n");
        goto cleanup;
    }

    /* Let the held PUBACKs through: the late one retires its record silently
     * (no second report), the in-deadline one reports RECEIVED. */
    publish_hold_reads = false;
    for (unsigned attempt = 0; attempt < 8 && !received.calls; attempt++) {
        if (iot_client_process(client, 100) != OPRT_OK) {
            printf("  MQTT processing failed while waiting for PUBACK\n");
            goto cleanup;
        }
    }
    if (expired.calls != 1 || received.calls != 1 ||
        received.result != IOT_PUBLISH_ACK_RECEIVED ||
        !received.packet_id || expired.packet_id == received.packet_id) {
        printf("  incorrect completion for outstanding publishes\n");
        goto cleanup;
    }

    if (iot_client_publish_with_ack(client, payload, payload_len, 5000,
                                    record_publish_ack, &disconnected) != OPRT_OK) {
        printf("  could not queue publish before disconnect\n");
        goto cleanup;
    }
    iot_client_disconnect(client);
    if (expired.calls != 1 || received.calls != 1 ||
        disconnected.calls != 1 || disconnected.result != IOT_PUBLISH_ACK_DISCONNECTED ||
        disconnected.packet_id != 0 ||
        iot_client_publish_with_ack(client, payload, payload_len, 5000,
                                    record_publish_ack, &disconnected) != OPRT_UNINITIALIZED ||
        disconnected.calls != 1) {
        printf("  incorrect completion after disconnect or failed publish\n");
        goto cleanup;
    }
    result = 0;

cleanup:
    publish_hold_reads = false;
    publish_clock_offset_ms = 0;
    iot_client_deinit(client);
    return result;
}

/* [7] protocol 11 without "type" → UNBIND, consumed */
static int test_reset_unbind(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_bare_client(pal, TEST_DEVID);
    if (!c) { printf("  alloc failed\n"); return -1; }
    int rc = -1;
    reset_cb_called = 0;
    reset_cb_type = -1;
    c->reset_callback = test_reset_callback;

    const char *json = "{\"protocol\":11,\"t\":1700000000,\"data\":{\"gwId\":\"test_device_msg_001\"}}";
    if (!iot_client_message_handle_reset(c, (const uint8_t *)json, strlen(json))) {
        printf("  protocol 11 not consumed\n"); goto out;
    }
    if (reset_cb_called != 1) { printf("  callback not fired (%d)\n", reset_cb_called); goto out; }
    if (reset_cb_type != IOT_RESET_REMOTE_UNBIND) { printf("  expected UNBIND, got %d\n", reset_cb_type); goto out; }
    rc = 0;
out:
    pal->free(c);
    return rc;
}

/* [8] protocol 11 with root "type":"reset_factory" → FACTORY */
static int test_reset_factory(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_bare_client(pal, TEST_DEVID);
    if (!c) { printf("  alloc failed\n"); return -1; }
    int rc = -1;
    reset_cb_called = 0;
    reset_cb_type = -1;
    c->reset_callback = test_reset_callback;

    const char *json = "{\"protocol\":11,\"t\":1700000000,\"type\":\"reset_factory\",\"data\":{\"gwId\":\"test_device_msg_001\"}}";
    if (!iot_client_message_handle_reset(c, (const uint8_t *)json, strlen(json))) {
        printf("  protocol 11 factory not consumed\n"); goto out;
    }
    if (reset_cb_called != 1) { printf("  callback not fired\n"); goto out; }
    if (reset_cb_type != IOT_RESET_REMOTE_FACTORY) { printf("  expected FACTORY, got %d\n", reset_cb_type); goto out; }
    rc = 0;
out:
    pal->free(c);
    return rc;
}

/* [9] foreign gwId → consumed, callback NOT fired */
static int test_reset_foreign_gwid(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_bare_client(pal, TEST_DEVID);
    if (!c) { printf("  alloc failed\n"); return -1; }
    int rc = -1;
    reset_cb_called = 0;
    reset_cb_type = -1;
    c->reset_callback = test_reset_callback;

    const char *json = "{\"protocol\":11,\"data\":{\"gwId\":\"some_other_device\"}}";
    if (!iot_client_message_handle_reset(c, (const uint8_t *)json, strlen(json))) {
        printf("  foreign gwId not consumed\n"); goto out;
    }
    if (reset_cb_called != 0) { printf("  callback should not fire for foreign gwId\n"); goto out; }
    rc = 0;
out:
    pal->free(c);
    return rc;
}

/* [10] non-11 protocols / garbage → passthrough (returns false) */
static int test_reset_passthrough(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_bare_client(pal, TEST_DEVID);
    if (!c) { printf("  alloc failed\n"); return -1; }
    int rc = -1;
    reset_cb_called = 0;
    c->reset_callback = test_reset_callback;

    /* protocol 5 (DP set) */
    static const char dp_json[] = "{\"protocol\":5,\"data\":{\"dps\":{\"1\":true}}}";
    if (iot_client_message_handle_reset(c, (const uint8_t *)dp_json, sizeof(dp_json) - 1)) {
        printf("  protocol 5 consumed\n"); goto out;
    }
    /* no protocol field */
    static const char no_proto_json[] = "{\"type\":\"test\"}";
    if (iot_client_message_handle_reset(c, (const uint8_t *)no_proto_json, sizeof(no_proto_json) - 1)) {
        printf("  no-protocol consumed\n"); goto out;
    }
    /* garbage */
    static const char garbage[] = "not json";
    if (iot_client_message_handle_reset(c, (const uint8_t *)garbage, sizeof(garbage) - 1)) {
        printf("  garbage consumed\n"); goto out;
    }
    if (reset_cb_called != 0) {
        printf("  callback fired on passthrough (%d)\n", reset_cb_called); goto out;
    }
    rc = 0;
out:
    pal->free(c);
    return rc;
}

/* [11] protocol 11 with no callback registered → passthrough (opt-in gate) */
static int test_reset_no_callback_passthrough(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_bare_client(pal, TEST_DEVID);
    if (!c) { printf("  alloc failed\n"); return -1; }
    int rc = -1;
    /* reset_callback is NULL (memset to 0) */

    const char *json = "{\"protocol\":11,\"data\":{\"gwId\":\"test_device_msg_001\"}}";
    if (iot_client_message_handle_reset(c, (const uint8_t *)json, strlen(json))) {
        printf("  protocol 11 consumed without a registered callback\n"); goto out;
    }
    rc = 0;
out:
    pal->free(c);
    return rc;
}

/* ---------- APP-confirmed OTA callback tests (network-free, plaintext) ---------- */

static int test_ota_confirm_channel_from_firmware_type(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_bare_client(pal, TEST_DEVID);
    if (!c) { printf("  alloc failed\n"); return -1; }
    int rc = -1;
    static char user_data;
    reset_ota_confirm_callback_state();
    c->ota_confirm_callback = test_ota_confirm_callback;
    c->ota_confirm_user_data = &user_data;

    const char *json = "{\"protocol\":15,\"t\":1700000000,\"data\":{\"firmwareType\":5}}";
    if (!iot_client_message_handle_ota_confirm(c, (const uint8_t *)json, strlen(json))) {
        printf("  protocol 15 not consumed\n"); goto out;
    }
    if (ota_confirm_cb_called != 1) {
        printf("  callback not fired (%d)\n", ota_confirm_cb_called); goto out;
    }
    if (ota_confirm_cb_channel != 5) {
        printf("  expected channel 5, got %d\n", ota_confirm_cb_channel); goto out;
    }
    if (ota_confirm_cb_user_data != &user_data) {
        printf("  callback user_data mismatch\n"); goto out;
    }
    rc = 0;
out:
    pal->free(c);
    return rc;
}

static int test_ota_confirm_missing_or_invalid_firmware_type_defaults_to_main(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_bare_client(pal, TEST_DEVID);
    if (!c) { printf("  alloc failed\n"); return -1; }
    int rc = -1;
    reset_ota_confirm_callback_state();
    c->ota_confirm_callback = test_ota_confirm_callback;

    const char *json = "{\"protocol\":15,\"t\":1700000000}";
    if (!iot_client_message_handle_ota_confirm(c, (const uint8_t *)json, strlen(json))) {
        printf("  protocol 15 without firmwareType not consumed\n"); goto out;
    }
    if (ota_confirm_cb_called != 1 || ota_confirm_cb_channel != 0) {
        printf("  callback result: called=%d channel=%d (expected 1/0)\n",
               ota_confirm_cb_called, ota_confirm_cb_channel); goto out;
    }

    reset_ota_confirm_callback_state();
    const char *invalid_type_json = "{\"protocol\":15,\"data\":{\"firmwareType\":\"5\"}}";
    if (!iot_client_message_handle_ota_confirm(c, (const uint8_t *)invalid_type_json, strlen(invalid_type_json))) {
        printf("  protocol 15 with malformed firmwareType not consumed\n"); goto out;
    }
    if (ota_confirm_cb_called != 1 || ota_confirm_cb_channel != 0) {
        printf("  malformed firmwareType result: called=%d channel=%d (expected 1/0)\n",
               ota_confirm_cb_called, ota_confirm_cb_channel); goto out;
    }
    rc = 0;
out:
    pal->free(c);
    return rc;
}

static int test_ota_confirm_no_callback_passthrough(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_bare_client(pal, TEST_DEVID);
    if (!c) { printf("  alloc failed\n"); return -1; }
    int rc = -1;
    reset_ota_confirm_callback_state();

    const char *json = "{\"protocol\":15,\"data\":{\"firmwareType\":5}}";
    if (iot_client_message_handle_ota_confirm(c, (const uint8_t *)json, strlen(json))) {
        printf("  protocol 15 consumed without a registered callback\n"); goto out;
    }
    rc = 0;
out:
    pal->free(c);
    return rc;
}

static int test_ota_confirm_non_matching_payloads_passthrough(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_bare_client(pal, TEST_DEVID);
    if (!c) { printf("  alloc failed\n"); return -1; }
    int rc = -1;
    reset_ota_confirm_callback_state();
    c->ota_confirm_callback = test_ota_confirm_callback;

    static const char dp_json[] = "{\"protocol\":5,\"data\":{\"dps\":{\"1\":true}}}";
    static const char no_proto_json[] = "{\"data\":{\"firmwareType\":5}}";
    static const char garbage[] = "not json";
    if (iot_client_message_handle_ota_confirm(c, (const uint8_t *)dp_json, sizeof(dp_json) - 1) ||
        iot_client_message_handle_ota_confirm(c, (const uint8_t *)no_proto_json, sizeof(no_proto_json) - 1) ||
        iot_client_message_handle_ota_confirm(c, (const uint8_t *)garbage, sizeof(garbage) - 1)) {
        printf("  a non-protocol-15 payload was consumed\n"); goto out;
    }
    if (ota_confirm_cb_called != 0) {
        printf("  callback fired on passthrough (%d)\n", ota_confirm_cb_called); goto out;
    }
    rc = 0;
out:
    pal->free(c);
    return rc;
}

/* ---------- AI control dispatch on the decrypted MQTT receive path ---------- */

static int test_encrypted_ai_control_message(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *client = (iot_client_t *)pal->malloc(sizeof(*client));
    const char *envelope =
        "{\"protocol\":9000,\"data\":{\"data\":{"
        "\"type\":\"asrInterrupt\",\"data\":{\"eventId\":\"evt-mqtt\"}}}}";
    int result = -1;

    if (!client) return -1;
    memset(client, 0, sizeof(*client));
    client->pal = pal;
    strncpy(client->devid, TEST_DEVID, sizeof(client->devid) - 1);
    strncpy(client->secret_key, TEST_SECRET_KEY, sizeof(client->secret_key) - 1);
    strncpy(client->local_key, TEST_LOCAL_KEY, sizeof(client->local_key) - 1);
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", TEST_MQTT_URL);
    client->cacert = g_cacert;
    client->message_callback = test_message_callback;
    iot_ai_ctrl_set_callback(client, test_ai_ctrl_callback, NULL);
    reset_callback_state();
    reset_ai_ctrl_callback_state();

    if (iot_client_message_connect(client) != OPRT_OK) goto out;
    (void)wait_for_callback(client, 20);
    reset_callback_state();

    if (iot_client_message_publish(client, (const uint8_t *)envelope,
                                   strlen(envelope)) != OPRT_OK) {
        goto out;
    }
    for (int i = 0; i < 30 && ai_ctrl_cb_called == 0; i++) {
        if (iot_client_message_process(client, 50) != OPRT_OK) goto out;
    }

    if (ai_ctrl_cb_called != 1) {
        printf("  AI control callback count=%d\n", ai_ctrl_cb_called);
    } else if (strcmp(ai_ctrl_cb_type, "asrInterrupt") != 0) {
        printf("  AI control type=%s\n", ai_ctrl_cb_type);
    } else if (!strstr(ai_ctrl_cb_data, "\"eventId\":\"evt-mqtt\"")) {
        printf("  AI control data=%s\n", ai_ctrl_cb_data);
    } else if (cb_called != 0) {
        printf("  raw callback received consumed control message\n");
    } else {
        result = 0;
    }

out:
    iot_client_message_disconnect(client);
    client->cacert = NULL;
    pal->free(client);
    return result;
}

/* ---------- main ---------- */

int main(void)
{
    setbuf(stdout, NULL);
    setbuf(stderr, NULL);

    printf("========== IoT Client Message Test Suite ==========\n");

    const pal_t *pal = get_default_pal();
    iot_init(pal);

    g_cacert = load_file(pal, TEST_CONFIG_DIR "/root_cert.pem");
    if (!g_cacert) {
        fprintf(stderr, "Warning: CA cert not loaded, TLS tests may fail\n");
    }

    if (start_mock() != 0) {
        fprintf(stderr, "Failed to start message mock\n");
        return 1;
    }
    if (start_mock_invalid_format() != 0) {
        fprintf(stderr, "Failed to start message mock (invalid format)\n");
        stop_mock();
        return 1;
    }
    if (start_mock_wrong_key() != 0) {
        fprintf(stderr, "Failed to start message mock (wrong key)\n");
        stop_mock_invalid();
        stop_mock();
        return 1;
    }

    /* Success tests */
    RUN_TEST(test_raw_message);
    RUN_TEST(test_encrypted_message);
    RUN_TEST(test_publish_ack_results);
    RUN_TEST(test_encrypted_ai_control_message);

    /* Failure tests */
    RUN_TEST(test_invalid_format_message);
    RUN_TEST(test_decrypt_fail_wrong_key);

    /* Init version reports: driven through the ATOP mock with a request
     * recorder, so the flag's effect (reports made / not made) is asserted
     * on the wire, not just inferred from a non-NULL client. */
    if (start_atop_mock() != 0) {
        fprintf(stderr, "Failed to start ATOP mock\n");
        stop_atop_mock();
        stop_mock_wrongkey();
        stop_mock_invalid();
        stop_mock();
        return 1;
    }
    RUN_TEST(test_report_init_versions_null_params);
    RUN_TEST(test_report_init_versions_reports_both);
    RUN_TEST(test_report_init_versions_skipped_by_flag);
    RUN_TEST(test_report_init_versions_empty_devid_attempts_nothing);
    stop_atop_mock();

    /* iot_client_init + auto-connect (no mocks needed: empty devid skips DNS) */
    RUN_TEST(test_iot_client_init_autoconnect_no_url);
    RUN_TEST(test_iot_client_init_no_autoconnect);
    RUN_TEST(test_iot_client_init_copies_ota_confirm_config);
    RUN_TEST(test_public_connect_wrappers_forward);
    RUN_TEST(test_connect_twice_keeps_one_link);

    /* Reset callback tests (network-free, no mocks needed) */
    RUN_TEST(test_reset_unbind);
    RUN_TEST(test_reset_factory);
    RUN_TEST(test_reset_foreign_gwid);
    RUN_TEST(test_reset_passthrough);
    RUN_TEST(test_reset_no_callback_passthrough);

    /* APP-confirmed OTA callback tests (network-free, no mocks needed) */
    RUN_TEST(test_ota_confirm_channel_from_firmware_type);
    RUN_TEST(test_ota_confirm_missing_or_invalid_firmware_type_defaults_to_main);
    RUN_TEST(test_ota_confirm_no_callback_passthrough);
    RUN_TEST(test_ota_confirm_non_matching_payloads_passthrough);

    stop_mock_wrongkey();
    stop_mock_invalid();
    stop_mock();
    pal->free(g_cacert);

    printf("\n========== Results: %d/%d passed ==========\n",
           tests_passed, tests_run);
    return (tests_passed == tests_run) ? 0 : 1;
}
