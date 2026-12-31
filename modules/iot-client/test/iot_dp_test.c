/*
 * DP management layer tests.
 *
 * Most cases are network-free: the test target inherits the library's src/ on
 * its include path, so it drives the internal hooks (iot_dp_rebuild /
 * iot_dp_dispatch_downlink / iot_dp_deinit) plus the public iot_dp_* API
 * directly on a hand-built iot_client_t — no MQTT needed.
 *
 * Three cases use mocks (reusing the existing harness pattern):
 *   - report round-trip via message_mock.py (publish -> echo -> dispatch);
 *   - report with PAL UTC unavailable: still publishes, logs why it carries t=0;
 *   - schema upgrade via atop_mock.py (tuya.device.schema.newest.get).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/wait.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>

#include "iot_client.h"
#include "iot_client_message.h"
#include "iot_internal.h"
#include "iot_dp.h"
#include "iot_dp_internal.h"
#include "atop.h"
#include "test_log.h"

/* ---- mock endpoints (match atop_test.c / iot_client_message_test.c) ---- */
#define MSG_MOCK_PORT   11885
#define MSG_MOCK_URL    "mqtts://127.0.0.1:11885"
#define ATOP_MOCK_HOST  "127.0.0.1"
#define ATOP_MOCK_PORT  8443
#define ATOP_MOCK_URL   "https://127.0.0.1:8443"

/* device identity that matches test/config/atop.conf (sec_key / device_id) */
#define TEST_DEVID      "ci_device_test_001"
#define TEST_SECRET_KEY "1234567890abcdef"
#define TEST_LOCAL_KEY  "0123456789abcdef"

static const char *TEST_SCHEMA =
    "["
    "{\"id\":1,\"type\":\"bool\",\"mode\":\"rw\"},"
    "{\"id\":2,\"type\":\"value\",\"mode\":\"rw\",\"property\":{\"min\":0,\"max\":1000}},"
    "{\"id\":3,\"type\":\"enum\",\"mode\":\"rw\",\"property\":{\"range\":[\"white\",\"warm\",\"cold\"]}},"
    "{\"id\":4,\"type\":\"string\",\"mode\":\"rw\",\"property\":{\"maxlen\":16}},"
    "{\"id\":5,\"type\":\"raw\",\"mode\":\"wr\",\"property\":{\"maxlen\":64}}"
    "]";

static pid_t msg_mock_pid = -1;
static pid_t atop_mock_pid = -1;
static int tests_run = 0;
static int tests_passed = 0;
static char *g_cacert = NULL;

/* One process-wide cJSON binding, with allocation failures normally disabled.
 * Every wrapper delegates to the default PAL's heap; legacy cases may continue
 * using the default PAL directly without introducing a second heap. */
static const pal_t *local_test_base_pal;
static pal_t local_test_pal;
static long local_alloc_fail_after = -1;
static int local_lock_depth;
static unsigned local_failed_locked_allocs;
static int local_connect_attempts = -1;

static void *local_test_connect(const char *host, uint16_t port, uint32_t timeout_ms)
{
    if (local_connect_attempts < 0) return local_test_base_pal->tcp_connect(host, port, timeout_ms);
    local_connect_attempts++;
    return NULL;
}

static void *local_test_malloc(size_t len)
{
    if (local_alloc_fail_after == 0) {
        if (local_lock_depth > 0) ++local_failed_locked_allocs;
        return NULL;
    }
    if (local_alloc_fail_after > 0) --local_alloc_fail_after;
    return local_test_base_pal->malloc(len);
}

static void local_test_lock(void *mutex)
{
    local_test_base_pal->mutex_lock(mutex);
    ++local_lock_depth;
}

static void local_test_unlock(void *mutex)
{
    --local_lock_depth;
    local_test_base_pal->mutex_unlock(mutex);
}

#define RUN_TEST(fn)                                       \
    do {                                                   \
        tests_run++;                                       \
        printf("\n--- [%d] %s ---\n", tests_run, #fn);     \
        if ((fn)() == 0) { tests_passed++; printf("  PASS\n"); } \
        else { printf("  FAIL\n"); }                       \
    } while (0)

/* ---- DP callback capture ---- */
static int      dp_cb_count;
static uint8_t  dp_cb_ids[16];
static iot_dp_value_t dp_cb_vals[16];
static char     dp_cb_str[16][64];

static void reset_dp_cb(void)
{
    dp_cb_count = 0;
    memset(dp_cb_ids, 0, sizeof(dp_cb_ids));
    memset(dp_cb_vals, 0, sizeof(dp_cb_vals));
    memset(dp_cb_str, 0, sizeof(dp_cb_str));
}

static void dp_callback(uint8_t dp_id, const iot_dp_value_t *value, void *user_data)
{
    (void)user_data;
    if (dp_cb_count >= 16) return;
    int i = dp_cb_count++;
    dp_cb_ids[i] = dp_id;
    dp_cb_vals[i] = *value;
    if (value->type == IOT_DP_TYPE_STRING && value->value.string) {
        strncpy(dp_cb_str[i], value->value.string, sizeof(dp_cb_str[i]) - 1);
        dp_cb_vals[i].value.string = dp_cb_str[i];
    }
}

/* ---- save callback capture ---- */
static int  save_cb_count;
static char save_cb_last[512];

static void save_callback(const char *dp_state_json, void *user_data)
{
    (void)user_data;
    save_cb_count++;
    strncpy(save_cb_last, dp_state_json ? dp_state_json : "", sizeof(save_cb_last) - 1);
    save_cb_last[sizeof(save_cb_last) - 1] = '\0';
}

/* ---- schema-update callback capture ---- */
static int  schema_cb_count;
static char schema_cb_id[64];
static char schema_cb_schema[512];
static bool schema_cb_saw_committed_state;

static void schema_update_callback(const char *schema_id, const char *new_schema, void *user_data)
{
    schema_cb_count++;
    strncpy(schema_cb_id, schema_id ? schema_id : "", sizeof(schema_cb_id) - 1);
    strncpy(schema_cb_schema, new_schema ? new_schema : "", sizeof(schema_cb_schema) - 1);
    if (user_data) {
        iot_client_t *client = user_data;
        iot_dp_value_t value;
        schema_cb_saw_committed_state = local_lock_depth == 0 && client->schema == new_schema &&
            iot_dp_get(client, 7, &value) == OPRT_OK && value.type == IOT_DP_TYPE_STRING &&
            strcmp(value.value.string, "") == 0;
    }
}

/* ---- message callback capture (report round-trip) ---- */
static volatile int msg_cb_count;
static char msg_cb_data[2048];
static size_t msg_cb_len;

static void msg_callback(const char *topic, size_t topic_len, const uint8_t *data, size_t data_len)
{
    (void)topic; (void)topic_len;
    msg_cb_count++;
    size_t n = data_len < sizeof(msg_cb_data) - 1 ? data_len : sizeof(msg_cb_data) - 1;
    memcpy(msg_cb_data, data, n);
    msg_cb_data[n] = '\0';
    msg_cb_len = n;
}

/* ---- helpers ---- */

static char *load_file(const pal_t *pal, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *buf = pal->malloc(len + 1);
    if (buf) {
        if (fread(buf, 1, len, f) != (size_t)len) { pal->free(buf); fclose(f); return NULL; }
        buf[len] = '\0';
    }
    fclose(f);
    return buf;
}

static int wait_for_port(int port)
{
    for (int i = 0; i < 100; i++) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) return -1;
        struct sockaddr_in addr;
        memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons((uint16_t)port);
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        int ret = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
        close(fd);
        if (ret == 0) return 0;
        usleep(20000);
    }
    return -1;
}

/* Build a registry-backed client WITHOUT MQTT (for the network-free cases). */
static iot_client_t *make_client(const pal_t *pal, const char *schema)
{
    iot_client_t *client = (iot_client_t *)pal->malloc(sizeof(iot_client_t));
    if (!client) return NULL;
    memset(client, 0, sizeof(iot_client_t));
    client->pal = pal;
    strncpy(client->devid, TEST_DEVID, sizeof(client->devid) - 1);
    strncpy(client->secret_key, TEST_SECRET_KEY, sizeof(client->secret_key) - 1);
    strncpy(client->local_key, TEST_LOCAL_KEY, sizeof(client->local_key) - 1);
    if (schema) client->schema = pal_strdup(pal, schema);
    iot_dp_rebuild(client);
    return client;
}

static void destroy_client(iot_client_t *client)
{
    if (!client) return;
    const pal_t *pal = client->pal;
    iot_dp_deinit(client);
    if (client->schema) pal->free(client->schema);
    pal->free(client);
}

static int dispatch_json(iot_client_t *client, const char *json)
{
    return iot_dp_dispatch_downlink(client, "smart/device/in/x", 17,
                                    (const uint8_t *)json, strlen(json));
}

/* ============================================================================
 * Network-free tests
 * ============================================================================ */

/* [1] schema build: known DPs are writable/gettable; unknown id rejected. */
static int test_schema_rebuild_and_set(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, TEST_SCHEMA);
    int rc = -1;

    iot_dp_value_t v = { .type = IOT_DP_TYPE_BOOL, .value.boolean = true };
    if (iot_dp_set(c, 1, &v) != OPRT_OK)            { printf("  set(1) failed\n"); goto out; }
    iot_dp_value_t got;
    if (iot_dp_get(c, 1, &got) != OPRT_OK || !got.value.boolean) { printf("  get(1) mismatch\n"); goto out; }
    if (iot_dp_get(c, 2, &got) != OPRT_INVALID_RESULT) { printf("  get(2) should be no-value\n"); goto out; }
    if (iot_dp_set(c, 99, &v) != OPRT_DP_INVALID_ID) { printf("  set(99) should be INVALID_ID\n"); goto out; }
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

/* [2] downlink protocol-5 -> dp_callback + cache updated. */
static int test_downlink_dp_set(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, TEST_SCHEMA);
    int rc = -1;
    reset_dp_cb();
    iot_dp_set_callback(c, dp_callback, NULL);

    if (!dispatch_json(c, "{\"protocol\":5,\"t\":1,\"data\":{\"dps\":{"
                          "\"1\":false,\"2\":300,\"3\":\"warm\",\"5\":\"AAH/\"}}}")) {
        printf("  dispatch did not consume downlink (protocol 5)\n"); goto out;
    }
    if (dp_cb_count != 4) { printf("  expected 4 callbacks, got %d\n", dp_cb_count); goto out; }

    iot_dp_value_t got;
    if (iot_dp_get(c, 1, &got) != OPRT_OK || got.value.boolean != false) { printf("  dp1 wrong\n"); goto out; }
    if (iot_dp_get(c, 2, &got) != OPRT_OK || got.value.integer != 300)   { printf("  dp2 wrong\n"); goto out; }
    if (iot_dp_get(c, 3, &got) != OPRT_OK || got.value.enum_index != 1)  { printf("  dp3 wrong (%d)\n", got.value.enum_index); goto out; }

    reset_dp_cb();
    if (!dispatch_json(c, "{\"protocol\":5,\"data\":{\"dps\":{"
                          "\"2\":1001,\"1\":true,\"5\":\"!bad!\",\"4\":\"ready\"}}}") ||
        dp_cb_count != 2 || dp_cb_ids[0] != 1 || dp_cb_ids[1] != 4 ||
        iot_dp_get(c, 1, &got) != OPRT_OK || !got.value.boolean ||
        iot_dp_get(c, 2, &got) != OPRT_OK || got.value.integer != 300 ||
        iot_dp_get(c, 4, &got) != OPRT_OK || strcmp(got.value.string, "ready") ||
        iot_dp_get(c, 5, &got) != OPRT_OK || got.value.raw.len != 3 ||
        memcmp(got.value.raw.data, "\x00\x01\xff", 3) ||
        iot_dp_report_all_dirty(c) != OPRT_OK) {
        printf("  mixed downlink did not preserve per-DP application and clean writes\n"); goto out;
    }
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

