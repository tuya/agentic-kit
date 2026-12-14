#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "wifi_provisioning/manager.h"
#include "wifi_provisioning/scheme_softap.h"

#include "iot_client.h"

#define WIFI_READY BIT0
#define WIFI_PROVISIONING BIT1
#define ACTIVATION_KEY "activation_v1"

static const char *TAG = "tokenless_activate";
static EventGroupHandle_t wifi_events;

extern const pal_t *tai_pal_freertos(void);

const pal_t *get_default_pal(void)
{
    return tai_pal_freertos();
}

static void attach_certificate_bundle(void *config)
{
    ESP_ERROR_CHECK(esp_crt_bundle_attach(config));
}

static void on_network_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)data;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupSetBits(wifi_events, WIFI_READY);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(wifi_events, WIFI_READY);
        if (!(xEventGroupGetBits(wifi_events) & WIFI_PROVISIONING)) {
            esp_wifi_connect();
        }
    } else if (base == WIFI_PROV_EVENT && id == WIFI_PROV_CRED_FAIL) {
        ESP_LOGW(TAG, "Wi-Fi join failed. Check the credentials and retry provisioning");
        ESP_ERROR_CHECK_WITHOUT_ABORT(wifi_prov_mgr_reset_sm_state_on_failure());
    }
}

static void connect_wifi(void)
{
    wifi_events = xEventGroupCreate();
    ESP_ERROR_CHECK(wifi_events ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_create_default_wifi_sta() ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(esp_netif_create_default_wifi_ap() ? ESP_OK : ESP_ERR_NO_MEM);

    wifi_init_config_t wifi_config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wifi_config));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, on_network_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_network_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_PROV_EVENT, WIFI_PROV_CRED_FAIL, on_network_event, NULL));

    const wifi_prov_mgr_config_t provisioning = {
        .scheme = wifi_prov_scheme_softap,
        .scheme_event_handler = WIFI_PROV_EVENT_HANDLER_NONE,
    };
    ESP_ERROR_CHECK(wifi_prov_mgr_init(provisioning));
    bool provisioned = false;
    ESP_ERROR_CHECK(wifi_prov_mgr_is_provisioned(&provisioned));
    if (provisioned) {
        wifi_prov_mgr_deinit();
        ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
        ESP_ERROR_CHECK(esp_wifi_start());
        ESP_ERROR_CHECK(esp_wifi_connect());
    } else {
        uint8_t mac[6];
        char service_name[16];
        ESP_ERROR_CHECK(esp_wifi_get_mac(WIFI_IF_STA, mac));
        snprintf(service_name, sizeof(service_name), "AKPROV_%02X%02X%02X", mac[3], mac[4], mac[5]);
        xEventGroupSetBits(wifi_events, WIFI_PROVISIONING);
        ESP_ERROR_CHECK(wifi_prov_mgr_start_provisioning(WIFI_PROV_SECURITY_1, CONFIG_TOKENLESS_SETUP_PASSWORD,
                                                        service_name, CONFIG_TOKENLESS_SETUP_PASSWORD));
        ESP_LOGI(TAG, "Join the %s hotspot and send your Wi-Fi credentials", service_name);
        wifi_prov_mgr_wait();
        wifi_prov_mgr_deinit();
        xEventGroupClearBits(wifi_events, WIFI_PROVISIONING);
        if (!(xEventGroupGetBits(wifi_events) & WIFI_READY)) {
            ESP_ERROR_CHECK(esp_wifi_connect());
        }
    }
    xEventGroupWaitBits(wifi_events, WIFI_READY, pdFALSE, pdTRUE, portMAX_DELAY);
    ESP_LOGI(TAG, "Wi-Fi connected");
}

static bool copy_required(char *out, size_t capacity, const char *value)
{
    if (!value || !value[0] || strlen(value) >= capacity) {
        return false;
    }
    strcpy(out, value);
    return true;
}

static const char *read_string(cJSON *record, const char *key)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(record, key));
}

static iot_client_t *restore_activation(nvs_handle_t nvs, size_t size,
                                       const iot_on_boarding_config_t *on_boarding)
{
    const pal_t *pal = get_default_pal();
    char *json = pal->malloc(size);
    if (!json) {
        return NULL;
    }
    cJSON *record = nvs_get_blob(nvs, ACTIVATION_KEY, json, &size) == ESP_OK
        ? cJSON_ParseWithLengthOpts(json, size, NULL, true) : NULL;
    pal->free(json);

    iot_client_config_t config = {
        .region = on_boarding->region,
        .env = on_boarding->env,
        .cert_bundle_attach = on_boarding->cert_bundle_attach,
        .mqtt_disable_auto_connect = true,
        .schema = read_string(record, "schema"),
        .schema_id = read_string(record, "schema_id"),
    };
    const char *uuid = read_string(record, "uuid");
    const char *product_key = read_string(record, "product_key");
    const cJSON *region = cJSON_GetObjectItemCaseSensitive(record, "region");
    iot_client_t *client = NULL;
    if (uuid && strcmp(uuid, on_boarding->uuid) == 0 &&
        product_key && strcmp(product_key, on_boarding->product_key) == 0 &&
        cJSON_IsNumber(region) && region->valuedouble == on_boarding->region &&
        config.schema && config.schema_id &&
        copy_required(config.devid, sizeof(config.devid), read_string(record, "devid")) &&
        copy_required(config.secret_key, sizeof(config.secret_key), read_string(record, "secret_key")) &&
        copy_required(config.local_key, sizeof(config.local_key), read_string(record, "local_key"))) {
        client = iot_client_init(&config);
    }
    cJSON_Delete(record);
    return client;
}

