#include "esp_log.h"
#include "sdkconfig.h"

#include "ai_earphones.h"
#include "ble_only_activation.h"
#include "ble_only_reports.h"
#include "ble_only_voice.h"
#include "iot_dp.h"
#include "tuya_ble_dp.h"
#include "tuya_ble_nimble.h"
#if CONFIG_BLE_ONLY_AUDIO
#include "microphone.h"
#endif

static const char *const TAG = "ble_only";
static ble_only_persistence_t s_persistence = {.schema = AI_EARPHONES_SCHEMA};
static ble_only_reports_t s_reports;
static ble_only_voice_t s_voice;
static bool s_status_seeded;

static void ensure_earphone_status(iot_client_t *client)
{
    if (!client) {
        s_status_seeded = false;
        return;
    }
    if (!s_status_seeded) {
        (void)ble_only_reports_set_status(&s_reports, client, AI_EARPHONES_LEFT_BATTERY_DPID, 100);
        (void)ble_only_reports_set_status(&s_reports, client, AI_EARPHONES_RIGHT_BATTERY_DPID, 100);
        (void)ble_only_reports_set_status(&s_reports, client, AI_EARPHONES_CASE_BATTERY_DPID, 100);
        iot_dp_value_t bt = {.type = IOT_DP_TYPE_ENUM,
                             .value.enum_index = AI_EARPHONES_BT_STATUS_CONNECTED};
        (void)iot_dp_set(client, AI_EARPHONES_BT_STATUS_DPID, &bt);
#if CONFIG_BLE_ONLY_AUDIO
        iot_dp_value_t vol = {0};
        if (iot_dp_get(client, AI_EARPHONES_VOLUME_DPID, &vol) == OPRT_OK &&
            vol.type == IOT_DP_TYPE_VALUE && vol.value.integer > 0) {
            microphone_set_volume(vol.value.integer);
        }
#endif
        s_status_seeded = true;
    }
}

static int on_dp_write(const uint8_t *tlv, size_t len, void *ctx)
{
    ble_only_persistence_t *p = ctx;
    bool changed;
    int rc = ble_only_voice_write(&s_voice, &s_reports, p->client, tlv, len, &changed);
    ble_only_log_write(tlv, len, rc);
    if (rc != OPRT_OK) return -1;
    tuya_ble_dp_tlv_t item;
    for (size_t pos = 0; tuya_ble_dp_next(tlv, len, &pos, &item) == 1;) {
        if (item.id == AI_EARPHONES_SWITCH_DPID && item.type == TUYA_BLE_DP_TYPE_BOOL) {
            ESP_LOGI(TAG, "DP 7 is %s", item.scalar.boolean ? "on" : "off");
        }
#if CONFIG_BLE_ONLY_AUDIO
        if (item.id == AI_EARPHONES_VOLUME_DPID && item.type == TUYA_BLE_DP_TYPE_VALUE) {
            microphone_set_volume((int)item.scalar.value);
            ESP_LOGI(TAG, "DP 5 speaker volume set to %ld", (long)item.scalar.value);
        }
#endif
    }
    if (changed) ble_only_mark_dp_changed(p);
    return 0;
}

static int on_dp_query(const uint8_t *ids, size_t count, void *ctx)
{
    iot_client_t *client = ((ble_only_persistence_t *)ctx)->client;
    ensure_earphone_status(client);
    return ble_only_reports_queue_query(&s_reports, client, ids, count);
}

static void process_ble(tuya_ble_prov_state_t *state)
{
    ensure_earphone_status(s_persistence.client);
#if CONFIG_BLE_ONLY_AUDIO
    microphone_poll(&s_voice, state, tuya_ble_nimble_subscribed());
#else
    /* Return a failure result for recording requests even on a board
     * without a microphone. Never echo or persist the command. */
    ble_only_voice_poll(&s_voice, state, tuya_ble_nimble_subscribed(), NULL);
#endif
    ble_only_reports_poll(&s_reports, s_persistence.client, state);
}

void app_main(void)
{
#if CONFIG_BLE_ONLY_AUDIO
    ble_only_audio_caps_t caps = microphone_init();
    s_voice.available = caps.capture;
    s_voice.play_available = caps.playback;
    s_voice.on_play = microphone_enqueue_playback;
    s_voice.on_play_reset = microphone_reset_playback;
#endif
    const tuya_ble_prov_cfg_ext_t cfg = {
        .dp_write = on_dp_write,
        .dp_query = on_dp_query,
        .dp_ctx = &s_persistence,
#if CONFIG_BLE_ONLY_AUDIO
        .voice_control = s_voice.available ? ble_only_voice_control : NULL,
        .voice_ctx = &s_voice,
        .voice_data = s_voice.play_available ? ble_only_voice_data : NULL,
        .voice_data_ctx = &s_voice,
#endif
    };
    ble_only_start_unbound(&s_persistence, cfg, process_ble);
}