/* [3] non-DP JSON is not consumed (passthrough). */
static int test_non_dp_passthrough(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, TEST_SCHEMA);
    int rc = -1;
    if (dispatch_json(c, "{\"type\":\"test\",\"payload\":\"hi\"}")) { printf("  no-protocol consumed\n"); goto out; }
    if (dispatch_json(c, "{\"protocol\":99,\"data\":{}}"))         { printf("  unknown protocol consumed\n"); goto out; }
    /* protocol 4 is the uplink report format; if echoed back it must NOT be consumed downlink */
    if (dispatch_json(c, "{\"protocol\":4,\"data\":{\"dps\":{\"1\":true}}}")) { printf("  uplink report consumed downlink\n"); goto out; }
    if (dispatch_json(c, "not json at all"))                        { printf("  non-json consumed\n"); goto out; }
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

static bool dp_operations_unavailable(iot_client_t *client, const char *snapshot)
{
    const iot_dp_value_t on = {.type = IOT_DP_TYPE_BOOL, .value.boolean = true};
    iot_dp_value_t got;
    char *dump = NULL;
    bool ok = !client->schema &&
              iot_dp_get(client, 1, &got) == OPRT_DP_INVALID_ID &&
              iot_dp_set(client, 1, &on) == OPRT_DP_INVALID_ID &&
              iot_dp_report(client, 1, &on) == OPRT_DP_INVALID_ID &&
              iot_dp_report_all(client) == OPRT_DP_INVALID_ID &&
              iot_dp_report_all_dirty(client) == OPRT_DP_INVALID_ID &&
              iot_dp_validate_json(client, snapshot) == OPRT_DP_INVALID_ID &&
              iot_dp_restore_json(client, snapshot) == OPRT_DP_INVALID_ID &&
              iot_dp_dump_json(client, &dump) == OPRT_DP_INVALID_ID && !dump &&
              !dispatch_json(client, "{\"protocol\":5,\"data\":{\"dps\":{\"1\":true}}}");
    if (dump) client->pal->free(dump);
    return ok;
}

/* [4] Local Activation accepts an omitted schema but rejects an invalid one. */
static int test_activation_schema_fallback(void)
{
    const char *bad[] = {
        NULL, "", "[]", "{}", "null", "[null]", "[{}]", "[{\"id\":1,\"type\":\"bool\"}] junk",
        "[{\"id\":1,\"type\":\"bool\"},{\"id\":2,\"type\":\"unknown\"}]",
        "[{\"id\":1,\"type\":\"bool\"},{\"id\":1,\"type\":\"value\"}]",
        "[{\"id\":0,\"type\":\"bool\"}]", "[{\"id\":256,\"type\":\"bool\"}]",
        "[{\"id\":1.5,\"type\":\"bool\"}]", "[{\"id\":1,\"id\":2,\"type\":\"bool\"}]",
        "[{\"id\":1,\"type\":\"bool\",\"mode\":\"bad\"}]",
        "[{\"id\":1,\"type\":\"value\",\"property\":{\"min\":2,\"max\":1}}]",
        "[{\"id\":1,\"type\":\"value\",\"min\":1}]",
        "[{\"id\":1,\"type\":\"value\",\"property\":{\"step\":0}}]",
        "[{\"id\":1,\"type\":\"string\",\"property\":{\"maxlen\":-1}}]",
        "[{\"id\":1,\"type\":\"bitmap\",\"property\":{\"maxlen\":0}}]",
        "[{\"id\":1,\"type\":\"bitmap\",\"property\":{\"maxlen\":33}}]",
        "[{\"id\":1,\"type\":\"obj\",\"property\":{\"type\":\"bitmap\",\"maxlen\":1.5}}]",
        "[{\"id\":1,\"type\":\"obj\",\"property\":{\"type\":\"bitmap\",\"range\":[\"a\"]}}]",
        "[{\"id\":1,\"type\":\"bitmap\",\"maxlen\":3}]",
        "[{\"id\":1,\"type\":\"enum\"}]",
        "[{\"id\":1,\"type\":\"enum\",\"property\":{\"range\":[\"a\",1]}}]",
        "[{\"id\":1,\"type\":\"enum\",\"property\":{\"range\":[\"a\",\"a\"]}}]",
    };
    iot_client_config_t local_cfg = {.devid = TEST_DEVID, .secret_key = TEST_SECRET_KEY,
                                     .local_key = TEST_LOCAL_KEY};
    /* Empty devid keeps the restart network-free. The on-boarding suite
     * verifies real credentials and MQTT with loopback servers. */
    const char snapshot[] = "{\"dps\":{\"1\":true}}";
    iot_client_config_t cfg = {.skip_version_report = true, .dp_state = snapshot,
                               .schema_id = "saved-id"};
    local_cfg.dp_state = snapshot;
    local_connect_attempts = 0;
    int result = -1;
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); ++i) {
        cfg.schema = local_cfg.schema = bad[i];
        iot_client_t *local = iot_client_init_local(&local_cfg);
        char capture[1024];
        test_log_capture_begin(capture, sizeof capture);
        iot_client_t *restart = iot_client_init(&cfg);
        test_log_capture_end();
        bool omitted = !bad[i] || !bad[i][0];
        bool local_ok = omitted ? local && !local->mqtt && dp_operations_unavailable(local, snapshot)
                                : !local;
        bool ok = local_ok && restart && !local_connect_attempts &&
                  !strcmp(restart->schema_id, "saved-id") && strstr(capture, "DP operations unavailable") &&
                  dp_operations_unavailable(restart, snapshot);
        iot_client_deinit(local);
        iot_client_deinit(restart);
        if (!ok) {
            printf("  unexpected schema fallback for case %zu\n", i);
            goto out;
        }
    }
    cfg.schema = TEST_SCHEMA;
    iot_client_t *client = iot_client_init(&cfg);
    iot_dp_value_t value;
    if (client && iot_dp_get(client, 1, &value) == OPRT_OK && value.value.boolean &&
        iot_dp_get(client, 2, &value) == OPRT_INVALID_RESULT && !local_connect_attempts) result = 0;
    iot_client_deinit(client);
out:
    local_connect_attempts = -1;
    return result;
}

static int test_schema_upgrade_enables_dps(void)
{
    iot_client_config_t cfg = {.schema = "{}", .schema_id = "saved-id", .skip_version_report = true};
    iot_client_t *client = iot_client_init(&cfg);
    if (!client) return -1;
    int result = -1;
    iot_dp_value_t value;
    char *candidate = pal_strdup(client->pal, TEST_SCHEMA);
    if (candidate && iot_dp_install_schema_upgrade(client, candidate) == OPRT_OK) {
        candidate = NULL;
        if (iot_dp_get(client, 1, &value) == OPRT_OK && !value.value.boolean &&
            dispatch_json(client, "{\"protocol\":5,\"data\":{\"dps\":{\"1\":true}}}") &&
            iot_dp_get(client, 1, &value) == OPRT_OK && value.value.boolean) result = 0;
    }
    if (candidate) client->pal->free(candidate);
    iot_client_deinit(client);
    return result;
}

/* [5] validation error codes. */
static int test_validation_errors(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, TEST_SCHEMA);
    int rc = -1;

    iot_dp_value_t wrong_type = { .type = IOT_DP_TYPE_STRING, .value.string = "x" };
    if (iot_dp_set(c, 1, &wrong_type) != OPRT_DP_TYPE_MISMATCH) { printf("  expected TYPE_MISMATCH\n"); goto out; }

    iot_dp_value_t oor = { .type = IOT_DP_TYPE_VALUE, .value.integer = 5000 };
    if (iot_dp_set(c, 2, &oor) != OPRT_DP_VALUE_OUT_OF_RANGE) { printf("  expected OUT_OF_RANGE\n"); goto out; }

    iot_dp_value_t toolong = { .type = IOT_DP_TYPE_STRING, .value.string = "this string is way too long" };
    if (iot_dp_set(c, 4, &toolong) != OPRT_DP_VALUE_OUT_OF_RANGE) { printf("  expected OUT_OF_RANGE (strlen)\n"); goto out; }

    iot_dp_value_t b = { .type = IOT_DP_TYPE_BOOL, .value.boolean = true };
    if (iot_dp_set(c, 99, &b) != OPRT_DP_INVALID_ID) { printf("  expected INVALID_ID\n"); goto out; }
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

/* [6] rebuild is idempotent (call twice; state still usable). */
static int test_rebuild_idempotent(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, TEST_SCHEMA);
    int rc = -1;
    iot_dp_rebuild(c);
    iot_dp_rebuild(c);
    iot_dp_value_t v = { .type = IOT_DP_TYPE_VALUE, .value.integer = 42 };
    if (iot_dp_set(c, 2, &v) != OPRT_OK) { printf("  set after double rebuild failed\n"); goto out; }
    iot_dp_value_t got;
    if (iot_dp_get(c, 2, &got) != OPRT_OK || got.value.integer != 42) { printf("  get mismatch\n"); goto out; }
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

/* [7] dump/restore round-trip; restored values are not dirty. */
static int test_dump_restore_roundtrip(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c1 = make_client(pal, TEST_SCHEMA);
    int rc = -1;
    char *dump = NULL;

    iot_dp_value_t b  = { .type = IOT_DP_TYPE_BOOL,   .value.boolean = true };
    iot_dp_value_t i  = { .type = IOT_DP_TYPE_VALUE,  .value.integer = 500 };
    iot_dp_value_t en = { .type = IOT_DP_TYPE_ENUM,   .value.enum_index = 2 };   /* cold */
    iot_dp_value_t s  = { .type = IOT_DP_TYPE_STRING, .value.string = "hello" };
    iot_dp_set(c1, 1, &b); iot_dp_set(c1, 2, &i); iot_dp_set(c1, 3, &en); iot_dp_set(c1, 4, &s);

    if (iot_dp_dump_json(c1, &dump) != OPRT_OK || !dump) { printf("  dump failed\n"); goto out; }
    printf("  dump: %s\n", dump);

    iot_client_t *c2 = make_client(pal, TEST_SCHEMA);
    if (iot_dp_restore_json(c2, dump) != OPRT_OK) { printf("  restore failed\n"); destroy_client(c2); goto out; }

    iot_dp_value_t g;
    int ok = 1;
    if (iot_dp_get(c2, 1, &g) != OPRT_OK || g.value.boolean != true) ok = 0;
    if (iot_dp_get(c2, 2, &g) != OPRT_OK || g.value.integer != 500)  ok = 0;
    if (iot_dp_get(c2, 3, &g) != OPRT_OK || g.value.enum_index != 2) ok = 0;
    if (iot_dp_get(c2, 4, &g) != OPRT_OK || strcmp(g.value.string, "hello") != 0) ok = 0;
    if (!ok) { printf("  restored values mismatch\n"); destroy_client(c2); goto out; }

    /* restore must not mark dirty -> report_all_dirty is a no-op OK (no MQTT needed) */
    if (iot_dp_report_all_dirty(c2) != OPRT_OK) { printf("  report_all_dirty after restore not OK\n"); destroy_client(c2); goto out; }

    destroy_client(c2);
    rc = 0;
out:
    if (dump) pal->free(dump);
    destroy_client(c1);
    return rc;
}

