#include "ble_only_persistence.h"
#include "ai_earphones.h"
#include "curtain.h"
#include "iot_dp.h"
#include "iot_internal.h"
#include "tuya_ble_prov.h"

#include <stdio.h>
#include <string.h>

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        goto done; \
    } \
} while (0)

static const char device_id[] = "dev1234567890abcdefq";
static const char local_key[] = "local_key_123456";
static const char secret_key[] = "secret_key_12345";
static const tuya_ble_activation_info_t device_activation = {
    .dev_id = device_id, .local_key = local_key, .secret_key = secret_key,
};

typedef struct {
    uint8_t blob[4096];
    size_t len;
    unsigned writes;
    unsigned erases;
    bool fail_write;
    bool fail_erase;
} test_storage_t;

static int read_blob(void *ctx, void *buf, size_t *len)
{
    test_storage_t *store = ctx;
    if (buf) {
        if (*len < store->len) return OPRT_INVALID_PARAMETER;
        memcpy(buf, store->blob, store->len);
    }
    *len = store->len;
    return OPRT_OK;
}

static int write_blob(void *ctx, const void *buf, size_t len)
{
    test_storage_t *store = ctx;
    ++store->writes;
    if (store->fail_write) return OPRT_COMMUNICATION_ERROR;
    if (len > sizeof(store->blob)) return OPRT_INVALID_PARAMETER;
    memcpy(store->blob, buf, len);
    store->len = len;
    return OPRT_OK;
}

static int erase_blob(void *ctx)
{
    test_storage_t *store = ctx;
    ++store->erases;
    if (store->fail_erase) return OPRT_COMMUNICATION_ERROR;
    store->len = 0;
    return OPRT_OK;
}

static ble_only_persistence_t persistence(test_storage_t *store)
{
    return (ble_only_persistence_t){
        .storage = {.ctx = store, .read = read_blob, .write = write_blob, .erase = erase_blob},
        .pal = get_default_pal(), .schema = AI_EARPHONES_SCHEMA,
        .device_crc = 1, .schema_crc = 2,
    };
}

/* Discard only RAM; the next instance must recover from the committed blob. */
static void reboot(ble_only_persistence_t *p, test_storage_t *store)
{
    iot_client_deinit(p->client);
    *p = persistence(store);
}

static int set_switch(ble_only_persistence_t *p, bool on)
{
    iot_dp_value_t value = {.type = IOT_DP_TYPE_BOOL, .value.boolean = on};
    int rc = iot_dp_set(p->client, AI_EARPHONES_SWITCH_DPID, &value);
    if (rc == OPRT_OK) ble_only_mark_dp_changed(p);
    return rc;
}

static bool switch_is(ble_only_persistence_t *p, bool on)
{
    iot_dp_value_t value;
    return iot_dp_get(p->client, AI_EARPHONES_SWITCH_DPID, &value) == OPRT_OK &&
           value.type == IOT_DP_TYPE_BOOL && value.value.boolean == on;
}

static int binding_survives_missing_ack(void)
{
    test_storage_t store = {0};
    ble_only_persistence_t p = persistence(&store);
    int result = 1;
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && !p.client);
    store.fail_write = true;
    CHECK(ble_only_accept_activation(&p, &device_activation) != OPRT_OK);
    CHECK(!p.client && !p.credentials.devid[0] && !store.len);

    store.fail_write = false;
    CHECK(ble_only_accept_activation(&p, &device_activation) == OPRT_OK);
    CHECK(p.client && store.len);
    CHECK(ble_only_accept_activation(&p, &device_activation) == OPRT_OK);
    tuya_ble_activation_info_t mismatched = device_activation;
    mismatched.dev_id = "another-device";
    CHECK(ble_only_accept_activation(&p, &mismatched) == OPRT_INVALID_RESULT);
    mismatched = device_activation;
    mismatched.local_key = "local_key_654321";
    CHECK(ble_only_accept_activation(&p, &mismatched) == OPRT_INVALID_RESULT);
    mismatched = device_activation;
    mismatched.secret_key = "secret_key_54321";
    CHECK(ble_only_accept_activation(&p, &mismatched) == OPRT_INVALID_RESULT);
    CHECK(store.writes == 2);

    /* A reboot after local acceptance does not need another Pairing ACK. */
    reboot(&p, &store);
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && p.client);
    CHECK(strcmp(p.client->devid, device_id) == 0 && switch_is(&p, false));
    CHECK(ble_only_accept_activation(&p, &device_activation) == OPRT_OK && store.writes == 2);
    result = 0;
