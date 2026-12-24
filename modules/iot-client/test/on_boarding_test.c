#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/select.h>

#include "iot_on_boarding.h"
#include "iot_client.h"
#include "iot_dns.h"
#include "iot_dp.h"
#include "iot_internal.h"


#define MOCK_DNS_HOST  "127.0.0.1"
#define MOCK_DNS_PORT  8198
#define MOCK_MQTT_PORT 11884
#define MOCK_ATOP_PORT 8443

#define TEST_UUID    "uuid_ci_test_12345678"
#define TEST_AUTHKEY "ci_authkey_1234567890abcdef"
#define TEST_SW_VER  "1.0.0"
#define TEST_PK      "ci_test_product_key"
#define TEST_PV      "2.0"
#define TEST_BV      "1.0"

static pid_t dns_mock_pid = -1;
static pid_t mqtt_mock_pid = -1;
static pid_t atop_mock_pid = -1;
static int tests_run = 0;
static int tests_passed = 0;
static char *g_cacert = NULL;
static const pal_t *base_pal;
static pal_t public_activation_pal;
static bool track_public_activation;
static unsigned mqtt_attempts, atop_attempts, dns_attempts, fail_mqtt_attempt, fail_dns_attempt;

static void *public_activation_connect(const char *host, uint16_t port, uint32_t timeout_ms)
{
    if (track_public_activation) {
        if (strcmp(host, IOT_DNS_DEFAULT_HOST) == 0) {
            if (++dns_attempts == fail_dns_attempt) return NULL;
            host = MOCK_DNS_HOST;
            port = MOCK_DNS_PORT;
        }
        if (strcmp(host, MOCK_DNS_HOST) != 0) return NULL;
        if (port == MOCK_ATOP_PORT) atop_attempts++;
        if (port == MOCK_MQTT_PORT && ++mqtt_attempts == fail_mqtt_attempt) return NULL;
    }
    return base_pal->tcp_connect(host, port, timeout_ms);
}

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

/* ---------- Mock server lifecycle ---------- */

static int start_dns_mock(void)
{
    dns_mock_pid = fork();
    if (dns_mock_pid == 0) {
        setenv("DNS_MOCK_USE_SSL", "1", 1);
        execlp(PYTHON3_EXEC, PYTHON3_EXEC, DNS_MOCK_PATH, NULL);
        perror("execlp dns mock failed");
        _exit(1);
    }
    if (dns_mock_pid < 0) {
        perror("fork dns mock");
        return -1;
    }
    printf("DNS mock started (pid %d, port %u)\n", dns_mock_pid, MOCK_DNS_PORT);
    return OPRT_OK;
}

static int start_mqtt_mock(void)
{
    mqtt_mock_pid = fork();
    if (mqtt_mock_pid == 0) {
        execlp(PYTHON3_EXEC, PYTHON3_EXEC, ONBOARDING_MQTT_MOCK_PATH, NULL);
        perror("execlp mqtt mock failed");
        _exit(1);
    }
    if (mqtt_mock_pid < 0) {
        perror("fork mqtt mock");
        return -1;
    }
    printf("OnBoarding MQTT mock started (pid %d, port %u)\n", mqtt_mock_pid, MOCK_MQTT_PORT);
    return OPRT_OK;
}

static int start_atop_mock(bool use_tls)
{
    atop_mock_pid = fork();
    if (atop_mock_pid == 0) {
        setenv("ATOP_MOCK_USE_SSL", use_tls ? "1" : "0", 1);
        setenv("ATOP_MOCK_PORT", "8443", 1);
        execlp(PYTHON3_EXEC, PYTHON3_EXEC, ATOP_MOCK_PATH, NULL);
        perror("execlp atop mock failed");
        _exit(1);
    }
    if (atop_mock_pid < 0) {
        perror("fork atop mock");
        return -1;
    }
    printf("ATOP mock started (pid %d, port %u)\n", atop_mock_pid, MOCK_ATOP_PORT);
    return OPRT_OK;
}

static void stop_mock(pid_t *pid, const char *name)
{
    if (*pid > 0) {
        printf("Stopping %s (pid %d)...\n", name, *pid);
        kill(*pid, SIGTERM);
        waitpid(*pid, NULL, 0);
        *pid = -1;
    }
}