/* [8] save callback fires on set/downlink, not on restore. */
static int test_save_callback(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, TEST_SCHEMA);
    int rc = -1;
    save_cb_count = 0;
    save_cb_last[0] = '\0';
    iot_dp_set_save_callback(c, save_callback, NULL);

    iot_dp_value_t b = { .type = IOT_DP_TYPE_BOOL, .value.boolean = true };
    iot_dp_set(c, 1, &b);
    if (save_cb_count != 1) { printf("  save_cb not fired on set (%d)\n", save_cb_count); goto out; }
    if (!strstr(save_cb_last, "\"1\":true")) { printf("  snapshot missing dp1: %s\n", save_cb_last); goto out; }

    /* downlink (protocol 5) also fires save once for the batch */
    dispatch_json(c, "{\"protocol\":5,\"data\":{\"dps\":{\"2\":7,\"3\":\"warm\"}}}");
    if (save_cb_count != 2) { printf("  save_cb not fired once on downlink (%d)\n", save_cb_count); goto out; }

    /* restore must NOT fire save */
    int before = save_cb_count;
    iot_dp_restore_json(c, "{\"dps\":{\"1\":false}}");
    if (save_cb_count != before) { printf("  save_cb fired on restore\n"); goto out; }
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

/* [9] first-activation defaults: every DP seeded from schema, dirty, dumpable. */
static int test_init_defaults(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, TEST_SCHEMA);
    int rc = -1;
    char *dump = NULL;

    iot_dp_init_defaults(c);
    if (iot_dp_dump_json(c, &dump) != OPRT_OK || !dump) { printf("  dump failed\n"); goto out; }
    printf("  defaults: %s\n", dump);
    /* 1 bool->false, 2 value(min0)->0, 3 enum->white, 4 string->"" */
    if (!strstr(dump, "\"1\":false") || !strstr(dump, "\"2\":0") ||
        !strstr(dump, "\"3\":\"white\"") || !strstr(dump, "\"4\":\"\"")) {
        printf("  defaults content mismatch\n"); goto out;
    }
    /* raw DP 5 is seeded in-cache but must NOT be persisted (raw is never persisted) */
    if (strstr(dump, "\"5\":")) { printf("  raw DP must not appear in persisted dump\n"); goto out; }
    iot_dp_value_t v;
    if (iot_dp_get(c, 5, &v) != OPRT_OK) { printf("  raw DP not seeded\n"); goto out; }
    rc = 0;
out:
    if (dump) pal->free(dump);
    destroy_client(c);
    return rc;
}

/* [9b] raw DPs are never persisted: a raw + a non-raw DP are set via downlink, the
 * dump keeps only the non-raw one. */
static int test_raw_not_persisted(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, TEST_SCHEMA);
    int rc = -1;
    char *dump = NULL;

    if (!dispatch_json(c, "{\"protocol\":5,\"data\":{\"dps\":{\"1\":true,\"5\":\"AQIDBA==\"}}}")) {
        printf("  downlink not consumed\n"); goto out;
    }
    iot_dp_value_t g;
    if (iot_dp_get(c, 5, &g) != OPRT_OK || g.value.raw.len != 4) { printf("  raw not cached\n"); goto out; }

    if (iot_dp_dump_json(c, &dump) != OPRT_OK || !dump) { printf("  dump failed\n"); goto out; }
    printf("  dump: %s\n", dump);
    if (!strstr(dump, "\"1\":true")) { printf("  non-raw DP missing from dump\n"); goto out; }
    if (strstr(dump, "\"5\":"))      { printf("  raw DP leaked into persisted dump\n"); goto out; }
    rc = 0;
out:
    if (dump) pal->free(dump);
    destroy_client(c);
    return rc;
}

/* [9c] real Tuya schema form: top-level type "obj", leaf type under property.type;
 * min/max/range also live under property. */