done:
    iot_client_deinit(p.client);
    return result;
}

static int no_notification(const uint8_t *buf, uint16_t len, void *ctx)
{
    (void)buf;
    (void)len;
    (void)ctx;
    return -1;
}

static int retry_snapshot_after_disconnect(void)
{
    test_storage_t store = {0};
    ble_only_persistence_t p = persistence(&store);
    int result = 1;
    CHECK(ble_only_accept_activation(&p, &device_activation) == OPRT_OK);
    CHECK(set_switch(&p, false) == OPRT_OK);

    tuya_ble_prov_state_t ble;
    const tuya_ble_prov_cfg_ext_t cfg = {
        .device_name = "AKBLE", .product_key = "judaytxe",
        .uuid = "uuid123456789012", .auth_key = "0123456789abcdef0123456789abcdef",
        .comm_ability = TUYA_BLE_COMM_ABILITY_BLE,
        .local_key = p.credentials.local_key, .secret_key = p.credentials.secret_key,
        .send_fn = no_notification,
    };
    CHECK(tuya_ble_prov_init(&ble, &cfg) == 0);
    store.fail_write = true;
    CHECK(ble_only_poll_persistence(&p, 100) == OPRT_COMMUNICATION_ERROR);
    CHECK(set_switch(&p, true) == OPRT_OK);
    tuya_ble_prov_close(&ble);  /* No new GATT connection is opened. */

    store.fail_write = false;
    CHECK(ble_only_poll_persistence(&p, 1099) == OPRT_OK && store.writes == 2);
    CHECK(ble_only_poll_persistence(&p, 1100) == OPRT_OK && store.writes == 3);
    reboot(&p, &store);
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && p.client);
    CHECK(switch_is(&p, true));
    result = 0;
done:
    iot_client_deinit(p.client);
    return result;
}

static int unbind_marker_recovers_before_ack(void)
{
    test_storage_t store = {0};
    ble_only_persistence_t p = persistence(&store);
    int result = 1;
    CHECK(ble_only_accept_activation(&p, &device_activation) == OPRT_OK);
    CHECK(set_switch(&p, true) == OPRT_OK);

    store.fail_write = true;
    CHECK(ble_only_prepare_unbind(&p) == OPRT_COMMUNICATION_ERROR && p.client);
    store.fail_write = false;
    CHECK(ble_only_poll_persistence(&p, 0) == OPRT_OK && store.writes == 3);

    CHECK(set_switch(&p, false) == OPRT_OK);
    CHECK(ble_only_prepare_unbind(&p) == OPRT_OK && p.client);
    CHECK(ble_only_poll_persistence(&p, 100) == OPRT_OK);
    CHECK(store.writes == 4 && store.erases == 0);

    reboot(&p, &store);  /* The marker was committed, but Pairing teardown did not run. */
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && !p.client);
    store.fail_erase = true;
    CHECK(ble_only_poll_persistence(&p, 0) == OPRT_COMMUNICATION_ERROR);
    CHECK(store.len && store.erases == 1);
    reboot(&p, &store);
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && !p.client);
    store.fail_erase = false;
    CHECK(ble_only_poll_persistence(&p, 0) == OPRT_OK);
    CHECK(!store.len && store.erases == 2);
    result = 0;