/* Wait until 127.0.0.1:port accepts a TCP connection, up to timeout_ms. The
 * mocks are fork+exec'd Python servers; a blind sleep raced their startup on a
 * loaded CI box (the first real test connect could hit a not-yet-draining accept
 * loop and time out ~8s). A non-blocking connect probe is used so a momentarily
 * saturated backlog can't hang the probe itself. Returns 0 once connectable. */
static int wait_for_port(uint16_t port, int timeout_ms)
{
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(port);
    inet_pton(AF_INET, MOCK_DNS_HOST, &addr.sin_addr);

    const int step_ms = 50;
    for (int waited = 0; waited <= timeout_ms; waited += step_ms) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd >= 0) {
            int fl = fcntl(fd, F_GETFL, 0);
            fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            int rc = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
            if (rc == 0) { close(fd); return 0; }
            if (rc < 0 && errno == EINPROGRESS) {
                fd_set wfds; FD_ZERO(&wfds); FD_SET(fd, &wfds);
                struct timeval tv = { .tv_sec = 0, .tv_usec = 300 * 1000 };
                if (select(fd + 1, NULL, &wfds, NULL, &tv) > 0) {
                    int err = 0; socklen_t len = sizeof(err);
                    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len);
                    if (err == 0) { close(fd); return 0; }
                }
            }
            close(fd);
        }
        usleep(step_ms * 1000);
    }
    return -1;
}

/* Barrier: don't start the tests until all three mocks are accepting. */
static int wait_for_mocks(void)
{
    if (wait_for_port(MOCK_DNS_PORT, 15000) != 0) {
        fprintf(stderr, "DNS mock (%u) never became connectable\n", MOCK_DNS_PORT);
        return -1;
    }
    if (wait_for_port(MOCK_MQTT_PORT, 15000) != 0) {
        fprintf(stderr, "MQTT mock (%u) never became connectable\n", MOCK_MQTT_PORT);
        return -1;
    }
    if (wait_for_port(MOCK_ATOP_PORT, 15000) != 0) {
        fprintf(stderr, "ATOP mock (%u) never became connectable\n", MOCK_ATOP_PORT);
        return -1;
    }
    return 0;
}

/* ---------- Test: NULL parameter validation ---------- */

static int test_on_boarding_null_params(void)
{
    const pal_t *pal = get_default_pal();
    int ret = on_boarding_with_qrcode(pal, NULL, NULL);
    if (ret != OPRT_INVALID_PARAMETER) {
        printf("  expected OPRT_INVALID_PARAMETER, got %d\n", ret);
        return -1;
    }

    on_boarding_config_t cfg = {0};
    ret = on_boarding_with_qrcode(pal, &cfg, NULL);
    if (ret != OPRT_INVALID_PARAMETER) {
        printf("  expected OPRT_INVALID_PARAMETER for NULL response, got %d\n", ret);
        return -1;
    }
    return OPRT_OK;
}

/* ---------- Test: full on_boarding_with_qrcode flow ---------- */

static int test_on_boarding_qrcode_flow(void)
{
    const pal_t *pal = get_default_pal();
    on_boarding_config_t cfg = {0};
    strncpy(cfg.uuid, TEST_UUID, sizeof(cfg.uuid) - 1);
    strncpy(cfg.authkey, TEST_AUTHKEY, sizeof(cfg.authkey) - 1);
    strncpy(cfg.sw_ver, TEST_SW_VER, sizeof(cfg.sw_ver) - 1);
    strncpy(cfg.product_key, TEST_PK, sizeof(cfg.product_key) - 1);
    strncpy(cfg.pv, TEST_PV, sizeof(cfg.pv) - 1);
    strncpy(cfg.bv, TEST_BV, sizeof(cfg.bv) - 1);
    cfg.timeout_ms = 10000;
    cfg.dns_host = MOCK_DNS_HOST;
    cfg.dns_port = MOCK_DNS_PORT;
    cfg.cacert = g_cacert;

    on_boarding_response_t resp = {0};
    int ret = on_boarding_with_qrcode(pal, &cfg, &resp);

    if (ret != OPRT_OK) {
        printf("  on_boarding_with_qrcode failed: %d\n", ret);
        return -1;
    }

    pal->free(resp.schema);
    if (resp.devid[0] == '\0') {
        printf("  response missing devid\n");
        return -1;
    }

    printf("  devid      : %s\n", resp.devid);
    printf("  secret_key : %s\n", resp.secret_key);
    printf("  local_key  : %s\n", resp.local_key);
    printf("  region     : %d\n", resp.region);
    return OPRT_OK;
}