static int test_schema_obj_format(void)
{
    const pal_t *pal = get_default_pal();
    const char *obj_schema =
        "[{\"mode\":\"rw\",\"property\":{\"type\":\"bool\"},\"id\":1,\"type\":\"obj\"},"
        "{\"mode\":\"rw\",\"property\":{\"min\":0,\"max\":100,\"step\":1,\"type\":\"value\"},\"id\":3,\"type\":\"obj\"},"
        "{\"mode\":\"ro\",\"property\":{\"range\":[\"none\",\"charging\",\"charge_done\"],\"type\":\"enum\"},\"id\":4,\"type\":\"obj\"}]";
    iot_client_t *c = make_client(pal, obj_schema);
    int rc = -1;

    /* leaf type parsed from property.type -> bool DP is settable */
    iot_dp_value_t b = { .type = IOT_DP_TYPE_BOOL, .value.boolean = true };
    if (iot_dp_set(c, 1, &b) != OPRT_OK) { printf("  set bool(1) failed (obj not parsed?)\n"); goto out; }

    /* min/max parsed from property -> out-of-range rejected */
    iot_dp_value_t n = { .type = IOT_DP_TYPE_VALUE, .value.integer = 50 };
    if (iot_dp_set(c, 3, &n) != OPRT_OK) { printf("  set value(3) failed\n"); goto out; }
    iot_dp_value_t oor = { .type = IOT_DP_TYPE_VALUE, .value.integer = 200 };
    if (iot_dp_set(c, 3, &oor) != OPRT_DP_VALUE_OUT_OF_RANGE) { printf("  property min/max not parsed\n"); goto out; }

    /* enum range parsed from property.range; DP4 is ro so downlink can set it */
    if (!dispatch_json(c, "{\"protocol\":5,\"data\":{\"dps\":{\"4\":\"charging\"}}}")) { printf("  enum downlink not consumed\n"); goto out; }
    iot_dp_value_t g;
    if (iot_dp_get(c, 4, &g) != OPRT_OK || g.value.enum_index != 1) { printf("  enum range not parsed (%d)\n", g.value.enum_index); goto out; }
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

/* [9d] schema "mode" does not restrict device writes: the device may set/report
 * ro, wr, and rw DPs alike, and the cloud may set any DP via downlink. */
static int test_writability_modes(void)
{
    const pal_t *pal = get_default_pal();
    const char *sch =
        "[{\"id\":10,\"type\":\"value\",\"mode\":\"ro\",\"property\":{\"min\":0,\"max\":100}},"
        "{\"id\":11,\"type\":\"value\",\"mode\":\"wr\",\"property\":{\"min\":0,\"max\":100}},"
        "{\"id\":12,\"type\":\"value\",\"mode\":\"rw\",\"property\":{\"min\":0,\"max\":100}}]";
    iot_client_t *c = make_client(pal, sch);
    int rc = -1;
    iot_dp_value_t v = { .type = IOT_DP_TYPE_VALUE, .value.integer = 5 };

    if (iot_dp_set(c, 10, &v) != OPRT_OK) { printf("  ro must be device-writable\n"); goto out; }
    if (iot_dp_set(c, 11, &v) != OPRT_OK) { printf("  wr must be device-writable (mode is not enforced)\n"); goto out; }
    if (iot_dp_set(c, 12, &v) != OPRT_OK) { printf("  rw must be writable\n"); goto out; }

    /* the cloud may also set any DP via downlink */
    if (!dispatch_json(c, "{\"protocol\":5,\"data\":{\"dps\":{\"11\":42}}}")) { printf("  downlink not consumed\n"); goto out; }
    iot_dp_value_t g;
    if (iot_dp_get(c, 11, &g) != OPRT_OK || g.value.integer != 42) { printf("  downlink not applied\n"); goto out; }
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

/* [9e] validate-only: a persisted dp_state is vetted against the schema without
 * mutating the cache; the first non-conforming entry fails the whole document. */
static int test_validate_json(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, TEST_SCHEMA);
    int rc = -1;

    if (iot_dp_validate_json(c, "{\"dps\":{\"1\":true,\"2\":500,\"3\":\"warm\"}}") != OPRT_OK)
        { printf("  valid state rejected\n"); goto out; }
    if (iot_dp_validate_json(c, "{\"dps\":{\"99\":1}}") != OPRT_DP_INVALID_ID)
        { printf("  unknown id not caught\n"); goto out; }
    if (iot_dp_validate_json(c, "{\"dps\":{\"1\":5}}") != OPRT_DP_TYPE_MISMATCH)
        { printf("  type mismatch not caught\n"); goto out; }
    if (iot_dp_validate_json(c, "{\"dps\":{\"2\":99999}}") != OPRT_DP_VALUE_OUT_OF_RANGE)
        { printf("  out-of-range not caught\n"); goto out; }

    /* validation must not mutate the cache: DP1 still has no value */
    iot_dp_value_t g;
    if (iot_dp_get(c, 1, &g) != OPRT_INVALID_RESULT) { printf("  validate mutated the cache\n"); goto out; }
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

static int test_strict_snapshot_restore(void)
{
    static const struct { const char *json; int error; } cases[] = {
        {"{\"dps\":{\"01\":true}}", OPRT_DP_INVALID_ID},
        {"{\"dps\":{\"1x\":true}}", OPRT_DP_INVALID_ID},
        {"{\"dps\":{\"1\":true,\"1\":false}}", OPRT_INVALID_PARAMETER},
        {"{\"dps\":{\"1\":true}}junk", OPRT_DP_SCHEMA_PARSE_FAILED},
        {"{\"dps\":{\"1\":true,\"4\":\"new\",\"99\":1}}", OPRT_DP_INVALID_ID},
        {"{\"dps\":{\"1\":true,\"2\":false}}", OPRT_DP_TYPE_MISMATCH},
        {"{\"dps\":{\"1\":true,\"2\":1001}}", OPRT_DP_VALUE_OUT_OF_RANGE},
    };
    iot_client_t *c = make_client(&local_test_pal, TEST_SCHEMA);
    int rc = -1;
    iot_dp_value_t got;
    if (!c || iot_dp_restore_json(c, "{\"dps\":{\"1\":false,\"4\":\"old\"}}") != OPRT_OK) goto out;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        if (iot_dp_validate_json(c, cases[i].json) != cases[i].error ||
            iot_dp_restore_json(c, cases[i].json) != cases[i].error ||
            iot_dp_get(c, 1, &got) != OPRT_OK || got.value.boolean ||
            iot_dp_get(c, 4, &got) != OPRT_OK || strcmp(got.value.string, "old")) {
            printf("  unexpected snapshot result for case %zu\n", i);
            goto out;
        }
    }
    /* Fail each allocation through staging and the final string copy. */
    for (long i = 0; i < 64; ++i) {
        local_alloc_fail_after = i;
        int ret = iot_dp_restore_json(c, "{\"dps\":{\"1\":true,\"4\":\"new\"}}");
        local_alloc_fail_after = -1;
        bool applied = ret == OPRT_OK;
        if (iot_dp_get(c, 1, &got) != OPRT_OK || got.value.boolean != applied ||
            iot_dp_get(c, 4, &got) != OPRT_OK || strcmp(got.value.string, applied ? "new" : "old"))
            goto out;
        if (applied) {
            rc = i > 0 ? 0 : -1;
            break;
        }
    }
out:
    destroy_client(c);
    return rc;
}

static uint64_t unavailable_utc_ms(void)
{
    return 0;
}

/* No report is emitted when restored DPs are clean or no values are known;
 * repeated polling must not warn about the timestamp of a discarded report. */
static int test_empty_reports_do_not_warn_when_utc_unavailable(void)
{
    pal_t utc_less = *get_default_pal();
    utc_less.wal_clock_time = unavailable_utc_ms;
    iot_client_t *restored = make_client(&utc_less, TEST_SCHEMA);
    iot_client_t *empty[] = {
        make_client(&utc_less, TEST_SCHEMA),
        make_client(&utc_less, "[]"),
        make_client(&utc_less, NULL),
    };
    int rc = -1;
    char capture[4096];

    if (!restored) goto out;
    for (size_t i = 0; i < sizeof empty / sizeof empty[0]; i++) {
        if (!empty[i]) goto out;
    }
    if (iot_dp_restore_json(restored, "{\"dps\":{\"1\":true}}") != OPRT_OK) {
        printf("  restore failed\n");
        goto out;
    }

    test_log_capture_begin(capture, sizeof capture);
    int reports_ok = 1;
    for (int repeat = 0; repeat < 3; repeat++) {
        if (iot_dp_report_all_dirty(restored) != OPRT_OK) reports_ok = 0;
        for (size_t i = 0; i < sizeof empty / sizeof empty[0]; i++) {
            int expected = i == 0 ? OPRT_OK : OPRT_DP_INVALID_ID;
            if (iot_dp_report_all_dirty(empty[i]) != expected) reports_ok = 0;
            if (iot_dp_report_all(empty[i]) != expected) reports_ok = 0;
        }
    }
    test_log_capture_end();
    if (!reports_ok) {
        printf("  empty report should be a network-free no-op\n");
        goto out;
    }
    if (strstr(capture, "UTC unavailable")) {
        printf("  empty report logged a UTC warning\n");
        goto out;
    }
    rc = 0;
out:
    destroy_client(restored);
    for (size_t i = 0; i < sizeof empty / sizeof empty[0]; i++) {
        destroy_client(empty[i]);
    }
    return rc;
}

static int test_local_activation_and_restore(void)
{
    const char schema[] = "[{\"id\":1,\"type\":\"bool\",\"mode\":\"ro\"},"
                          "{\"id\":2,\"type\":\"value\",\"mode\":\"rw\"}]";
    iot_client_config_t cfg = {
        .devid = TEST_DEVID, .secret_key = TEST_SECRET_KEY, .local_key = TEST_LOCAL_KEY,
        .schema = schema, .dp_state = "{\"dps\":{\"1\":true}}",
    };
    local_connect_attempts = 0;
    iot_client_t *client = iot_client_init_local(&cfg);
    iot_client_t *invalid_snapshot = NULL;
    iot_client_t *invalid_schema = NULL;
    int rc = -1;
    if (!client) goto out;

    iot_dp_value_t state;
    iot_dp_type_t type;
    bool read_only;
    if (strcmp(client->devid, cfg.devid) || strcmp(client->local_key, cfg.local_key) ||
        strcmp(client->secret_key, cfg.secret_key) || client->mqtt ||
        iot_dp_get(client, 1, &state) != OPRT_OK || !state.value.boolean ||
        iot_dp_get(client, 2, &state) != OPRT_OK || state.value.integer != 0 ||
        iot_dp_get_schema_info(client, 1, &type, &read_only) != OPRT_OK ||
        type != IOT_DP_TYPE_BOOL || !read_only ||
        iot_dp_get_schema_info(client, 2, &type, &read_only) != OPRT_OK ||
        type != IOT_DP_TYPE_VALUE || read_only) goto out;

    const iot_dp_write_t local = {.dp_id = 2, .value = {.type = IOT_DP_TYPE_VALUE, .value.integer = 18}};
    const char cloud[] = "{\"protocol\":5,\"data\":{\"dps\":{\"2\":19}}}";
    if (iot_dp_apply_local_batch(client, &local, 1) != OPRT_OK ||
        iot_dp_get(client, 2, &state) != OPRT_OK || state.value.integer != 18 ||
        !iot_dp_dispatch_downlink(client, NULL, 0, (const uint8_t *)cloud, sizeof(cloud) - 1) ||
        iot_dp_get(client, 2, &state) != OPRT_OK || state.value.integer != 19) goto out;

    const char *const invalid_states[] = {
        "{\"dps\":{\"1\":true,\"2\":\"invalid\"}}",
        "{\"dps\":{\"01\":true}}",
        "{\"dps\":{\"1\":true,\"1\":false}}",
    };
    for (size_t i = 0; i < sizeof(invalid_states) / sizeof(invalid_states[0]); i++) {
        cfg.dp_state = invalid_states[i];
        invalid_snapshot = iot_client_init_local(&cfg);
        if (invalid_snapshot) goto out;
        iot_client_config_t restart = {.schema = schema, .dp_state = cfg.dp_state,
                                       .skip_version_report = true};
        invalid_snapshot = iot_client_init(&restart);
        if (invalid_snapshot) goto out;
    }
    cfg.schema = "[]";
    cfg.dp_state = NULL;
    invalid_schema = iot_client_init_local(&cfg);
    if (!invalid_schema && local_connect_attempts == 0) rc = 0;

out:
    iot_client_deinit(client);
    iot_client_deinit(invalid_snapshot);
    iot_client_deinit(invalid_schema);
    local_connect_attempts = -1;
    return rc;
}

/* A local DP set updates the shared cache without needing an MQTT connection. */
static int test_local_dps_apply(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, TEST_SCHEMA);
    int rc = -1;
    if (!c) return -1;
    reset_dp_cb();
    save_cb_count = 0;
    iot_dp_set_callback(c, dp_callback, NULL);
    iot_dp_set_save_callback(c, save_callback, NULL);
    const iot_dp_write_t request[] = {
        {.dp_id = 1, .value = {.type = IOT_DP_TYPE_BOOL, .value.boolean = true}},
        {.dp_id = 2, .value = {.type = IOT_DP_TYPE_VALUE, .value.integer = 250}},
        {.dp_id = 3, .value = {.type = IOT_DP_TYPE_ENUM, .value.enum_index = 2}},
    };
    if (iot_dp_apply_local_batch(c, request, sizeof(request) / sizeof(request[0])) != OPRT_OK ||
        dp_cb_count != 3 || save_cb_count != 1 ||
        dp_cb_ids[0] != 1 || dp_cb_ids[1] != 2 || dp_cb_ids[2] != 3 ||
        !dp_cb_vals[0].value.boolean || dp_cb_vals[1].value.integer != 250 ||
        dp_cb_vals[2].value.enum_index != 2 ||
        !strstr(save_cb_last, "\"2\":250") || !strstr(save_cb_last, "\"3\":\"cold\"")) {
        printf("  local batch or notifications failed\n"); goto out;
    }
    /* An explicit report now attempts MQTT: local changes remained dirty. */
    if (iot_dp_report_all_dirty(c) == OPRT_OK) {
        printf("  local batch was not marked dirty\n"); goto out;
    }
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

static int test_local_dps_reject_atomically(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, TEST_SCHEMA);
    int rc = -1;
    if (!c) return -1;
    iot_dp_restore_json(c, "{\"dps\":{\"1\":false,\"2\":100,\"4\":\"old\"}}");
    reset_dp_cb();
    save_cb_count = 0;
    iot_dp_set_callback(c, dp_callback, NULL);
    iot_dp_set_save_callback(c, save_callback, NULL);
    const struct { iot_dp_write_t write; int error; } cases[] = {
        {{.dp_id = 2, .value = {.type = IOT_DP_TYPE_VALUE, .value.integer = 1001}}, OPRT_DP_VALUE_OUT_OF_RANGE},
        {{.dp_id = 99, .value = {.type = IOT_DP_TYPE_BOOL}}, OPRT_DP_INVALID_ID},
        {{.dp_id = 2, .value = {.type = IOT_DP_TYPE_BOOL}}, OPRT_DP_TYPE_MISMATCH},
        {{.dp_id = 5, .value = {.type = IOT_DP_TYPE_RAW, .value.raw = {NULL, 1}}}, OPRT_DP_TYPE_MISMATCH},
        {{.dp_id = 4, .value = {.type = IOT_DP_TYPE_STRING, .value.string = "longer than sixteen bytes"}},
         OPRT_DP_VALUE_OUT_OF_RANGE},
        {{.dp_id = 3, .value = {.type = IOT_DP_TYPE_ENUM, .value.enum_index = -1}}, OPRT_DP_VALUE_OUT_OF_RANGE},
        {{.dp_id = 0, .value = {.type = IOT_DP_TYPE_BOOL}}, OPRT_DP_INVALID_ID},
        {{.dp_id = 1, .value = {.type = IOT_DP_TYPE_BOOL}}, OPRT_INVALID_PARAMETER},
    };
    iot_dp_write_t request[2] = {
        {.dp_id = 1, .value = {.type = IOT_DP_TYPE_BOOL, .value.boolean = true}},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        request[1] = cases[i].write;
        int rt = iot_dp_apply_local_batch(c, request, 2);
        if (rt != cases[i].error) {
            printf("  reject case %zu returned %d, expected %d\n", i, rt, cases[i].error); goto out;
        }
    }
    if (iot_dp_apply_local_batch(c, NULL, 1) != OPRT_INVALID_PARAMETER ||
        iot_dp_apply_local_batch(c, request, 0) != OPRT_INVALID_PARAMETER ||
        iot_dp_apply_local_batch(c, request, UINT8_MAX + 1u) != OPRT_INVALID_PARAMETER ||
        iot_dp_apply_local_batch(NULL, request, 1) != OPRT_INVALID_PARAMETER) {
        printf("  invalid batch arguments accepted\n"); goto out;
    }
    iot_dp_value_t got;
    if (iot_dp_get(c, 1, &got) != OPRT_OK || got.value.boolean ||
        iot_dp_get(c, 2, &got) != OPRT_OK || got.value.integer != 100 ||
        iot_dp_get(c, 4, &got) != OPRT_OK || strcmp(got.value.string, "old") != 0 ||
        dp_cb_count != 0 || save_cb_count != 0 || iot_dp_report_all_dirty(c) != OPRT_OK) {
        printf("  rejected batch changed state, dirty flags, or notifications\n"); goto out;
    }
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

static int test_local_dps_requires_schema(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, NULL);
    int rc = -1;
    if (!c) return -1;
    const iot_dp_write_t request = {.dp_id = 1, .value = {.type = IOT_DP_TYPE_BOOL, .value.boolean = true}};
    if (iot_dp_apply_local_batch(c, &request, 1) != OPRT_DP_INVALID_ID) goto out;
    iot_dp_deinit(c);
    if (iot_dp_apply_local_batch(c, &request, 1) != OPRT_UNINITIALIZED) goto out;
    rc = 0;
out:
    destroy_client(c);
    return rc;
}

