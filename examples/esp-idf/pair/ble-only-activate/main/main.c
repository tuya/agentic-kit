#include "esp_crc.h"
#include "esp_err.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include "ble_only_persistence.h"
#include "ble_only_product.h"
#include "ble_only_reports.h"
#include "pal.h"
#include "tuya_ble_dp.h"
#include "tuya_ble_nimble.h"

static const char *const TAG = "ble_only";
static const char ACTIVATION_KEY[] = "activation";

/* app_main initializes this state, then the NimBLE task owns it. */
static nvs_handle_t s_nvs;
static ble_only_persistence_t s_persistence;
static ble_only_reports_t s_reports;

extern const pal_t *tai_pal_freertos(void);

const pal_t *get_default_pal(void)
{
    return tai_pal_freertos();
}

static uint32_t device_crc(void)
{
    static const char identity[] = CONFIG_BLE_ONLY_PRODUCT_KEY "\0" CONFIG_BLE_ONLY_DEVICE_UUID;
    return esp_crc32_le(0, (const uint8_t *)identity, sizeof(identity));
}

static uint32_t schema_crc(void)
{
    return esp_crc32_le(0, (const uint8_t *)BLE_ONLY_PRODUCT_SCHEMA, sizeof(BLE_ONLY_PRODUCT_SCHEMA));
}

static int read_record(void *ctx, void *buf, size_t *len)
{
    esp_err_t err = nvs_get_blob(*(nvs_handle_t *)ctx, ACTIVATION_KEY, buf, len);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        *len = 0;
        return ESP_OK;
    }
    return err;
}

static int write_record(void *ctx, const void *buf, size_t len)
{
    nvs_handle_t nvs = *(nvs_handle_t *)ctx;
    esp_err_t err = nvs_set_blob(nvs, ACTIVATION_KEY, buf, len);
    return err == ESP_OK ? nvs_commit(nvs) : err;
}

static int erase_record(void *ctx)
{
    nvs_handle_t nvs = *(nvs_handle_t *)ctx;
    esp_err_t err = nvs_erase_key(nvs, ACTIVATION_KEY);
    /* Commit even if the key is already absent, since an earlier commit
     * may have failed after removing it. */
    return err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND ? nvs_commit(nvs) : err;
}

static int save_activation(const tuya_ble_activation_info_t *info, void *ctx)
{
    int rc = ble_only_accept_activation(ctx, info);
    if (rc == OPRT_OK) ESP_LOGI(TAG, "Accepted BLE Activation credentials");
    else ESP_LOGE(TAG, "Could not persist Activation credentials (%d)", rc);
    return rc == OPRT_OK ? 0 : -1;
}

static int prepare_unbind(void *ctx)
{
    int rc = ble_only_prepare_unbind(ctx);
    if (rc != OPRT_OK) ESP_LOGE(TAG, "Could not persist unbind marker (%d)", rc);
    return rc == OPRT_OK ? 0 : -1;
}

static void on_unbound(void *ctx)
{
    ble_only_finish_unbind(ctx);
    ble_only_reports_clear(&s_reports);
    ESP_LOGI(TAG, "Unbound and cleared local DP state");
}

static int on_dp_write(const uint8_t *tlv, size_t len, void *ctx)
{
    ble_only_persistence_t *p = ctx;
    int rc = ble_only_reports_apply_write(&s_reports, p->client, tlv, len);
    if (rc != OPRT_OK) {
        ESP_LOGW(TAG, "Rejected local DP batch (%d)", rc);
        return -1;
    }
    tuya_ble_dp_tlv_t item;
    for (size_t pos = 0; tuya_ble_dp_next(tlv, len, &pos, &item) == 1;) {
        if (item.id == 7 && item.type == TUYA_BLE_DP_TYPE_BOOL) {
            ESP_LOGI(TAG, "DP 7 is %s", item.scalar.boolean ? "on" : "off");
        }
    }
    ble_only_mark_dp_changed(p);
    return 0;
}

static int on_dp_query(const uint8_t *ids, size_t count, void *ctx)
{
    iot_client_t *client = ((ble_only_persistence_t *)ctx)->client;
    return ble_only_reports_queue_query(&s_reports, client, ids, count);
}

static void process_ble(tuya_ble_prov_state_t *state)
{
    ble_only_reports_poll(&s_reports, s_persistence.client, state);
    int rc = ble_only_poll_persistence(&s_persistence, s_persistence.pal->time_ms());
    if (rc != OPRT_OK) ESP_LOGE(TAG, "Could not update BLE Activation record (%d), will retry", rc);
}

void app_main(void)
{
    if (!CONFIG_BLE_ONLY_PRODUCT_KEY[0] || !CONFIG_BLE_ONLY_DEVICE_UUID[0] ||
        !CONFIG_BLE_ONLY_AUTH_KEY[0]) {
        ESP_LOGE(TAG, "Set the device identity in the BLE-only activation example menu");
        return;
    }

    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_open("ble_only", NVS_READWRITE, &s_nvs));
    ESP_ERROR_CHECK(iot_init_default() == OPRT_OK ? ESP_OK : ESP_FAIL);
    s_persistence = (ble_only_persistence_t){
        .storage = {.ctx = &s_nvs, .read = read_record, .write = write_record, .erase = erase_record},
        .pal = get_default_pal(), .schema = BLE_ONLY_PRODUCT_SCHEMA,
        .device_crc = device_crc(), .schema_crc = schema_crc(),
    };
    int rc = ble_only_restore_activation(&s_persistence);
    if (rc != OPRT_OK) {
        ESP_LOGE(TAG, "Could not restore BLE Activation record (%d)", rc);
        ESP_ERROR_CHECK(ESP_FAIL);
    }

    const bool bound = s_persistence.client != NULL;
    const tuya_ble_prov_cfg_ext_t cfg = {
        .device_name = "AKBLE",
        .product_key = CONFIG_BLE_ONLY_PRODUCT_KEY,
        .uuid = CONFIG_BLE_ONLY_DEVICE_UUID,
        .auth_key = CONFIG_BLE_ONLY_AUTH_KEY,
        .comm_ability = TUYA_BLE_COMM_ABILITY_BLE,
        .schema = BLE_ONLY_PRODUCT_SCHEMA,
        .local_key = bound ? s_persistence.credentials.local_key : NULL,
        .secret_key = bound ? s_persistence.credentials.secret_key : NULL,
        .activation_info = save_activation,
        .activation_ctx = &s_persistence,
        .prepare_unbind = prepare_unbind,
        .unbound = on_unbound,
        .unbound_ctx = &s_persistence,
        .dp_write = on_dp_write,
        .dp_query = on_dp_query,
        .dp_ctx = &s_persistence,
    };
    ESP_ERROR_CHECK(tuya_ble_nimble_start_ext(&cfg, process_ble) == 0 ? ESP_OK : ESP_FAIL);
    ESP_LOGI(TAG, "Started BLE-only activation example (%s)", bound ? "bound" : "unbound");
}