/* ---------- Test: on_boarding_with_token NULL/empty parameter validation ---------- */

static int test_on_boarding_with_token_null_config(void)
{
    const pal_t *pal = get_default_pal();
    on_boarding_response_t resp = {0};
    int ret = on_boarding_with_token(pal, NULL, "AYsome_token0000", &resp);
    if (ret != OPRT_INVALID_PARAMETER) {
        printf("  expected OPRT_INVALID_PARAMETER for NULL config, got %d\n", ret);
        return -1;
    }
    return OPRT_OK;
}

static int test_on_boarding_with_token_null_token(void)
{
    const pal_t *pal = get_default_pal();
    on_boarding_config_t cfg = {0};
    on_boarding_response_t resp = {0};
    int ret = on_boarding_with_token(pal, &cfg, NULL, &resp);
    if (ret != OPRT_INVALID_PARAMETER) {
        printf("  expected OPRT_INVALID_PARAMETER for NULL token, got %d\n", ret);
        return -1;
    }
    return OPRT_OK;
}

static int test_on_boarding_with_token_empty_token(void)
{
    const pal_t *pal = get_default_pal();
    on_boarding_config_t cfg = {0};
    on_boarding_response_t resp = {0};
    int ret = on_boarding_with_token(pal, &cfg, "", &resp);
    if (ret != OPRT_INVALID_PARAMETER) {
        printf("  expected OPRT_INVALID_PARAMETER for empty token, got %d\n", ret);
        return -1;
    }
    return OPRT_OK;
}

static int test_on_boarding_with_token_null_response(void)
{
    const pal_t *pal = get_default_pal();
    on_boarding_config_t cfg = {0};
    int ret = on_boarding_with_token(pal, &cfg, "AYsome_token0000", NULL);
    if (ret != OPRT_INVALID_PARAMETER) {
        printf("  expected OPRT_INVALID_PARAMETER for NULL response, got %d\n", ret);
        return -1;
    }
    return OPRT_OK;
}

/* ---------- Test: full on_boarding_with_token flow ---------- */

static int test_on_boarding_with_token_flow(void)
{
    const pal_t *pal = get_default_pal();
    on_boarding_config_t cfg = {0};
    strncpy(cfg.uuid, TEST_UUID, sizeof(cfg.uuid) - 1);
    strncpy(cfg.authkey, TEST_AUTHKEY, sizeof(cfg.authkey) - 1);
    strncpy(cfg.sw_ver, TEST_SW_VER, sizeof(cfg.sw_ver) - 1);
    strncpy(cfg.product_key, TEST_PK, sizeof(cfg.product_key) - 1);
    strncpy(cfg.pv, TEST_PV, sizeof(cfg.pv) - 1);
    strncpy(cfg.bv, TEST_BV, sizeof(cfg.bv) - 1);
    cfg.env = TEST;
    cfg.cacert = g_cacert;

    on_boarding_response_t resp = {0};
    int ret = on_boarding_with_token(pal, &cfg, "AYci_test_token0000", &resp);

    if (ret != OPRT_OK) {
        printf("  on_boarding_with_token failed: %d\n", ret);
        return -1;
    }
    if (!resp.schema) return -1;
    pal->free(resp.schema);
    if (resp.devid[0] == '\0') {
        printf("  response missing devid\n");
        return -1;
    }
    printf("  devid      : %s\n", resp.devid);
    printf("  secret_key : %s\n", resp.secret_key);
    printf("  local_key  : %s\n", resp.local_key);
    printf("  region     : %d\n", resp.region);
    return OPRT_OK;
}

/* A missing schema does not invalidate cloud credentials. */
static int test_on_boarding_token_without_schema(void)
{
    const pal_t *pal = get_default_pal();
    on_boarding_config_t cfg = {0};
    strncpy(cfg.uuid, TEST_UUID, sizeof(cfg.uuid) - 1);
    strncpy(cfg.authkey, TEST_AUTHKEY, sizeof(cfg.authkey) - 1);
    strncpy(cfg.sw_ver, TEST_SW_VER, sizeof(cfg.sw_ver) - 1);
    strncpy(cfg.product_key, TEST_PK, sizeof(cfg.product_key) - 1);
    strncpy(cfg.pv, TEST_PV, sizeof(cfg.pv) - 1);
    strncpy(cfg.bv, TEST_BV, sizeof(cfg.bv) - 1);
    cfg.env = TEST;
    cfg.cacert = g_cacert;

    on_boarding_response_t resp = {0};
    int ret = on_boarding_with_token(pal, &cfg, "AYNOSCHEMA_tkn0000", &resp);
    if (ret != OPRT_OK || !resp.devid[0] || resp.schema || resp.schema_id[0]) {
        pal->free(resp.schema);
        return -1;
    }
    return OPRT_OK;
}

