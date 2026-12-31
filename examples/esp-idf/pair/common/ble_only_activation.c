#include "esp_crc.h"
#include "esp_err.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

#include <stdio.h>
#include <string.h>

#include "ble_only_activation.h"

static const char *const TAG = "ble_only";
static const char ACTIVATION_KEY[] = "activation";

/* app_main initializes this state, then the NimBLE task owns it. */
static nvs_handle_t s_nvs;
static ble_only_persistence_t *s_persistence;
static tuya_ble_nimble_poll_fn s_product_poll;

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
    if (rc == OPRT_OK) ESP_LOGI(TAG, "Accepted BLE Activation credentials, devId=%s", info->dev_id);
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
    ESP_LOGI(TAG, "Unbound and cleared local state");
}

static void process_ble(tuya_ble_prov_state_t *state)
{
    if (s_product_poll) s_product_poll(state);
    int rc = ble_only_poll_persistence(s_persistence, s_persistence->pal->time_ms());
    if (rc != OPRT_OK) ESP_LOGE(TAG, "Could not update BLE Activation record (%d), will retry", rc);
}

static void ble_only_start_impl(ble_only_persistence_t *p, tuya_ble_prov_cfg_ext_t cfg,
                                tuya_ble_nimble_poll_fn poll, bool force_unbound)
{
    if (!CONFIG_BLE_ONLY_PRODUCT_KEY[0] || !CONFIG_BLE_ONLY_DEVICE_UUID[0] ||
        !CONFIG_BLE_ONLY_AUTH_KEY[0]) {
        ESP_LOGE(TAG, "Set the product and device identity in menuconfig");
        return;
    }

    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    /* Keep the original example's namespace for existing bindings. Separate
     * other identities so switching examples cannot overwrite their records. */
    char ns[16] = "ble_only";
    p->device_crc = device_crc();
    if (strcmp(CONFIG_BLE_ONLY_PRODUCT_KEY, "judaytxe"))
        snprintf(ns, sizeof(ns), "ble_%08lx", (unsigned long)p->device_crc);
    ESP_ERROR_CHECK(nvs_open(ns, NVS_READWRITE, &s_nvs));
    ESP_ERROR_CHECK(iot_init_default() == OPRT_OK ? ESP_OK : ESP_FAIL);
    s_persistence = p;
    s_product_poll = poll;
    p->storage = (ble_only_storage_t){
        .ctx = &s_nvs, .read = read_record, .write = write_record, .erase = erase_record,
    };
    p->pal = get_default_pal();
    if (p->schema)
        p->schema_crc = esp_crc32_le(0, (const uint8_t *)p->schema, strlen(p->schema) + 1);
    if (force_unbound) {
        ESP_ERROR_CHECK(erase_record(&s_nvs));
    }
    int rc = ble_only_restore_activation(p);
    if (rc != OPRT_OK) {
        ESP_LOGE(TAG, "Could not restore BLE Activation record (%d)", rc);
        return;
    }

    const bool bound = p->client != NULL;
    if (bound) {
        ESP_LOGI(TAG, "Device already bound, restored BLE Activation from NVS (bound), devId=%s, productId=%s",
                 p->credentials.devid, CONFIG_BLE_ONLY_PRODUCT_KEY);
    } else {
        ESP_LOGI(TAG, "No saved BLE Activation, ready for Pairing (unbound), uuid=%s, productId=%s",
                 CONFIG_BLE_ONLY_DEVICE_UUID, CONFIG_BLE_ONLY_PRODUCT_KEY);
    }
    cfg.device_name = "AKBLE";
    cfg.product_key = CONFIG_BLE_ONLY_PRODUCT_KEY;
    cfg.uuid = CONFIG_BLE_ONLY_DEVICE_UUID;
    cfg.auth_key = CONFIG_BLE_ONLY_AUTH_KEY;
    cfg.comm_ability = TUYA_BLE_COMM_ABILITY_BLE;
    cfg.local_key = bound ? p->credentials.local_key : NULL;
    cfg.secret_key = bound ? p->credentials.secret_key : NULL;
    cfg.activation_info = save_activation;
    cfg.activation_ctx = p;
    cfg.prepare_unbind = prepare_unbind;
    cfg.unbound = on_unbound;
    cfg.unbound_ctx = p;
    ESP_ERROR_CHECK(tuya_ble_nimble_start_ext(&cfg, process_ble) == 0 ? ESP_OK : ESP_FAIL);
}

void ble_only_start(ble_only_persistence_t *p, tuya_ble_prov_cfg_ext_t cfg,
                    tuya_ble_nimble_poll_fn poll)
{
    ble_only_start_impl(p, cfg, poll, false);
}

void ble_only_start_unbound(ble_only_persistence_t *p, tuya_ble_prov_cfg_ext_t cfg,
                            tuya_ble_nimble_poll_fn poll)
{
    ble_only_start_impl(p, cfg, poll, true);
}
