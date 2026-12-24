#include "ble_only_reports.h"

#include <stdio.h>
#include <string.h>

#include "ble_only_dp.h"
#include "log.h"

/* Reserve space for the report prefix, Frame, encryption and padding. */
enum { REPORT_TLV_CAPACITY = TUYA_BLE_TX_BUF_SIZE - 64 };

#if AGENTIC_KIT_LOG_LEVEL >= 3
enum { PREVIEW_BYTES = 32, PREVIEW_SIZE = 4 * PREVIEW_BYTES + 6 };

/* Keep each App-supplied value on one line without splitting UTF-8. */
static void preview_bytes(const tuya_ble_dp_tlv_t *item, char *out)
{
    static const char hex[] = "0123456789ABCDEF";
    bool string = item->type == TUYA_BLE_DP_TYPE_STRING;
    size_t n = item->len < PREVIEW_BYTES ? item->len : PREVIEW_BYTES;
    if (string) {
        while (n && n < item->len && (item->raw[n] & 0xc0) == 0x80) --n;
        *out++ = '"';
    }
    for (size_t i = 0; i < n; i++) {
        uint8_t c = item->raw[i];
        if (string && c >= 0x20 && c != 0x7f) {
            if (c == '"' || c == '\\') *out++ = '\\';
            *out++ = (char)c;
        } else {
            if (string) {
                *out++ = '\\';
                *out++ = 'x';
            }
            *out++ = hex[c >> 4];
            *out++ = hex[c & 15];
        }
    }
    if (n < item->len) {
        memcpy(out, "...", 3);
        out += 3;
    }
    if (string) *out++ = '"';
    *out = '\0';
}

static void log_dps(const char *operation, const uint8_t *tlv, size_t len)
{
    tuya_ble_dp_tlv_t item;
    for (size_t pos = 0; tuya_ble_dp_next(tlv, len, &pos, &item) == 1;) {
        char value[PREVIEW_SIZE];
        const char *type;
        switch (item.type) {
        case TUYA_BLE_DP_TYPE_BOOL:
            type = "BOOL";
            snprintf(value, sizeof(value), "%s", item.scalar.boolean ? "true" : "false");
            break;
        case TUYA_BLE_DP_TYPE_VALUE:
            type = "VALUE";
            snprintf(value, sizeof(value), "%ld", (long)item.scalar.value);
            break;
        case TUYA_BLE_DP_TYPE_ENUM:
            type = "ENUM";
            snprintf(value, sizeof(value), "%lu", (unsigned long)item.scalar.u32);
            break;
        case TUYA_BLE_DP_TYPE_BITMAP:
            type = "BITMAP";
            snprintf(value, sizeof(value), "0x%0*lX", 2 * item.len, (unsigned long)item.scalar.u32);
            break;
        case TUYA_BLE_DP_TYPE_STRING:
        case TUYA_BLE_DP_TYPE_RAW:
            type = item.type == TUYA_BLE_DP_TYPE_STRING ? "STRING" : "RAW";
            preview_bytes(&item, value);
            break;
        default:
            continue;
        }
        log_tag_info("ble_only", "DP %s id=%u type=%s len=%u value=%s",
                     operation, item.id, type, item.len, value);
    }
}
#else
#define log_dps(operation, tlv, len) ((void)(operation), (void)(tlv), (void)(len))
#endif

void ble_only_log_write(const uint8_t *tlv, size_t len, int result)
{
    log_dps(result == OPRT_OK ? "write accepted" : "write rejected", tlv, len);
#if AGENTIC_KIT_LOG_LEVEL >= 2
    if (result == OPRT_OK) return;
    const char *reason;
    switch (result) {
    case OPRT_DP_INVALID_ID: reason = "ID outside the writable registry"; break;
    case OPRT_DP_TYPE_MISMATCH: reason = "type mismatch"; break;
    case OPRT_DP_VALUE_OUT_OF_RANGE: reason = "value out of range"; break;
    case OPRT_NOT_SUPPORTED: reason = "read-only DP or busy recording control"; break;
    case OPRT_INVALID_PARAMETER: reason = "invalid batch or recording command"; break;
    case OPRT_MALLOC_FAILED: reason = "allocation failed"; break;
    default: reason = "local write failed"; break;
    }
    log_tag_warn("ble_only", "DP write batch rejected rc=%d (%s)", result, reason);
#endif
}

static void mark_dp(uint8_t *mask, unsigned id)
{
    mask[id / 8] |= (uint8_t)(1u << (id % 8));
}

void ble_only_reports_clear(ble_only_reports_t *reports)
{
    memset(reports->queries, 0, sizeof(reports->queries));
    memset(reports->writes, 0, sizeof(reports->writes));
}