static int test_public_activation_connects_without_usable_schema(void)
{
    const char *tokens[] = {"AYNOSCHEMA0000", "AYEMPTYSCHEMA0000", "AYBADSCHEMA0000",
                            "AYOBJECTSCHEMA0000", "AYBROKENSCHEMA0000", "AYBLANKSCHEMA0000"};
    iot_on_boarding_config_t cfg = {
        .uuid = TEST_UUID, .authkey = TEST_AUTHKEY, .product_key = TEST_PK,
        .env = TEST, .timeout_ms = 10000, .skip_version_report = true,
    };
    for (size_t i = 0; i < sizeof(tokens) / sizeof(tokens[0]); ++i) {
        track_public_activation = true;
        mqtt_attempts = atop_attempts = dns_attempts = 0;
        fail_dns_attempt = fail_mqtt_attempt = 0;
        iot_client_t *client = iot_client_init_on_boarding_with_token(&cfg, tokens[i]);
        track_public_activation = false;
        iot_dp_value_t value;
        bool ok = client && client->mqtt && !client->schema &&
                  !strcmp(client->devid, "ci_device_test_001") &&
                  !strcmp(client->schema_id, i == 0 ? "" : "mock_schema_id") &&
                  atop_attempts == 1 && mqtt_attempts == 1 &&
                  iot_dp_get(client, 1, &value) == OPRT_DP_INVALID_ID;
        iot_client_deinit(client);
        if (!ok) {
            printf("  unexpected cloud Activation result for schema case %zu\n", i);
            return -1;
        }
    }
    return 0;
}

typedef enum {
    TEST_ACTIVATION_QR_CODE,
    TEST_ACTIVATION_TOKEN,
    TEST_ACTIVATION_OPENSDK,
} test_activation_kind_t;

static int test_public_activation_connect(test_activation_kind_t kind, bool auto_connect,
                                          const char *time_zone_id, bool fail_mqtt)
{
    /* Use the loopback DNS mock and plain ATOP fixture for this test. The DNS
     * mock certificate names the loopback address, while the SDK uses the
     * production hostname as SNI for this public entry. */
    iot_on_boarding_config_t config = {
        .uuid = TEST_UUID, .authkey = TEST_AUTHKEY, .product_key = TEST_PK,
        .timeout_ms = 10000, .env = TEST, .skip_version_report = true,
        .mqtt_disable_auto_connect = !auto_connect,
        .time_zone_id = time_zone_id,
    };
    if (kind == TEST_ACTIVATION_OPENSDK) {
        config.region = EU;
        strcpy(config.product_key, time_zone_id ? "ci_opensdk_tz" : "ci_opensdk_product_key");
        strcpy(config.firmware_key, "ci_firmware_key");
    } else if (time_zone_id) {
        strcpy(config.product_key, "ci_provisioning_tz");
    }
    track_public_activation = true;
    mqtt_attempts = atop_attempts = dns_attempts = 0;
    fail_dns_attempt = 0;
    /* QR uses a separate MQTT connection to receive the activation message. */
    unsigned initial_attempts = (kind == TEST_ACTIVATION_QR_CODE ? 1u : 0u)
                              + (auto_connect ? 1u : 0u);
    bool expect_connected = auto_connect && !fail_mqtt;
    fail_mqtt_attempt = fail_mqtt && auto_connect ? initial_attempts : 0u;
    iot_client_t *client;
    if (kind == TEST_ACTIVATION_OPENSDK) {
        client = iot_client_init_on_boarding_without_token(&config);
    } else if (kind == TEST_ACTIVATION_TOKEN) {
        client = iot_client_init_on_boarding_with_token(&config, "AYWITHSCHEMA0000");
    } else {
        client = iot_client_init_on_boarding(&config);
    }
    int result = -1;
    if (!client || (client->mqtt != NULL) != expect_connected ||
        mqtt_attempts != initial_attempts || atop_attempts != 1 ||
        strcmp(client->devid, "ci_device_test_001") != 0 ||
        strcmp(client->secret_key, "1234567890abcdef") != 0 ||
        strcmp(client->local_key, "1234567890abcdef") != 0 ||
        strcmp(client->time_zone_id, time_zone_id ? time_zone_id : "") != 0 ||
        strcmp(client->schema_id, "mock_schema_id") != 0) {
        printf("  unexpected Activation artefact or device MQTT state\n");
        goto done;
    }
    if (kind == TEST_ACTIVATION_OPENSDK && (client->region != config.region || client->env != config.env)) {
        printf("  expected the configured OpenSDK region and environment\n");
        goto done;
    }
    {
        iot_dp_value_t value;
        if (!client->schema || iot_dp_get(client, 1, &value) != OPRT_OK ||
            value.type != IOT_DP_TYPE_BOOL || value.value.boolean) {
            printf("  expected usable schema and its default DP value\n");
            goto done;
        }
    }
    if (!expect_connected &&
        (iot_client_connect(client) != OPRT_OK || !client->mqtt ||
         mqtt_attempts != initial_attempts + 1 || atop_attempts != 1)) {
        printf("  expected MQTT reconnect with the same credentials and no new Activation\n");
        goto done;
    }
    result = 0;

done:
    iot_client_deinit(client);
    track_public_activation = false;
    return result;
}

