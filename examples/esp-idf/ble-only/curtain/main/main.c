#include "esp_log.h"

#include "ble_only_activation.h"
#include "ble_only_reports.h"
#include "curtain.h"
#include "tuya_ble_dp.h"

static ble_only_persistence_t s_persistence = {
    .schema = CURTAIN_SCHEMA, .initial_dp_state = CURTAIN_INITIAL_STATE,
};
static ble_only_reports_t s_reports = {
    .bitmap_id = CURTAIN_FAULT_DP, .bitmap_bits = CURTAIN_FAULT_BITS,
};

static int on_dp_write(const uint8_t *tlv, size_t len, void *ctx)
{
    ble_only_persistence_t *p = ctx;
    int rc = ble_only_reports_apply_write(&s_reports, p->client, tlv, len);
    ble_only_log_write(tlv, len, rc);
    if (rc != OPRT_OK) return -1;
    ble_only_mark_dp_changed(p);
    /* Dispatch actuator commands only after the entire batch was accepted. */
    tuya_ble_dp_tlv_t item;
    for (size_t pos = 0; tuya_ble_dp_next(tlv, len, &pos, &item) == 1;) {
        if (item.id == 1 || item.id == 109) {
            ESP_LOGI("curtain", "Control DP %u, enum %u", item.id, (unsigned)item.scalar.u32);
        } else if (item.id == 2) {
            ESP_LOGI("curtain", "Target position %d%%", (int)item.scalar.value);
        }
    }
    return 0;
}

static int on_dp_query(const uint8_t *ids, size_t count, void *ctx)
{
    ble_only_persistence_t *p = ctx;
    return ble_only_reports_queue_query(&s_reports, p->client, ids, count);
}

static void process_ble(tuya_ble_prov_state_t *state)
{
    /* Drain board measurements here with ble_only_reports_set_status().
     * The target position is never a measurement of the actual position. */
    ble_only_reports_poll(&s_reports, s_persistence.client, state);
}

void app_main(void)
{
    const tuya_ble_prov_cfg_ext_t cfg = {
        .dp_write = on_dp_write,
        .dp_query = on_dp_query,
        .dp_ctx = &s_persistence,
    };
    ble_only_start(&s_persistence, cfg, process_ble);
}