typedef struct {
    iot_client_t *client;
    int callbacks;
    bool failed;
} local_callback_state_t;

static void local_ownership_save(const char *json, void *user)
{
    local_callback_state_t *state = user;
    if (local_lock_depth != 0) state->failed = true;
    save_callback(json, NULL);
}

static void local_ownership_callback(uint8_t id, const iot_dp_value_t *value, void *user)
{
    local_callback_state_t *state = user;
    if (local_lock_depth != 0) state->failed = true;
    ++state->callbacks;
    if (id == 4) {
        /* Replacing both live buffers must not invalidate this callback or the
         * raw callback that the original batch will invoke next. */
        iot_dp_value_t s = { .type = IOT_DP_TYPE_STRING, .value.string = "replacement" };
        const uint8_t bytes[] = {9};
        iot_dp_value_t r = { .type = IOT_DP_TYPE_RAW, .value.raw = {bytes, sizeof(bytes)} };
        if (save_cb_count != 1 || iot_dp_set(state->client, 4, &s) != OPRT_OK ||
            iot_dp_set(state->client, 5, &r) != OPRT_OK ||
            strcmp(value->value.string, "original") != 0) state->failed = true;
    } else if (id == 5) {
        const uint8_t expected[] = {0, 1, 255};
        if (value->value.raw.len != sizeof(expected) ||
            memcmp(value->value.raw.data, expected, sizeof(expected)) != 0) state->failed = true;
    } else state->failed = true;
}

static int test_local_dps_callback_ownership(void)
{
    iot_client_t *c = make_client(&local_test_pal, TEST_SCHEMA);
    if (!c) return -1;
    local_callback_state_t state = {.client = c};
    save_cb_count = 0;
    iot_dp_set_callback(c, local_ownership_callback, &state);
    iot_dp_set_save_callback(c, local_ownership_save, &state);
    const uint8_t bytes[] = {0, 1, 255};
    const iot_dp_write_t request[] = {
        {.dp_id = 4, .value = {.type = IOT_DP_TYPE_STRING, .value.string = "original"}},
        {.dp_id = 5, .value = {.type = IOT_DP_TYPE_RAW, .value.raw = {bytes, sizeof(bytes)}}},
    };
    int rt = iot_dp_apply_local_batch(c, request, sizeof(request) / sizeof(request[0]));
    iot_dp_value_t got;
    int ok = rt == OPRT_OK && state.callbacks == 2 && !state.failed && local_lock_depth == 0 &&
             iot_dp_get(c, 4, &got) == OPRT_OK && strcmp(got.value.string, "replacement") == 0 &&
             iot_dp_get(c, 5, &got) == OPRT_OK && got.value.raw.len == 1 && got.value.raw.data[0] == 9 &&
             !strstr(save_cb_last, "\"5\"");
    destroy_client(c);
    return ok ? 0 : -1;
}

/* Exhaust every allocation prefix through staging and snapshot preparation. */
static int test_local_dps_allocation_rollback(void)
{
    const uint8_t bytes[] = {0, 1, 255};
    const iot_dp_write_t request[] = {
        {.dp_id = 1, .value = {.type = IOT_DP_TYPE_BOOL, .value.boolean = true}},
        {.dp_id = 4, .value = {.type = IOT_DP_TYPE_STRING, .value.string = "original"}},
        {.dp_id = 5, .value = {.type = IOT_DP_TYPE_RAW, .value.raw = {bytes, sizeof(bytes)}}},
    };
    for (long fail_at = 0; fail_at < 128; ++fail_at) {
        iot_client_t *c = make_client(&local_test_pal, TEST_SCHEMA);
        if (!c) return -1;
        iot_dp_restore_json(c, "{\"dps\":{\"1\":false,\"4\":\"old\"}}");
        reset_dp_cb();
        save_cb_count = 0;
        iot_dp_set_callback(c, dp_callback, NULL);
        iot_dp_set_save_callback(c, save_callback, NULL);
        local_alloc_fail_after = fail_at;
        int rt = iot_dp_apply_local_batch(c, request, sizeof(request) / sizeof(request[0]));
        local_alloc_fail_after = -1;
        if (rt == OPRT_OK) {
            int ok = fail_at > 0 && dp_cb_count == 3 && save_cb_count == 1;
            destroy_client(c);
            return ok ? 0 : -1;
        }
        iot_dp_value_t got;
        int ok = rt == OPRT_MALLOC_FAILED &&
                 dp_cb_count == 0 && save_cb_count == 0 &&
                 iot_dp_get(c, 1, &got) == OPRT_OK && !got.value.boolean &&
                 iot_dp_get(c, 4, &got) == OPRT_OK && strcmp(got.value.string, "old") == 0 &&
                 iot_dp_get(c, 5, &got) == OPRT_INVALID_RESULT &&
                 iot_dp_report_all_dirty(c) == OPRT_OK && local_lock_depth == 0;
        destroy_client(c);
        if (!ok) { printf("  allocation rollback failed at prefix %ld (%d)\n", fail_at, rt); return -1; }
    }
    printf("  never reached a successful allocation prefix\n");
    return -1;
}

static int test_schema_upgrade_allocation_rollback(void)
{
    static const char current[] =
        "[{\"id\":1,\"type\":\"bool\"},"
        "{\"id\":2,\"type\":\"value\"},"
        "{\"id\":3,\"type\":\"enum\",\"property\":{\"range\":[\"white\",\"warm\",\"cold\"]}},"
        "{\"id\":4,\"type\":\"string\"},"
        "{\"id\":5,\"type\":\"raw\"},"
        "{\"id\":6,\"type\":\"string\"}]";
    static const char next[] =
        "[{\"id\":1,\"type\":\"bool\"},"
        "{\"id\":2,\"type\":\"value\",\"property\":{\"min\":10,\"max\":50}},"
        "{\"id\":3,\"type\":\"enum\",\"property\":{\"range\":[\"cold\",\"white\"]}},"
        "{\"id\":4,\"type\":\"string\"},"
        "{\"id\":5,\"type\":\"raw\"},"
        "{\"id\":6,\"type\":\"raw\"},"
        "{\"id\":7,\"type\":\"string\"}]";
    static const uint8_t raw[] = {0, 1, 0xff};
    unsigned locked_failures = 0;
    for (long fail_at = 0; fail_at < 256; ++fail_at) {
        iot_client_t *client = make_client(&local_test_pal, current);
        if (!client) return -1;
        char *candidate = pal_strdup(client->pal, next);
        if (!candidate) { destroy_client(client); return -1; }
        const char *original = client->schema;
        iot_dp_value_t bytes = {.type = IOT_DP_TYPE_RAW, .value.raw = {raw, sizeof(raw)}};
        iot_dp_restore_json(client, "{\"dps\":{\"1\":true,\"2\":99,\"3\":\"cold\",\"4\":\"retained\",\"6\":\"AAH/\"}}");
        iot_dp_set(client, 5, &bytes);
        reset_dp_cb();
        save_cb_count = schema_cb_count = 0;
        schema_cb_saw_committed_state = false;
        iot_dp_set_callback(client, dp_callback, NULL);
        iot_dp_set_save_callback(client, save_callback, NULL);
        iot_dp_set_schema_update_callback(client, schema_update_callback, client);

        local_failed_locked_allocs = 0;
        local_alloc_fail_after = fail_at;
        int rc = iot_dp_install_schema_upgrade(client, candidate);
        local_alloc_fail_after = -1;
        if (local_failed_locked_allocs) ++locked_failures;

        iot_dp_value_t value;
        bool applied = rc == OPRT_OK;
        bool ok = local_lock_depth == 0 && dp_cb_count == 0 && save_cb_count == 0 &&
            iot_dp_get(client, 1, &value) == OPRT_OK && value.value.boolean &&
            iot_dp_get(client, 2, &value) == OPRT_OK && value.value.integer == (applied ? 10 : 99) &&
            iot_dp_get(client, 3, &value) == OPRT_OK && value.value.enum_index == (applied ? 0 : 2) &&
            iot_dp_get(client, 4, &value) == OPRT_OK && strcmp(value.value.string, "retained") == 0 &&
            iot_dp_get(client, 5, &value) == OPRT_OK && value.value.raw.len == sizeof(raw) &&
            memcmp(value.value.raw.data, raw, sizeof(raw)) == 0 &&
            iot_dp_report_all_dirty(client) == OPRT_UNINITIALIZED;
        if (applied) {
            ok = ok && locked_failures >= 3 && schema_cb_count == 1 && schema_cb_saw_committed_state &&
                 iot_dp_get(client, 6, &value) == OPRT_OK && value.type == IOT_DP_TYPE_RAW &&
                 value.value.raw.len == 0;
        } else {
            client->pal->free(candidate);
            ok = ok && (rc == OPRT_DP_SCHEMA_PARSE_FAILED || rc == OPRT_MALLOC_FAILED) &&
                 client->schema == original && schema_cb_count == 0 &&
                 iot_dp_get(client, 6, &value) == OPRT_OK && value.type == IOT_DP_TYPE_STRING &&
                 strcmp(value.value.string, "AAH/") == 0 &&
                 iot_dp_get(client, 7, &value) == OPRT_DP_INVALID_ID;
        }
        destroy_client(client);
        if (!ok) { printf("  schema upgrade state mismatch at allocation prefix %ld (%d)\n", fail_at, rc); return -1; }
        if (applied) return 0;
    }
    printf("  allocation sweep never reached a successful schema upgrade\n");
    return -1;
}