static int test_public_token_activation_keeps_credentials(void)
{
    return test_public_activation_connect(TEST_ACTIVATION_TOKEN, true, NULL, true);
}

static int test_public_token_activation_connects(void)
{
    return test_public_activation_connect(TEST_ACTIVATION_TOKEN, true, NULL, false);
}

static int test_public_qrcode_activation_keeps_credentials(void)
{
    return test_public_activation_connect(TEST_ACTIVATION_QR_CODE, true, NULL, true);
}

static int test_public_qrcode_activation_connects(void)
{
    return test_public_activation_connect(TEST_ACTIVATION_QR_CODE, true, "Asia/Shanghai", false);
}

static int test_public_token_activation_defers_device_mqtt(void)
{
    return test_public_activation_connect(TEST_ACTIVATION_TOKEN, false, "Asia/Shanghai", false);
}

static int test_public_opensdk_activation_defers_device_mqtt(void)
{
    return test_public_activation_connect(TEST_ACTIVATION_OPENSDK, false, NULL, false);
}

static int test_public_opensdk_activation_keeps_credentials(void)
{
    return test_public_activation_connect(TEST_ACTIVATION_OPENSDK, true, "Asia/Shanghai", true);
}

static int test_public_token_activation_recovers_after_dns_failure(void)
{
    iot_on_boarding_config_t config = {
        .uuid = TEST_UUID, .authkey = TEST_AUTHKEY, .product_key = TEST_PK,
        .timeout_ms = 10000, .env = TEST, .skip_version_report = true,
    };
    track_public_activation = true;
    mqtt_attempts = atop_attempts = dns_attempts = 0;
    fail_mqtt_attempt = 0;
    fail_dns_attempt = 1;

    iot_client_t *client = iot_client_init_on_boarding_with_token(&config, "AYWITHSCHEMA0000");
    int result = -1;
    if (!client || client->mqtt || client->mqtt_url[0] != '\0' ||
        dns_attempts != 1 || mqtt_attempts != 0 || atop_attempts != 1 ||
        strcmp(client->devid, "ci_device_test_001") != 0 ||
        strcmp(client->secret_key, "1234567890abcdef") != 0 ||
        strcmp(client->local_key, "1234567890abcdef") != 0) {
        printf("  expected activated client with unresolved mqtt_url after DNS failure\n");
        goto done;
    }
    if (iot_client_connect(client) != OPRT_OK || !client->mqtt ||
        client->mqtt_url[0] == '\0' || dns_attempts != 2 ||
        mqtt_attempts != 1 || atop_attempts != 1) {
        printf("  expected iot_client_connect() to retry DNS and connect without re-activating\n");
        goto done;
    }
    result = 0;

done:
    iot_client_deinit(client);
    track_public_activation = false;
    fail_dns_attempt = 0;
    return result;
}

/* ---------- Test: timeout when no activation message ---------- */

