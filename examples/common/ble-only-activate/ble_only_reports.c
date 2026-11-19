#include "ble_only_reports.h"

#include <string.h>

#include "ble_only_dp.h"
#include "log.h"

/* Reserve space for the report prefix, Frame, encryption and padding. */
enum { REPORT_TLV_CAPACITY = TUYA_BLE_TX_BUF_SIZE - 64 };

static void mark_dp(uint8_t *mask, unsigned id)
{
    mask[id / 8] |= (uint8_t)(1u << (id % 8));
}

void ble_only_reports_clear(ble_only_reports_t *reports)
{
    memset(reports->queries, 0, sizeof(reports->queries));
    memset(reports->writes, 0, sizeof(reports->writes));
}

int ble_only_reports_apply_write(ble_only_reports_t *reports, iot_client_t *client,
                                 const uint8_t *tlv, size_t len)
{
    int rc = ble_only_apply_dps(client, tlv, len);
    if (rc != OPRT_OK) return rc;
    for (size_t pos = 0; pos < len;) {
        mark_dp(reports->writes, tlv[pos]);
        pos += 4 + ((size_t)tlv[pos + 2] << 8) + tlv[pos + 3];
    }
    return OPRT_OK;
}

int ble_only_reports_queue_query(ble_only_reports_t *reports, iot_client_t *client,
                                 const uint8_t *ids, size_t count)
{
    if (!client) return -1;
    uint8_t requested[BLE_ONLY_DP_MASK_SIZE] = {0};
    size_t candidates = count ? count : UINT8_MAX;
    for (size_t i = 0; i < candidates; i++) {
        uint8_t id = count ? ids[i] : (uint8_t)(i + 1);
        iot_dp_value_t value;
        if (iot_dp_get(client, id, &value) != OPRT_OK ||
            !ble_only_encode_dp(id, &value, NULL, REPORT_TLV_CAPACITY)) {
            if (count) return -1;
            continue;
        }
        mark_dp(requested, id);
    }
    for (size_t i = 0; i < sizeof(requested); i++) reports->queries[i] |= requested[i];
    return 0;
}

static void send_batch(tuya_ble_prov_state_t *state, iot_client_t *client,
                       uint8_t *pending, bool query)
{
    uint8_t tlv[REPORT_TLV_CAPACITY];
    uint8_t sent[BLE_ONLY_DP_MASK_SIZE] = {0};
    size_t len = 0;
    for (unsigned id = 1; id <= UINT8_MAX; id++) {
        uint8_t bit = (uint8_t)(1u << (id % 8));
        if (!(pending[id / 8] & bit)) continue;
        iot_dp_value_t value;
        if (iot_dp_get(client, (uint8_t)id, &value) != OPRT_OK) {
            pending[id / 8] &= (uint8_t)~bit;
            continue;
        }
        size_t encoded = ble_only_encode_dp((uint8_t)id, &value, tlv + len, sizeof(tlv) - len);
        if (!encoded) {
            if (len) break;
            log_tag_warn("ble_only", "DP %u cannot fit in a BLE report", id);
            pending[id / 8] &= (uint8_t)~bit;
            continue;
        }
        len += encoded;
        sent[id / 8] |= bit;
    }
    /* The BLE transport owns the batch once accepted, even while GATT is busy. */
    if (len && tuya_ble_dp_report_to(state, tlv, len, query, TUYA_BLE_DP_REPORT_PANEL_ONLY) == 0) {
        for (size_t i = 0; i < sizeof(sent); i++) pending[i] &= (uint8_t)~sent[i];
    }
}

static bool sync_session(ble_only_reports_t *reports, const tuya_ble_prov_state_t *state)
{
    if (reports->connection_generation != state->connection_generation) {
        ble_only_reports_clear(reports);
        reports->connection_generation = state->connection_generation;
    }
    return state->authenticated && state->paired && state->handshake_bound &&
           state->cfg.local_key && !state->unbind_pending;
}

void ble_only_reports_poll(ble_only_reports_t *reports, iot_client_t *client,
                           tuya_ble_prov_state_t *state)
{
    if (!sync_session(reports, state) || !client) return;
    send_batch(state, client, reports->queries, true);
    /* A fatal notification failure can close the session during a send. */
    if (sync_session(reports, state)) send_batch(state, client, reports->writes, false);
    sync_session(reports, state);
}
