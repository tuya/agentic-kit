#include <string.h>

#include "esp_log.h"

#include "ble_only_activation.h"
#include "ble_only_reports.h"
#include "tuya_ble_nimble.h"
#include "product_schema.h"
#include "tuya_ble_dp.h"

enum {
    DP_SWITCH = 1,
    DP_BATTERY_PERCENTAGE = 2,
    DP_VOLUME_SET = 3,
    DP_CHARGE_STATUS = 5,
    DP_BASIC_PRIVATE = 105,
    DP_PTZ_STOP = 116,
    DP_PTZ_CONTROL = 119,
};

enum {
    CHARGE_STATUS_NONE = 0,
    CHARGE_STATUS_CHARGING = 1,
    CHARGE_STATUS_CHARGE_DONE = 2,
};

static const char *const TAG = "ble_only";
static const char INITIAL_DP_STATE[] = "{\"dps\":{\"1\":true,\"3\":50}}";

static ble_only_persistence_t s_persistence = {
    .schema = BLE_ONLY_PRODUCT_SCHEMA,
    .initial_dp_state = INITIAL_DP_STATE,
};
static ble_only_reports_t s_reports;

static const char *ptz_control_label(uint32_t index)
{
    static const char *const labels[] = {"0", "2", "4", "6"};
    return index < sizeof(labels) / sizeof(labels[0]) ? labels[index] : "?";
}

static bool is_measured(uint8_t id)
{
    return (s_reports.measured[id / 8] & (1u << (id % 8))) != 0;
}

static void ensure_demo_status(iot_client_t *client)
{
    if (!client) return;
    if (!is_measured(DP_BATTERY_PERCENTAGE)) {
        (void)ble_only_reports_set_status(&s_reports, client, DP_BATTERY_PERCENTAGE, 100);
    }
    if (!is_measured(DP_CHARGE_STATUS)) {
        (void)ble_only_reports_set_status(&s_reports, client, DP_CHARGE_STATUS, CHARGE_STATUS_NONE);
    }
}

static int on_dp_write(const uint8_t *tlv, size_t len, void *ctx)
{
    ble_only_persistence_t *p = ctx;
    int rc = ble_only_reports_apply_write(&s_reports, p->client, tlv, len);
    ble_only_log_write(tlv, len, rc);
    if (rc != OPRT_OK) return -1;
    ble_only_mark_dp_changed(p);

    tuya_ble_dp_tlv_t item;
    for (size_t pos = 0; tuya_ble_dp_next(tlv, len, &pos, &item) == 1;) {
        switch (item.id) {
        case DP_SWITCH:
            ESP_LOGI(TAG, "Switch (DP 1): %s", item.scalar.boolean ? "on" : "off");
            break;
        case DP_VOLUME_SET:
            ESP_LOGI(TAG, "Volume (DP 3): %ld", (long)item.scalar.value);
            break;
        case DP_BASIC_PRIVATE:
            ESP_LOGI(TAG, "Privacy mode (DP 105): %s", item.scalar.boolean ? "on" : "off");
            break;
        case DP_PTZ_STOP:
            ESP_LOGI(TAG, "PTZ stop (DP 116): %s", item.scalar.boolean ? "true" : "false");
            break;
        case DP_PTZ_CONTROL:
            ESP_LOGI(TAG, "PTZ control (DP 119): enum=%lu (%s)",
                     (unsigned long)item.scalar.u32, ptz_control_label(item.scalar.u32));
            break;
        default:
            break;
        }
    }
    return 0;
}

static int on_dp_query(const uint8_t *ids, size_t count, void *ctx)
{
    ble_only_persistence_t *p = ctx;
    ensure_demo_status(p->client);
    return ble_only_reports_queue_query(&s_reports, p->client, ids, count);
}

/* Only the BLE owner accesses this FIFO. The RX buffer expires on return. */
static struct {
    uint8_t data[TUYA_BLE_PASSTHROUGH_MAX_LEN];
    uint16_t len;
    bool general;
} s_echo[TUYA_BLE_TX_QUEUE_DEPTH];
static unsigned s_head, s_count;

static void queue_echo_item(const uint8_t *data, size_t len, bool general)
{
    if (!data || !len || len > TUYA_BLE_PASSTHROUGH_MAX_LEN) return;
    if (s_count == TUYA_BLE_TX_QUEUE_DEPTH) {
        ESP_LOGW(TAG, "Echo queue full, dropping %u bytes", (unsigned)len);
        return;
    }
    unsigned tail = (s_head + s_count) % TUYA_BLE_TX_QUEUE_DEPTH;
    memcpy(s_echo[tail].data, data, len);
    s_echo[tail].len = (uint16_t)len;
    s_echo[tail].general = general;
    s_count++;
}

static void queue_echo(const uint8_t *data, size_t len, void *ctx)
{
    (void)ctx;
    queue_echo_item(data, len, false);
}

static void queue_general_echo(const uint8_t *data, size_t len, void *ctx)
{
    (void)ctx;
    queue_echo_item(data, len, true);
}

static void poll_echo(tuya_ble_prov_state_t *state)
{
    if (!state->paired || !tuya_ble_nimble_subscribed()) {
        s_count = 0;
        return;
    }
    while (s_count) {
        int rc = s_echo[s_head].general
                     ? tuya_ble_send_general_passthrough(state, s_echo[s_head].data,
                                                         s_echo[s_head].len)
                     : tuya_ble_send_passthrough(state, s_echo[s_head].data,
                                                 s_echo[s_head].len);
        if (rc == TUYA_BLE_SEND_BUSY) return;
        if (rc != 0) ESP_LOGW(TAG, "Echo send failed (%d)", rc);
        s_head = (s_head + 1) % TUYA_BLE_TX_QUEUE_DEPTH;
        s_count--;
    }
}

static void process_ble(tuya_ble_prov_state_t *state)
{
    poll_echo(state);
    ble_only_reports_poll(&s_reports, s_persistence.client, state);
    if (s_persistence.client && !is_measured(DP_BATTERY_PERCENTAGE)) {
        ensure_demo_status(s_persistence.client);
        ble_only_reports_poll(&s_reports, s_persistence.client, state);
    }
}

void app_main(void)
{
    const tuya_ble_prov_cfg_ext_t cfg = {
        .dp_write = on_dp_write,
        .dp_query = on_dp_query,
        .dp_ctx = &s_persistence,
        .passthrough = queue_echo,
        .general_passthrough = queue_general_echo,
    };
    ble_only_start(&s_persistence, cfg, process_ble);
}