static int test_bitmap_dp(void)
{
    static const char bitmap_schema[] =
        "[{\"id\":1,\"mode\":\"ro\",\"type\":\"obj\",\"property\":{\"type\":\"bitmap\",\"maxlen\":3,\"label\":[\"a\",\"b\",\"c\"]}},"
        "{\"id\":2,\"mode\":\"rw\",\"type\":\"obj\",\"property\":{\"type\":\"bitmap\",\"maxlen\":32}},"
        "{\"id\":3,\"type\":\"bitmap\"}]";
    const pal_t *pal = get_default_pal();
    iot_client_t *c = make_client(pal, bitmap_schema);
    iot_client_t *c2 = NULL;
    char *dump = NULL;
    char *upgrade = NULL;
    int rc = -1;
    if (!c) return -1;

    /* Schema info & defaults */
    iot_dp_type_t type;
    bool read_only;
    if (iot_dp_get_schema_info(c, 1, &type, &read_only) != OPRT_OK ||
        type != IOT_DP_TYPE_BITMAP || !read_only ||
        iot_dp_get_schema_info(c, 2, &type, &read_only) != OPRT_OK ||
        type != IOT_DP_TYPE_BITMAP || read_only ||
        iot_dp_get_schema_info(c, 3, &type, &read_only) != OPRT_OK ||
        type != IOT_DP_TYPE_BITMAP || read_only) {
        printf("  bitmap schema info mismatch\n"); goto out;
    }

    iot_dp_value_t got;
    if (iot_dp_init_defaults(c) != OPRT_OK ||
        iot_dp_get(c, 1, &got) != OPRT_OK || got.type != IOT_DP_TYPE_BITMAP || got.value.bitmap != 0 ||
        iot_dp_get(c, 2, &got) != OPRT_OK || got.type != IOT_DP_TYPE_BITMAP || got.value.bitmap != 0 ||
        iot_dp_get(c, 3, &got) != OPRT_OK || got.type != IOT_DP_TYPE_BITMAP || got.value.bitmap != 0) {
        printf("  bitmap defaults failed\n"); goto out;
    }

    /* Set / get & validation boundaries (including bit 31) */
    iot_dp_value_t v = {.type = IOT_DP_TYPE_BITMAP, .value.bitmap = 7u};
    iot_dp_value_t oor = {.type = IOT_DP_TYPE_BITMAP, .value.bitmap = 8u};
    iot_dp_value_t wrong = {.type = IOT_DP_TYPE_VALUE, .value.integer = 1};
    iot_dp_value_t high = {.type = IOT_DP_TYPE_BITMAP, .value.bitmap = UINT32_MAX};
    if (iot_dp_set(c, 1, &v) != OPRT_OK ||
        iot_dp_set(c, 1, &oor) != OPRT_DP_VALUE_OUT_OF_RANGE ||
        iot_dp_set(c, 1, &high) != OPRT_DP_VALUE_OUT_OF_RANGE ||
        iot_dp_set(c, 1, &wrong) != OPRT_DP_TYPE_MISMATCH ||
        iot_dp_set(c, 2, &high) != OPRT_OK ||
        iot_dp_set(c, 3, &high) != OPRT_OK ||
        iot_dp_get(c, 1, &got) != OPRT_OK || got.value.bitmap != 7u ||
        iot_dp_get(c, 2, &got) != OPRT_OK || got.value.bitmap != UINT32_MAX ||
        iot_dp_get(c, 3, &got) != OPRT_OK || got.value.bitmap != UINT32_MAX) {
        printf("  bitmap set/validate failed\n"); goto out;
    }

    /* Local batch atomic commit and rollback */
    reset_dp_cb();
    save_cb_count = 0;
    iot_dp_set_callback(c, dp_callback, NULL);
    iot_dp_set_save_callback(c, save_callback, NULL);
    const iot_dp_write_t ok_batch[] = {
        {.dp_id = 1, .value = {.type = IOT_DP_TYPE_BITMAP, .value.bitmap = 5u}},
        {.dp_id = 2, .value = {.type = IOT_DP_TYPE_BITMAP, .value.bitmap = 0x80000005u}},
    };
    const iot_dp_write_t bad_batch[] = {
        {.dp_id = 2, .value = {.type = IOT_DP_TYPE_BITMAP, .value.bitmap = 1u}},
        {.dp_id = 1, .value = {.type = IOT_DP_TYPE_BITMAP, .value.bitmap = 8u}},
    };
    if (iot_dp_apply_local_batch(c, ok_batch, 2) != OPRT_OK ||
        dp_cb_count != 2 || dp_cb_vals[0].value.bitmap != 5u ||
        dp_cb_vals[1].value.bitmap != 0x80000005u || save_cb_count != 1 ||
        !strstr(save_cb_last, "\"2\":2147483653") ||
        iot_dp_apply_local_batch(c, bad_batch, 2) != OPRT_DP_VALUE_OUT_OF_RANGE ||
        iot_dp_get(c, 2, &got) != OPRT_OK || got.value.bitmap != 0x80000005u) {
        printf("  bitmap local batch failed\n"); goto out;
    }

    /* Downlink protocol-5 valid & invalid JSON numbers */
    reset_dp_cb();
    if (!dispatch_json(c, "{\"protocol\":5,\"data\":{\"dps\":{"
                          "\"1\":6,\"2\":2147483648,\"3\":4294967295}}}") ||
        dp_cb_count != 3 ||
        iot_dp_get(c, 1, &got) != OPRT_OK || got.value.bitmap != 6u ||
        iot_dp_get(c, 2, &got) != OPRT_OK || got.value.bitmap != 0x80000000u ||
        iot_dp_get(c, 3, &got) != OPRT_OK || got.value.bitmap != 0xFFFFFFFFu) {
        printf("  bitmap valid downlink failed\n"); goto out;
    }
    reset_dp_cb();
    if (!dispatch_json(c, "{\"protocol\":5,\"data\":{\"dps\":{"
                          "\"1\":8,\"2\":-1,\"3\":4294967296}}}") ||
        !dispatch_json(c, "{\"protocol\":5,\"data\":{\"dps\":{"
                          "\"1\":1.5,\"2\":\"5\",\"3\":true}}}") ||
        dp_cb_count != 0 ||
        iot_dp_get(c, 1, &got) != OPRT_OK || got.value.bitmap != 6u ||
        iot_dp_get(c, 2, &got) != OPRT_OK || got.value.bitmap != 0x80000000u ||
        iot_dp_get(c, 3, &got) != OPRT_OK || got.value.bitmap != 0xFFFFFFFFu) {
        printf("  bitmap invalid downlink was not rejected\n"); goto out;
    }

    /* Persistence dump, validate, and restore */
    if (iot_dp_dump_json(c, &dump) != OPRT_OK || !dump ||
        !strstr(dump, "\"1\":6") || !strstr(dump, "\"2\":2147483648") ||
        !strstr(dump, "\"3\":4294967295")) {
        printf("  bitmap dump mismatch: %s\n", dump ? dump : "(null)"); goto out;
    }
    c2 = make_client(pal, bitmap_schema);
    if (!c2) goto out;
    if (iot_dp_validate_json(c2, dump) != OPRT_OK ||
        iot_dp_validate_json(c2, "{\"dps\":{\"1\":8}}") != OPRT_DP_VALUE_OUT_OF_RANGE ||
        iot_dp_validate_json(c2, "{\"dps\":{\"2\":-1}}") != OPRT_DP_VALUE_OUT_OF_RANGE ||
        iot_dp_validate_json(c2, "{\"dps\":{\"2\":4294967296}}") != OPRT_DP_VALUE_OUT_OF_RANGE ||
        iot_dp_validate_json(c2, "{\"dps\":{\"2\":1.5}}") != OPRT_DP_TYPE_MISMATCH ||
        iot_dp_validate_json(c2, "{\"dps\":{\"2\":\"5\"}}") != OPRT_DP_TYPE_MISMATCH ||
        iot_dp_get(c2, 1, &got) != OPRT_INVALID_RESULT ||
        iot_dp_restore_json(c2, dump) != OPRT_OK ||
        iot_dp_get(c2, 1, &got) != OPRT_OK || got.value.bitmap != 6u ||
        iot_dp_get(c2, 2, &got) != OPRT_OK || got.value.bitmap != 0x80000000u ||
        iot_dp_get(c2, 3, &got) != OPRT_OK || got.value.bitmap != 0xFFFFFFFFu ||
        iot_dp_report_all_dirty(c2) != OPRT_OK) {
        printf("  bitmap validate/restore failed\n"); goto out;
    }

    /* Schema upgrade: compatible value kept, shrunk maxlen resets to 0, new DP seeded */
    upgrade = pal_strdup(pal,
        "[{\"id\":1,\"mode\":\"ro\",\"type\":\"obj\",\"property\":{\"type\":\"bitmap\",\"maxlen\":2}},"
        "{\"id\":2,\"mode\":\"rw\",\"type\":\"obj\",\"property\":{\"type\":\"bitmap\",\"maxlen\":32}},"
        "{\"id\":4,\"mode\":\"ro\",\"type\":\"obj\",\"property\":{\"type\":\"bitmap\",\"maxlen\":8}}]");
    if (!upgrade || iot_dp_install_schema_upgrade(c2, upgrade) != OPRT_OK) {
        printf("  bitmap schema upgrade failed\n"); goto out;
    }
    upgrade = NULL;
    if (iot_dp_get(c2, 1, &got) != OPRT_OK || got.value.bitmap != 0u ||
        iot_dp_get(c2, 2, &got) != OPRT_OK || got.value.bitmap != 0x80000000u ||
        iot_dp_get(c2, 3, &got) != OPRT_DP_INVALID_ID ||
        iot_dp_get(c2, 4, &got) != OPRT_OK || got.value.bitmap != 0u ||
        iot_dp_report_all_dirty(c2) != OPRT_UNINITIALIZED) {
        printf("  bitmap schema upgrade state mismatch\n"); goto out;
    }
    rc = 0;
out:
    if (upgrade) pal->free(upgrade);
    if (dump) pal->free(dump);
    destroy_client(c2);
    destroy_client(c);
    return rc;
}

/* ============================================================================
 * Mock-backed tests
 * ============================================================================ */

/* [10] report round-trip via message_mock (publish -> echo -> dispatch -> message_cb). */
static int test_report_roundtrip(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *client = (iot_client_t *)pal->malloc(sizeof(iot_client_t));
    if (!client) return -1;
    memset(client, 0, sizeof(iot_client_t));
    client->pal = pal;
    strncpy(client->devid, TEST_DEVID, sizeof(client->devid) - 1);
    strncpy(client->secret_key, TEST_SECRET_KEY, sizeof(client->secret_key) - 1);
    strncpy(client->local_key, TEST_LOCAL_KEY, sizeof(client->local_key) - 1);
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", MSG_MOCK_URL);
    client->cacert = g_cacert;
    client->message_callback = msg_callback;
    client->schema = pal_strdup(pal, TEST_SCHEMA);
    iot_dp_rebuild(client);

    int rc = -1;
    if (iot_client_message_connect(client) != OPRT_OK) { printf("  connect failed\n"); goto out; }

    /* drain the mock's initial raw message */
    msg_cb_count = 0;
    for (int i = 0; i < 20 && msg_cb_count == 0; i++) iot_client_message_process(client, 50);
    msg_cb_count = 0;
    msg_cb_data[0] = '\0';

    iot_dp_value_t v = { .type = IOT_DP_TYPE_BOOL, .value.boolean = true };
    if (iot_dp_report(client, 1, &v) != OPRT_OK) { printf("  iot_dp_report failed\n"); goto out; }

    for (int i = 0; i < 40 && msg_cb_count == 0; i++) iot_client_message_process(client, 50);
    if (msg_cb_count == 0) { printf("  no echo received\n"); goto out; }
    printf("  echoed report: %s\n", msg_cb_data);
    if (!strstr(msg_cb_data, "\"protocol\":4") || !strstr(msg_cb_data, "\"1\":true")) {
        printf("  report payload mismatch\n"); goto out;
    }
    v.value.boolean = false;
    if (iot_dp_report(client, 1, &v) != OPRT_OK) goto out;
    iot_client_disconnect(client);
    if (iot_dp_report_all_dirty(client) != OPRT_UNINITIALIZED) {
        printf("  closing the connection lost a queued DP report\n"); goto out;
    }
    rc = 0;
out:
    iot_client_message_disconnect(client);
    iot_dp_deinit(client);
    if (client->schema) pal->free(client->schema);
    client->mqtt_url[0] = '\0';
    client->cacert = NULL;
    pal->free(client);
    return rc;
}

/* [10b] report with PAL UTC unavailable: still publishes (echoed back with
 * t=0), and the warning explains why. */