done:
    iot_client_deinit(p.client);
    return result;
}

static int rebind_cancels_pending_erase(void)
{
    test_storage_t store = {0};
    ble_only_persistence_t p = persistence(&store);
    const tuya_ble_activation_info_t replacement = {
        .dev_id = "replacement-device", .local_key = local_key, .secret_key = secret_key,
    };
    int result = 1;
    CHECK(ble_only_accept_activation(&p, &device_activation) == OPRT_OK);
    CHECK(ble_only_prepare_unbind(&p) == OPRT_OK);
    ble_only_finish_unbind(&p);
    CHECK(!p.client && !p.credentials.devid[0] && !p.credentials.local_key[0] &&
          !p.credentials.secret_key[0]);
    store.fail_erase = true;
    CHECK(ble_only_poll_persistence(&p, 0) == OPRT_COMMUNICATION_ERROR && store.erases == 1);

    store.fail_write = true;
    CHECK(ble_only_accept_activation(&p, &replacement) != OPRT_OK && !p.client);
    CHECK(ble_only_poll_persistence(&p, 1000) == OPRT_COMMUNICATION_ERROR && store.erases == 2);
    store.fail_erase = false;
    store.fail_write = false;
    CHECK(ble_only_accept_activation(&p, &replacement) == OPRT_OK);
    CHECK(ble_only_poll_persistence(&p, 2000) == OPRT_OK && store.erases == 2);
    reboot(&p, &store);
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && p.client &&
          strcmp(p.client->devid, replacement.dev_id) == 0);
    result = 0;
done:
    iot_client_deinit(p.client);
    return result;
}

static int curtain_initial_state_and_restore(void)
{
    test_storage_t store = {0};
    ble_only_persistence_t p = persistence(&store);
    p.schema = CURTAIN_SCHEMA;
    p.initial_dp_state = CURTAIN_INITIAL_STATE;
    int result = 1;
    iot_dp_value_t dp;
    CHECK(ble_only_accept_activation(&p, &device_activation) == OPRT_OK);
    CHECK(iot_dp_get(p.client, 1, &dp) == OPRT_OK && dp.value.enum_index == 1);
    CHECK(iot_dp_get(p.client, 109, &dp) == OPRT_OK && dp.value.enum_index == 1);
    dp.value.enum_index = 2;
    CHECK(iot_dp_set(p.client, 1, &dp) == OPRT_OK);
    ble_only_mark_dp_changed(&p);
    CHECK(ble_only_poll_persistence(&p, 0) == OPRT_OK);
    reboot(&p, &store);
    p.schema = CURTAIN_SCHEMA;
    p.initial_dp_state = CURTAIN_INITIAL_STATE;
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && p.client);
    CHECK(iot_dp_get(p.client, 1, &dp) == OPRT_OK && dp.value.enum_index == 2);
    CHECK(iot_dp_get(p.client, 109, &dp) == OPRT_OK && dp.value.enum_index == 1);
    result = 0;
done:
    iot_client_deinit(p.client);
    return result;
}

static int binding_survives_reboot_without_schema(void)
{
    test_storage_t store = {0};
    ble_only_persistence_t p = persistence(&store);
    int result = 1;
    p.schema = NULL;
    CHECK(ble_only_accept_activation(&p, &device_activation) == OPRT_OK);
    CHECK(p.client && !p.client->schema && store.writes == 1);
    reboot(&p, &store);
    p.schema = NULL;
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && p.client);
    CHECK(!strcmp(p.client->devid, device_id));
    CHECK(!strcmp(p.client->local_key, device_activation.local_key));
    CHECK(!strcmp(p.client->secret_key, device_activation.secret_key));
    CHECK(set_switch(&p, true) == OPRT_DP_INVALID_ID);
    CHECK(p.work == BLE_ONLY_PERSIST_IDLE && store.writes == 1);
    result = 0;