static esp_err_t save_activation(nvs_handle_t nvs, const iot_client_t *client,
                                 const iot_on_boarding_config_t *on_boarding)
{
    cJSON *record = cJSON_CreateObject();
    if (!record || !cJSON_AddStringToObject(record, "uuid", on_boarding->uuid) ||
        !cJSON_AddStringToObject(record, "product_key", on_boarding->product_key) ||
        !cJSON_AddNumberToObject(record, "region", client->region) ||
        !cJSON_AddStringToObject(record, "devid", client->devid) ||
        !cJSON_AddStringToObject(record, "secret_key", client->secret_key) ||
        !cJSON_AddStringToObject(record, "local_key", client->local_key) ||
        !cJSON_AddStringToObject(record, "schema_id", client->schema_id) ||
        !cJSON_AddStringToObject(record, "schema", client->schema ? client->schema : "")) {
        cJSON_Delete(record);
        return ESP_ERR_NO_MEM;
    }
    char *json = cJSON_PrintUnformatted(record);
    cJSON_Delete(record);
    if (!json) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t ret = nvs_set_blob(nvs, ACTIVATION_KEY, json, strlen(json) + 1);
    cJSON_free(json);
    return ret == ESP_OK ? nvs_commit(nvs) : ret;
}

static iot_client_t *start_iot(nvs_handle_t nvs, const iot_on_boarding_config_t *config)
{
    size_t size = 0;
    esp_err_t ret = nvs_get_blob(nvs, ACTIVATION_KEY, NULL, &size);
    if (ret == ESP_OK) {
        iot_client_t *client = restore_activation(nvs, size, config);
        if (!client) {
            ESP_LOGE(TAG, "Saved Activation could not be restored. Check the configured device identity and region");
        }
        return client;
    }
    if (ret != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "Could not read saved Activation: %s", esp_err_to_name(ret));
        return NULL;
    }

    iot_client_t *client = iot_client_init_on_boarding_without_token(config);
    if (!client) {
        ESP_LOGE(TAG, "OpenSDK Activation failed");
        return NULL;
    }
    ret = save_activation(nvs, client, config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Could not save Activation: %s", esp_err_to_name(ret));
        iot_client_deinit(client);
        return NULL;
    }
    ESP_LOGI(TAG, "OpenSDK Activation saved");
    return client;
}

void app_main(void)
{
    iot_on_boarding_config_t config = {
        .region = CONFIG_TOKENLESS_REGION,
        .time_zone_id = CONFIG_TOKENLESS_TIME_ZONE_ID,
        .env = PROD,
        .cert_bundle_attach = attach_certificate_bundle,
        .mqtt_disable_auto_connect = true,
    };
    if (!copy_required(config.uuid, sizeof(config.uuid), CONFIG_TOKENLESS_DEVICE_UUID) ||
        !copy_required(config.authkey, sizeof(config.authkey), CONFIG_TOKENLESS_AUTH_KEY) ||
        !copy_required(config.product_key, sizeof(config.product_key), CONFIG_TOKENLESS_PRODUCT_KEY) ||
        strlen(CONFIG_TOKENLESS_SETUP_PASSWORD) < 8 || strlen(CONFIG_TOKENLESS_SETUP_PASSWORD) > 63) {
        ESP_LOGE(TAG, "Set the factory credentials and an 8 to 63 character setup password in menuconfig");
        return;
    }

    ESP_ERROR_CHECK(nvs_flash_init());
    connect_wifi();
    const esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    ESP_ERROR_CHECK(esp_netif_sntp_init(&sntp));
    if (esp_netif_sntp_sync_wait(pdMS_TO_TICKS(30000)) != ESP_OK) {
        ESP_LOGE(TAG, "Could not synchronize UTC for Activation");
        return;
    }
    if (iot_init_default() != OPRT_OK) {
        ESP_LOGE(TAG, "Could not initialize the IoT SDK");
        return;
    }

    nvs_handle_t nvs;
    ESP_ERROR_CHECK(nvs_open("tokenless", NVS_READWRITE, &nvs));
    iot_client_t *client = start_iot(nvs, &config);
    nvs_close(nvs);
    if (!client) {
        return;
    }

    for (;;) {
        xEventGroupWaitBits(wifi_events, WIFI_READY, pdFALSE, pdTRUE, portMAX_DELAY);
        if (iot_client_connect(client) == OPRT_OK) {
            ESP_LOGI(TAG, "Device MQTT connected");
            while ((xEventGroupGetBits(wifi_events) & WIFI_READY) && iot_client_process(client, 0) == OPRT_OK) {
            }
            iot_client_disconnect(client);
        }
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}