static int test_report_warns_when_utc_unavailable(void)
{
    const pal_t *pal = get_default_pal();
    pal_t utc_less = *pal;
    utc_less.wal_clock_time = unavailable_utc_ms;
    iot_client_t *client = (iot_client_t *)pal->malloc(sizeof(iot_client_t));
    if (!client) return -1;
    memset(client, 0, sizeof(iot_client_t));
    client->pal = &utc_less;
    strncpy(client->devid, TEST_DEVID, sizeof(client->devid) - 1);
    strncpy(client->secret_key, TEST_SECRET_KEY, sizeof(client->secret_key) - 1);
    strncpy(client->local_key, TEST_LOCAL_KEY, sizeof(client->local_key) - 1);
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", MSG_MOCK_URL);
    client->cacert = g_cacert;
    client->message_callback = msg_callback;
    client->schema = pal_strdup(pal, TEST_SCHEMA);
    iot_dp_rebuild(client);

    int rc = -1;
    char capture[2048];
    if (iot_client_message_connect(client) != OPRT_OK) { printf("  connect failed\n"); goto out; }

    /* drain the mock's initial raw message */
    msg_cb_count = 0;
    for (int i = 0; i < 20 && msg_cb_count == 0; i++) iot_client_message_process(client, 50);
    msg_cb_count = 0;
    msg_cb_data[0] = '\0';

    iot_dp_value_t v = { .type = IOT_DP_TYPE_BOOL, .value.boolean = true };
    test_log_capture_begin(capture, sizeof capture);
    if (iot_dp_report(client, 1, &v) != OPRT_OK) { test_log_capture_end(); printf("  iot_dp_report failed\n"); goto out; }

    for (int i = 0; i < 40 && msg_cb_count == 0; i++) iot_client_message_process(client, 50);
    test_log_capture_end();
    if (msg_cb_count == 0) { printf("  no echo received\n"); goto out; }
    printf("  echoed report: %s\n", msg_cb_data);
    if (!strstr(msg_cb_data, "\"t\":0") || strstr(capture, "UTC unavailable") == NULL) {
        printf("  t=0 report missing from payload or warning missing from log\n");
        goto out;
    }
    rc = 0;
out:
    iot_client_message_disconnect(client);
    iot_dp_deinit(client);
    if (client->schema) pal->free(client->schema);
    client->mqtt_url[0] = '\0';
    client->cacert = NULL;
    pal->free(client);
    return rc;
}

static int connect_report_mock(iot_client_t *client)
{
    if (iot_client_connect(client) != OPRT_OK) return -1;

    /* Drain the mock's welcome message before counting report echoes. */
    msg_cb_count = 0;
    for (int i = 0; i < 20 && msg_cb_count == 0; i++) {
        if (iot_client_process(client, 0) != OPRT_OK) return -1;
    }
    if (msg_cb_count == 0) return -1;
    msg_cb_count = 0;
    msg_cb_data[0] = '\0';
    return 0;
}

/* [10a] bitmap report round-trip via message_mock (unsigned 32-bit value > INT32_MAX). */
static int test_bitmap_report_roundtrip(void)
{
    static const char schema[] =
        "[{\"id\":6,\"mode\":\"ro\",\"type\":\"obj\",\"property\":{\"type\":\"bitmap\",\"maxlen\":32}}]";
    const pal_t *pal = get_default_pal();
    iot_client_t *client = make_client(pal, schema);
    if (!client) return -1;
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", MSG_MOCK_URL);
    client->cacert = g_cacert;
    client->message_callback = msg_callback;

    int rc = -1;
    if (connect_report_mock(client) != 0) { printf("  connect failed\n"); goto out; }

    iot_dp_value_t v = { .type = IOT_DP_TYPE_BITMAP, .value.bitmap = 0x80000005u };
    if (iot_dp_report(client, 6, &v) != OPRT_OK) { printf("  iot_dp_report(bitmap) failed\n"); goto out; }
    for (int i = 0; i < 40 && msg_cb_count == 0; i++) iot_client_message_process(client, 50);
    if (msg_cb_count == 0) { printf("  no echo received\n"); goto out; }
    printf("  echoed bitmap report: %s\n", msg_cb_data);
    if (!strstr(msg_cb_data, "\"protocol\":4") || !strstr(msg_cb_data, "\"6\":2147483653")) {
        printf("  bitmap report payload mismatch\n"); goto out;
    }
    rc = 0;
out:
    iot_client_deinit(client);
    return rc;
}

static iot_client_t *make_connected_report_client(void)
{
    iot_client_t *client = make_client(get_default_pal(), TEST_SCHEMA);
    if (!client) return NULL;
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", MSG_MOCK_URL);
    client->cacert = g_cacert;
    client->message_callback = msg_callback;
    if (connect_report_mock(client) != 0) {
        iot_client_deinit(client);
        return NULL;
    }
    return client;
}

/* PAL whose transport writes can be armed to fail, to force an MQTT_Publish
 * transmission failure on the processing thread. */
static bool dp_fail_publish_send;

static int dp_fail_send_when_armed(void *handle, const uint8_t *data, size_t len,
                                   uint32_t timeout_ms)
{
    if (dp_fail_publish_send) return PAL_ERR_NET;
    return get_default_pal()->tcp_send(handle, data, len, timeout_ms);
}

/* [10e] transmission failure restores the DP dirty bit. This is the restore
 * arm [10c]/[10d] cannot reach: a report whose MQTT_Publish fails has already
 * left the queue, so only the send-failure branch in mqtt_send_queued_publishes
 * (sent=false -> dp_report_sent) can bring its dirty bit back. With that
 * wiring broken the report is lost silently and this test fails. */
static int test_report_send_failure_restores_dirty(void)
{
    pal_t pal = *get_default_pal();
    pal.tcp_send = dp_fail_send_when_armed;
    iot_client_t *client = make_client(&pal, TEST_SCHEMA);
    if (!client) return -1;
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", MSG_MOCK_URL);
    client->cacert = g_cacert;
    client->message_callback = msg_callback;

    int rc = -1;
    if (connect_report_mock(client) != 0) { printf("  connect failed\n"); goto out; }

    iot_dp_value_t v = { .type = IOT_DP_TYPE_VALUE, .value.integer = 11 };
    if (iot_dp_report(client, 2, &v) != OPRT_OK) { printf("  iot_dp_report failed\n"); goto out; }

    /* The write fails on the processing thread; the report never leaves. */
    dp_fail_publish_send = true;
    int process_rc = iot_client_process(client, 0);
    dp_fail_publish_send = false;
    if (process_rc != OPRT_COMMUNICATION_ERROR) {
        printf("  expected the failed transmission to error the process loop\n");
        goto out;
    }

    /* The loop closed the link; reconnect and require the report back. */
    if (connect_report_mock(client) != 0) { printf("  reconnect failed\n"); goto out; }
    if (iot_dp_report_all_dirty(client) != OPRT_OK) { printf("  report_all_dirty failed\n"); goto out; }
    for (int i = 0; i < 40 && msg_cb_count == 0; i++) iot_client_message_process(client, 50);
    if (msg_cb_count == 0) {
        printf("  dirty bit was not restored after the failed transmission\n");
        goto out;
    }
    if (!strstr(msg_cb_data, "\"2\":11")) {
        printf("  unexpected re-report payload: %s\n", msg_cb_data);
        goto out;
    }

    rc = 0;
out:
    dp_fail_publish_send = false;
    iot_client_deinit(client);
    return rc;
}

/* [10c] enqueue failure restores the DP dirty bit: a report refused with
 * OPRT_MQTT_QUEUE_FULL never left the device, so it must resurface via
 * iot_dp_report_all_dirty() once the queue drains. */
static int test_report_queue_full_restores_dirty(void)
{
    iot_client_t *client = make_connected_report_client();
    if (!client) return -1;

    int rc = -1;

    /* Fill the publish queue (capacity 4) without processing it... */
    iot_dp_value_t v1 = { .type = IOT_DP_TYPE_BOOL,   .value.boolean = true };
    iot_dp_value_t v2 = { .type = IOT_DP_TYPE_VALUE,  .value.integer = 5 };
    iot_dp_value_t v3 = { .type = IOT_DP_TYPE_ENUM,   .value.enum_index = 1 };
    iot_dp_value_t v4 = { .type = IOT_DP_TYPE_STRING, .value.string = "full" };
    if (iot_dp_report(client, 1, &v1) != OPRT_OK) { printf("  report 1 failed\n"); goto out; }
    if (iot_dp_report(client, 2, &v2) != OPRT_OK) { printf("  report 2 failed\n"); goto out; }
    if (iot_dp_report(client, 3, &v3) != OPRT_OK) { printf("  report 3 failed\n"); goto out; }
    if (iot_dp_report(client, 4, &v4) != OPRT_OK) { printf("  report 4 failed\n"); goto out; }

    /* ...so the fifth enqueue is refused and DP 2 must come back dirty. */
    iot_dp_value_t v2b = { .type = IOT_DP_TYPE_VALUE, .value.integer = 7 };
    if (iot_dp_report(client, 2, &v2b) != OPRT_MQTT_QUEUE_FULL) {
        printf("  expected OPRT_MQTT_QUEUE_FULL from a full publish queue\n");
        goto out;
    }

    /* flush the four queued reports and wait for all echoes */
    for (int i = 0; i < 60 && msg_cb_count < 4; i++) iot_client_message_process(client, 50);
    if (msg_cb_count < 4) { printf("  mock did not echo the flushed reports\n"); goto out; }
    msg_cb_count = 0;
    msg_cb_data[0] = '\0';

    /* the refused report resurfaces only if its dirty bit was restored */
    if (iot_dp_report_all_dirty(client) != OPRT_OK) { printf("  report_all_dirty failed\n"); goto out; }
    for (int i = 0; i < 40 && msg_cb_count == 0; i++) iot_client_message_process(client, 50);
    if (msg_cb_count == 0) {
        printf("  dirty bit was not restored after OPRT_MQTT_QUEUE_FULL\n");
        goto out;
    }
    if (!strstr(msg_cb_data, "\"2\":7")) {
        printf("  unexpected re-report payload: %s\n", msg_cb_data);
        goto out;
    }

    rc = 0;
out:
    iot_client_deinit(client);
    return rc;
}

/* [10d] teardown discard restores the DP dirty bits: reports still queued at
 * disconnect are dropped with sent=false, so they must resurface on the next
 * connect via iot_dp_report_all_dirty(). */
static int test_report_disconnect_restores_dirty(void)
{
    iot_client_t *client = make_connected_report_client();
    if (!client) return -1;

    int rc = -1;

    /* two reports stay queued: never call process before disconnecting */
    iot_dp_value_t v1 = { .type = IOT_DP_TYPE_BOOL,  .value.boolean = true };
    iot_dp_value_t v2 = { .type = IOT_DP_TYPE_VALUE, .value.integer = 9 };
    if (iot_dp_report(client, 1, &v1) != OPRT_OK) { printf("  report 1 failed\n"); goto out; }
    if (iot_dp_report(client, 2, &v2) != OPRT_OK) { printf("  report 2 failed\n"); goto out; }

    iot_client_disconnect(client);
    if (connect_report_mock(client) != 0) { printf("  reconnect failed\n"); goto out; }

    if (iot_dp_report_all_dirty(client) != OPRT_OK) { printf("  report_all_dirty failed\n"); goto out; }
    for (int i = 0; i < 40 && msg_cb_count == 0; i++) iot_client_message_process(client, 50);
    if (msg_cb_count == 0) {
        printf("  dirty bits were not restored on disconnect discard\n");
        goto out;
    }
    if (!strstr(msg_cb_data, "\"1\":true") || !strstr(msg_cb_data, "\"2\":9")) {
        printf("  unexpected re-report payload: %s\n", msg_cb_data);
        goto out;
    }

    rc = 0;
out:
    iot_client_deinit(client);
    return rc;
}