static int test_on_boarding_timeout(void)
{
    const pal_t *pal = get_default_pal();
    on_boarding_config_t cfg = {0};
    strncpy(cfg.uuid, TEST_UUID, sizeof(cfg.uuid) - 1);
    strncpy(cfg.authkey, TEST_AUTHKEY, sizeof(cfg.authkey) - 1);
    strncpy(cfg.sw_ver, TEST_SW_VER, sizeof(cfg.sw_ver) - 1);
    strncpy(cfg.product_key, TEST_PK, sizeof(cfg.product_key) - 1);
    strncpy(cfg.pv, TEST_PV, sizeof(cfg.pv) - 1);
    strncpy(cfg.bv, TEST_BV, sizeof(cfg.bv) - 1);

    // Point DNS to a port with no server → DNS query fails → should return -1
    cfg.timeout_ms = 1000;
    cfg.dns_host = "127.0.0.1";
    cfg.dns_port = 19998;

    on_boarding_response_t resp = {0};
    int ret = on_boarding_with_qrcode(pal, &cfg, &resp);

    if (ret == 0) {
        printf("  expected failure, but got success\n");
        return -1;
    }
    return OPRT_OK;
}

/* ---------- main ---------- */

int main(void)
{
    setbuf(stdout, NULL);
    setbuf(stderr, NULL);

    printf("========== OnBoarding Test Suite ==========\n");

    const pal_t *pal = get_default_pal();
    base_pal = pal;
    public_activation_pal = *pal;
    public_activation_pal.tcp_connect = public_activation_connect;
    iot_init(&public_activation_pal);

    g_cacert = load_file(pal, TEST_CONFIG_DIR "/root_cert.pem");
    if (!g_cacert) {
        fprintf(stderr, "Warning: CA cert not loaded, TLS tests may skip verification\n");
    }

    if (start_dns_mock() != 0 || start_mqtt_mock() != 0 || start_atop_mock(true) != 0) {
        fprintf(stderr, "Failed to start mock servers\n");
        stop_mock(&dns_mock_pid, "DNS mock");
        stop_mock(&mqtt_mock_pid, "MQTT mock");
        stop_mock(&atop_mock_pid, "ATOP mock");
        pal->free(g_cacert);
        return 1;
    }
    /* Wait until every mock is actually accepting before the first test connects
     * (replaces a blind sleep that raced mock startup on a loaded CI box). */
    if (wait_for_mocks() != 0) {
        stop_mock(&dns_mock_pid, "DNS mock");
        stop_mock(&mqtt_mock_pid, "MQTT mock");
        stop_mock(&atop_mock_pid, "ATOP mock");
        pal->free(g_cacert);
        return 1;
    }

    RUN_TEST(test_on_boarding_null_params);
    RUN_TEST(test_on_boarding_with_token_null_config);
    RUN_TEST(test_on_boarding_with_token_null_token);
    RUN_TEST(test_on_boarding_with_token_empty_token);
    RUN_TEST(test_on_boarding_with_token_null_response);
    RUN_TEST(test_on_boarding_timeout);
    RUN_TEST(test_on_boarding_with_token_flow);
    RUN_TEST(test_on_boarding_token_without_schema);
    RUN_TEST(test_on_boarding_qrcode_flow);

    stop_mock(&atop_mock_pid, "ATOP mock");
    bool public_mock_ready = start_atop_mock(false) == 0 && wait_for_port(MOCK_ATOP_PORT, 5000) == 0;
    if (public_mock_ready) {
        RUN_TEST(test_public_token_activation_connects);
        RUN_TEST(test_public_activation_connects_without_usable_schema);
        RUN_TEST(test_public_token_activation_keeps_credentials);
        RUN_TEST(test_public_qrcode_activation_connects);
        RUN_TEST(test_public_qrcode_activation_keeps_credentials);
        RUN_TEST(test_public_token_activation_defers_device_mqtt);
        RUN_TEST(test_public_opensdk_activation_defers_device_mqtt);
        RUN_TEST(test_public_opensdk_activation_keeps_credentials);
        RUN_TEST(test_public_token_activation_recovers_after_dns_failure);
    } else {
        fprintf(stderr, "Plain ATOP mock did not become ready for public Activation tests\n");
    }

    stop_mock(&dns_mock_pid, "DNS mock");
    stop_mock(&mqtt_mock_pid, "MQTT mock");
    stop_mock(&atop_mock_pid, "ATOP mock");

    pal->free(g_cacert);

    printf("\n========== Results: %d/%d passed ==========\n",
           tests_passed, tests_run);
    return (public_mock_ready && tests_passed == tests_run) ? 0 : 1;
}