done:
    iot_client_deinit(p.client);
    return result;
}

static int restores_legacy_credentials_and_matches_schema(void)
{
    test_storage_t store = {0};
    ble_only_persistence_t p = persistence(&store);
    const struct {
        char devid[23];
        char local[17];
        char secret[17];
    } legacy = {"dev1234567890abcdefq", "local_key_123456", "secret_key_12345"};
    int result = 1;
    CHECK(write_blob(&store, &legacy, sizeof(legacy)) == OPRT_OK);
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && p.client && switch_is(&p, false));
    CHECK(set_switch(&p, true) == OPRT_OK && ble_only_poll_persistence(&p, 0) == OPRT_OK);

    reboot(&p, &store);
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && p.client && switch_is(&p, true));
    reboot(&p, &store);
    ++p.schema_crc;
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && p.client && switch_is(&p, false));
    CHECK(strcmp(p.client->devid, legacy.devid) == 0);
    result = 0;
done:
    iot_client_deinit(p.client);
    return result;
}

static int restores_existing_version_one_snapshot(void)
{
    test_storage_t store = {0};
    ble_only_persistence_t p = persistence(&store);
    /* Record layout used by the ESP-IDF example before the shared module. */
    const struct {
        uint32_t version, phase, device_crc, schema_crc;
        char devid[23], local[17], secret[17];
    } header = {1, 1, 1, 2, "dev1234567890abcdefq", "local_key_123456", "secret_key_12345"};
    const char state[] = "{\"dps\":{\"7\":true}}";
    int result = 1;
    memcpy(store.blob, &header, sizeof(header));
    memcpy(store.blob + sizeof(header), state, sizeof(state));
    store.len = sizeof(header) + sizeof(state);
    CHECK(ble_only_restore_activation(&p) == OPRT_OK && p.client && switch_is(&p, true));
    result = 0;
done:
    iot_client_deinit(p.client);
    return result;
}

/* The BLE module is schema-agnostic: this adapter is the only place that
 * rejects a nonempty but invalid firmware schema. */
static int invalid_firmware_schema_rejects_activation(void)
{
    test_storage_t store = {0};
    ble_only_persistence_t p = persistence(&store);
    const char *const invalid[] = {"[]", "[{\"id\":1,\"type\":\"unknown\"}]", "{"};
    int result = 1;
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
        p.schema = invalid[i];
        CHECK(ble_only_accept_activation(&p, &device_activation) == OPRT_INVALID_RESULT);
        CHECK(!p.client && !p.credentials.devid[0] && !store.writes && !store.len);
    }

    /* The same schema gap keeps a saved binding uninstalled but leaves the
     * record for a firmware that carries a valid schema. */
    p.schema = AI_EARPHONES_SCHEMA;
    CHECK(ble_only_accept_activation(&p, &device_activation) == OPRT_OK && p.client && store.len);
    reboot(&p, &store);
    p.schema = "[]";
    CHECK(ble_only_restore_activation(&p) == OPRT_INVALID_RESULT);
    CHECK(!p.client && !p.credentials.devid[0] && store.len && store.writes == 1);
    result = 0;
done:
    iot_client_deinit(p.client);
    return result;
}

int test_activation_persistence(void)
{
    unsigned passed = 0;
#define RUN(fn) do { if (fn() != 0) return 1; ++passed; } while (0)
    RUN(binding_survives_missing_ack);
    RUN(binding_survives_reboot_without_schema);
    RUN(invalid_firmware_schema_rejects_activation);
    RUN(curtain_initial_state_and_restore);
    RUN(retry_snapshot_after_disconnect);
    RUN(unbind_marker_recovers_before_ack);
    RUN(rebind_cancels_pending_erase);
    RUN(restores_legacy_credentials_and_matches_schema);
    RUN(restores_existing_version_one_snapshot);
#undef RUN
    printf("PASS %u BLE Activation persistence scenarios\n", passed);
    return 0;
}