/* [11a] schema upgrade via atop_mock: new schema -> rebuild + callback. */
static int test_schema_check_update(void)
{
    const pal_t *pal = get_default_pal();
    iot_client_t *client = (iot_client_t *)pal->malloc(sizeof(iot_client_t));
    if (!client) return -1;
    memset(client, 0, sizeof(iot_client_t));
    client->pal = pal;
    strncpy(client->devid, TEST_DEVID, sizeof(client->devid) - 1);
    strncpy(client->secret_key, TEST_SECRET_KEY, sizeof(client->secret_key) - 1);
    strncpy(client->local_key, TEST_LOCAL_KEY, sizeof(client->local_key) - 1);
    snprintf(client->mqtt_url, sizeof(client->mqtt_url), "%s", MSG_MOCK_URL);
    client->message_callback = msg_callback;
    strncpy(client->schema_id, "dp_test_schema", sizeof(client->schema_id) - 1);
    snprintf(client->https_url, sizeof(client->https_url), "%s", ATOP_MOCK_URL);
    client->cacert = g_cacert;
    /* Start with an OLD schema carrying live values, to prove the upgrade keeps them. */
    client->schema = pal_strdup(pal,
        "[{\"id\":1,\"type\":\"bool\",\"mode\":\"rw\"},"
        "{\"id\":2,\"type\":\"value\",\"mode\":\"rw\",\"property\":{\"min\":0,\"max\":1000}}]");
    iot_dp_rebuild(client);

    int rc = -1;
    schema_cb_count = 0;
    iot_dp_set_schema_update_callback(client, schema_update_callback, NULL);

    /* live values before the upgrade */
    iot_dp_value_t on = { .type = IOT_DP_TYPE_BOOL,  .value.boolean = true };
    iot_dp_set(client, 1, &on);  /* Dirty local write. */
    iot_dp_restore_json(client, "{\"dps\":{\"2\":42}}");  /* Clean persisted value. */

    /* mock's "update" schema = DP 1,2,3,7 (adds enum 3 and string 7) */
    if (iot_dp_schema_check_update(client) != OPRT_OK) { printf("  schema_check_update failed\n"); goto out; }
    if (schema_cb_count != 1) { printf("  schema_update_callback not fired (%d)\n", schema_cb_count); goto out; }
    if (!client->schema || !strstr(client->schema, "\"id\"")) { printf("  client->schema not updated\n"); goto out; }

    iot_dp_value_t g;
    /* existing DP values preserved across the upgrade */
    if (iot_dp_get(client, 1, &g) != OPRT_OK || g.value.boolean != true) { printf("  DP1 not preserved\n"); goto out; }
    if (iot_dp_get(client, 2, &g) != OPRT_OK || g.value.integer != 42)   { printf("  DP2 not preserved\n"); goto out; }
    /* newly-added DPs were defaulted (have a value) */
    if (iot_dp_get(client, 3, &g) != OPRT_OK) { printf("  new DP3 not defaulted\n"); goto out; }
    if (iot_dp_get(client, 7, &g) != OPRT_OK) { printf("  new DP7 not defaulted\n"); goto out; }
    if (iot_client_message_connect(client) != OPRT_OK) goto out;
    msg_cb_count = 0;
    for (int i = 0; i < 20 && msg_cb_count == 0; i++) iot_client_message_process(client, 50);
    msg_cb_count = 0;
    msg_cb_data[0] = '\0';
    if (iot_dp_report_all_dirty(client) != OPRT_OK) goto out;
    for (int i = 0; i < 40 && msg_cb_count == 0; i++) iot_client_message_process(client, 50);
    if (!msg_cb_count || !strstr(msg_cb_data, "\"1\":true") || strstr(msg_cb_data, "\"2\":") ||
        !strstr(msg_cb_data, "\"3\":\"white\"") || !strstr(msg_cb_data, "\"7\":\"\"")) {
        printf("  dirty report after schema upgrade did not preserve dirty/clean selection\n");
        goto out;
    }
    rc = 0;
out:
    iot_client_message_disconnect(client);
    iot_dp_deinit(client);
    if (client->schema) pal->free(client->schema);
    client->cacert = NULL;
    pal->free(client);
    return rc;
}

static int test_schema_check_update_rejects_unusable_schema(void)
{
    iot_client_t *client = make_client(get_default_pal(), TEST_SCHEMA);
    if (!client) return -1;
    snprintf(client->schema_id, sizeof(client->schema_id), "dp_invalid_upgrade");
    snprintf(client->https_url, sizeof(client->https_url), "%s", ATOP_MOCK_URL);
    client->cacert = g_cacert;
    int rc = -1;
    schema_cb_count = 0;
    iot_dp_set_schema_update_callback(client, schema_update_callback, NULL);
    iot_dp_value_t on = {.type = IOT_DP_TYPE_BOOL, .value.boolean = true};
    if (iot_dp_set(client, 1, &on) != OPRT_OK) goto done;

    iot_dp_value_t got;
    if (iot_dp_schema_check_update(client) != OPRT_DP_SCHEMA_PARSE_FAILED || schema_cb_count ||
        strcmp(client->schema, TEST_SCHEMA) != 0 ||
        iot_dp_get(client, 1, &got) != OPRT_OK || !got.value.boolean ||
        iot_dp_report_all_dirty(client) != OPRT_UNINITIALIZED) {
        printf("  expected an unusable cloud schema to leave values and dirty state intact\n");
        goto done;
    }
    rc = 0;
done:
    destroy_client(client);
    return rc;
}

/* [11b] no-update path: atop_schema_newest_get returns updated=false on []. */
static int test_schema_newest_no_update(void)
{
    const pal_t *pal = get_default_pal();
    schema_newest_request_t req = {
        .devid = TEST_DEVID,
        .key = TEST_SECRET_KEY,
        .schema_id = "dp_test_schema",
        .version = "NOUPDATE",
        .node_id = NULL,
        .host = ATOP_MOCK_HOST,
        .port = ATOP_MOCK_PORT,
        .cacert = g_cacert,
    };
    schema_newest_response_t resp = {0};
    int rc = -1;
    int rt = atop_schema_newest_get(pal, &req, &resp);
    if (rt != OPRT_OK) { printf("  atop_schema_newest_get failed: %d\n", rt); goto out; }
    if (resp.updated || resp.schema) { printf("  expected no update\n"); goto out; }
    rc = 0;
out:
    atop_schema_newest_response_free(pal, &resp);
    return rc;
}

/* ---- mock lifecycle ---- */

static int start_msg_mock(void)
{
    msg_mock_pid = fork();
    if (msg_mock_pid == 0) {
        execlp(PYTHON3_EXEC, PYTHON3_EXEC, MESSAGE_MOCK_PATH, NULL);
        perror("execlp message mock");
        _exit(1);
    }
    if (msg_mock_pid < 0) return -1;
    return wait_for_port(MSG_MOCK_PORT);
}

static int start_atop_mock(void)
{
    atop_mock_pid = fork();
    if (atop_mock_pid == 0) {
        setenv("ATOP_MOCK_USE_SSL", "1", 1);
        execlp(PYTHON3_EXEC, PYTHON3_EXEC, ATOP_MOCK_PATH, NULL);
        perror("execlp atop mock");
        _exit(1);
    }
    if (atop_mock_pid < 0) return -1;
    return wait_for_port(ATOP_MOCK_PORT);
}

static void stop_mocks(void)
{
    if (msg_mock_pid > 0) { kill(msg_mock_pid, SIGTERM); waitpid(msg_mock_pid, NULL, 0); msg_mock_pid = -1; }
    if (atop_mock_pid > 0) { kill(atop_mock_pid, SIGTERM); waitpid(atop_mock_pid, NULL, 0); atop_mock_pid = -1; }
}

int main(void)
{
    setbuf(stdout, NULL);
    setbuf(stderr, NULL);
    printf("========== IoT DP Test Suite ==========\n");

    const pal_t *pal = get_default_pal();
    local_test_base_pal = pal;
    local_test_pal = *pal;
    local_test_pal.malloc = local_test_malloc;
    local_test_pal.tcp_connect = local_test_connect;
    local_test_pal.mutex_lock = local_test_lock;
    local_test_pal.mutex_unlock = local_test_unlock;
    iot_init(&local_test_pal);

    g_cacert = load_file(pal, TEST_CONFIG_DIR "/root_cert.pem");
    if (!g_cacert) fprintf(stderr, "Warning: CA cert not loaded; mock tests may fail\n");

    if (start_msg_mock() != 0)  { fprintf(stderr, "Failed to start message mock\n"); return 1; }
    if (start_atop_mock() != 0) { fprintf(stderr, "Failed to start atop mock\n"); stop_mocks(); return 1; }

    /* network-free */
    RUN_TEST(test_schema_rebuild_and_set);
    RUN_TEST(test_downlink_dp_set);
    RUN_TEST(test_non_dp_passthrough);
    RUN_TEST(test_activation_schema_fallback);
    RUN_TEST(test_schema_upgrade_enables_dps);
    RUN_TEST(test_validation_errors);
    RUN_TEST(test_rebuild_idempotent);
    RUN_TEST(test_dump_restore_roundtrip);
    RUN_TEST(test_save_callback);
    RUN_TEST(test_init_defaults);
    RUN_TEST(test_raw_not_persisted);
    RUN_TEST(test_schema_obj_format);
    RUN_TEST(test_writability_modes);
    RUN_TEST(test_validate_json);
    RUN_TEST(test_strict_snapshot_restore);
    RUN_TEST(test_empty_reports_do_not_warn_when_utc_unavailable);
    RUN_TEST(test_local_activation_and_restore);
    RUN_TEST(test_local_dps_apply);
    RUN_TEST(test_local_dps_reject_atomically);
    RUN_TEST(test_local_dps_requires_schema);
    RUN_TEST(test_local_dps_callback_ownership);
    RUN_TEST(test_local_dps_allocation_rollback);
    RUN_TEST(test_schema_upgrade_allocation_rollback);
    RUN_TEST(test_bitmap_dp);

    /* mock-backed */
    RUN_TEST(test_report_roundtrip);
    RUN_TEST(test_bitmap_report_roundtrip);
    RUN_TEST(test_report_warns_when_utc_unavailable);
    RUN_TEST(test_report_queue_full_restores_dirty);
    RUN_TEST(test_report_disconnect_restores_dirty);
    RUN_TEST(test_report_send_failure_restores_dirty);
    RUN_TEST(test_schema_check_update);
    RUN_TEST(test_schema_check_update_rejects_unusable_schema);
    RUN_TEST(test_schema_newest_no_update);

    stop_mocks();
    pal->free(g_cacert);

    printf("\n========== Results: %d/%d passed ==========\n", tests_passed, tests_run);
    return (tests_passed == tests_run) ? 0 : 1;
}