int ble_only_reports_set_status(ble_only_reports_t *reports, iot_client_t *client,
                                uint8_t id, uint32_t value)
{
    if (!client || !id) return OPRT_INVALID_PARAMETER;
    if (id == reports->bitmap_id) {
        if (!reports->bitmap_bits || reports->bitmap_bits > 8 ||
            (value >> reports->bitmap_bits)) return OPRT_DP_VALUE_OUT_OF_RANGE;
        reports->bitmap_value = (uint8_t)value;
    } else {
        iot_dp_value_t dp = {0};
        bool read_only;
        int rc = iot_dp_get_schema_info(client, id, &dp.type, &read_only);
        if (rc != OPRT_OK) return rc;
        if (!read_only) return OPRT_NOT_SUPPORTED;
        if (value > INT32_MAX) return OPRT_DP_VALUE_OUT_OF_RANGE;
        if (dp.type == IOT_DP_TYPE_ENUM) dp.value.enum_index = (int32_t)value;
        else if (dp.type == IOT_DP_TYPE_VALUE) dp.value.integer = (int32_t)value;
        else return OPRT_DP_TYPE_MISMATCH;
        rc = iot_dp_set(client, id, &dp);
        if (rc != OPRT_OK) return rc;
    }
    mark_dp(reports->measured, id);
    mark_dp(reports->writes, id);
    return OPRT_OK;
}

static size_t encode(const ble_only_reports_t *reports, iot_client_t *client,
                     uint8_t id, uint8_t *tlv, size_t cap)
{
    if (id == reports->bitmap_id) {
        const uint8_t bitmap[] = {id, TUYA_BLE_DP_TYPE_BITMAP, 0, 1, reports->bitmap_value};
        if (cap < sizeof(bitmap)) return 0;
        if (tlv) memcpy(tlv, bitmap, sizeof(bitmap));
        return sizeof(bitmap);
    }
    iot_dp_value_t value;
    if (iot_dp_get(client, id, &value) != OPRT_OK) return 0;
    return ble_only_encode_dp(id, &value, tlv, cap);
}

int ble_only_reports_apply_write(ble_only_reports_t *reports, iot_client_t *client,
                                 const uint8_t *tlv, size_t len)
{
    int rc = ble_only_apply_dps(client, tlv, len);
    if (rc != OPRT_OK) return rc;
    tuya_ble_dp_tlv_t item;
    for (size_t pos = 0; tuya_ble_dp_next(tlv, len, &pos, &item) == 1;) {
        mark_dp(reports->writes, item.id);
    }
    return OPRT_OK;
}

int ble_only_reports_queue_query(ble_only_reports_t *reports, iot_client_t *client,
                                 const uint8_t *ids, size_t count)
{
    if (!client || (count && !ids)) {
        log_tag_warn("ble_only", "DP query rejected (missing client or IDs)");
        return -1;
    }
    if (!count) log_tag_info("ble_only", "DP query all");
    uint8_t requested[BLE_ONLY_DP_MASK_SIZE] = {0};
    size_t candidates = count ? count : UINT8_MAX;
    for (size_t i = 0; i < candidates; i++) {
        uint8_t id = count ? ids[i] : (uint8_t)(i + 1);
        if (count) log_tag_info("ble_only", "DP query id=%u", id);
        bool read_only = true;
        iot_dp_type_t type;
        if (!id || (id != reports->bitmap_id &&
                    iot_dp_get_schema_info(client, id, &type, &read_only) != OPRT_OK)) {
            if (count) {
                log_tag_warn("ble_only", "DP query rejected id=%u (unknown ID)", id);
                return -1;
            }
            continue;
        }
        if (read_only && !(reports->measured[id / 8] & (1u << (id % 8)))) {
            if (count) log_tag_info("ble_only", "DP query skipped id=%u (no measurement)", id);
            continue;
        }
        if (!encode(reports, client, id, NULL, REPORT_TLV_CAPACITY)) {
            log_tag_warn("ble_only", "DP query cannot encode id=%u", id);
            if (count) return -1;
            continue;
        }
        mark_dp(requested, id);
    }
    for (size_t i = 0; i < sizeof(requested); i++) reports->queries[i] |= requested[i];
    return 0;
}

static void send_batch(ble_only_reports_t *reports, tuya_ble_prov_state_t *state, iot_client_t *client,
                       uint8_t *pending, bool query)
{
    uint8_t tlv[REPORT_TLV_CAPACITY];
    uint8_t sent[BLE_ONLY_DP_MASK_SIZE] = {0};
    size_t len = 0;
    for (unsigned id = 1; id <= UINT8_MAX; id++) {
        uint8_t bit = (uint8_t)(1u << (id % 8));
        if (!(pending[id / 8] & bit)) continue;
        size_t encoded = encode(reports, client, (uint8_t)id, tlv + len, sizeof(tlv) - len);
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
        log_dps(query ? "query reply queued" : "report queued", tlv, len);
        for (size_t i = 0; i < sizeof(sent); i++) pending[i] &= (uint8_t)~sent[i];
    }
}

static bool sync_session(ble_only_reports_t *reports, const tuya_ble_prov_state_t *state)
{
    if (reports->connection_generation != state->connection_generation) {
        ble_only_reports_clear(reports);
        reports->connection_generation = state->connection_generation;
    }
    return tuya_ble_prov_is_bound_session_ready(state);
}

void ble_only_reports_poll(ble_only_reports_t *reports, iot_client_t *client,
                           tuya_ble_prov_state_t *state)
{
    if (!client) {
        ble_only_reports_clear(reports);
        memset(reports->measured, 0, sizeof(reports->measured));
        reports->connection_generation = state->connection_generation;
        return;
    }
    if (!sync_session(reports, state)) return;
    send_batch(reports, state, client, reports->queries, true);
    /* A fatal notification failure can close the session during a send. */
    if (sync_session(reports, state)) send_batch(reports, state, client, reports->writes, false);
    sync_session(reports, state);
}
