#include "tuya_ble_dp.h"
#include "tuya_ble_internal.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#define DP_REPORT_PREFIX   7
#define DP_TIME_PREFIX     5
#define DP_FRAME_OVERHEAD  14
#define DP_PACKET_OVERHEAD 17

static uint16_t read_u16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t read_unsigned(const uint8_t *p, size_t len)
{
    uint32_t value = 0;
    for (size_t i = 0; i < len; i++) value = (value << 8) | p[i];
    return value;
}

static void write_u32(uint8_t *p, uint32_t value)
{
    p[0] = (uint8_t)(value >> 24);
    p[1] = (uint8_t)(value >> 16);
    p[2] = (uint8_t)(value >> 8);
    p[3] = (uint8_t)value;
}

static int utf8_without_nul(const uint8_t *p, size_t len)
{
    for (size_t i = 0; i < len;) {
        unsigned first = p[i++];
        if (first == 0) return -1;
        if (first < 0x80) continue;

        size_t continuation;
        unsigned low = 0x80, high = 0xbf;
        if (first >= 0xc2 && first <= 0xdf) {
            continuation = 1;
        } else if (first >= 0xe0 && first <= 0xef) {
            continuation = 2;
            if (first == 0xe0) low = 0xa0;
            if (first == 0xed) high = 0x9f;
        } else if (first >= 0xf0 && first <= 0xf4) {
            continuation = 3;
            if (first == 0xf0) low = 0x90;
            if (first == 0xf4) high = 0x8f;
        } else {
            return -1;
        }
        if (len - i < continuation || p[i] < low || p[i] > high) return -1;
        i++;
        while (--continuation) {
            if (p[i] < 0x80 || p[i] > 0xbf) return -1;
            i++;
        }
    }
    return 0;
}

static bool mark_dp_id_seen(uint8_t *seen, uint8_t id)
{
    uint8_t bit = (uint8_t)(1u << (id % 8));
    if (!id || (seen[id / 8] & bit)) return false;
    seen[id / 8] |= bit;
    return true;
}

int tuya_ble_dp_next(const uint8_t *tlv, size_t len, size_t *offset,
                     tuya_ble_dp_tlv_t *out)
{
    if (!tlv || !offset || !out || *offset > len) return -1;
    if (*offset == len) return 0;
    if (len - *offset < 4) return -1;

    uint8_t id = tlv[*offset];
    uint8_t type = tlv[*offset + 1];
    size_t value_len = read_u16(tlv + *offset + 2);
    if (!id || value_len > len - *offset - 4) return -1;

    const uint8_t *raw = tlv + *offset + 4;
    memset(out, 0, sizeof(*out));
    out->id = id;
    out->type = type;
    out->len = (uint16_t)value_len;
    out->raw = raw;

    switch (type) {
    case TUYA_BLE_DP_TYPE_RAW:
    case TUYA_BLE_DP_TYPE_STRING:
        break;
    case TUYA_BLE_DP_TYPE_BOOL:
        if (value_len != 1 || raw[0] > 1) return -1;
        out->scalar.boolean = raw[0] != 0;
        break;
    case TUYA_BLE_DP_TYPE_VALUE: {
        if (value_len != 4) return -1;
        uint32_t scalar = read_unsigned(raw, 4);
        /* Avoid an implementation-defined uint32_t -> int32_t cast. */
        int64_t signed_value = scalar;
        if (scalar & UINT32_C(0x80000000)) signed_value -= INT64_C(0x100000000);
        out->scalar.value = (int32_t)signed_value;
        break;
    }
    case TUYA_BLE_DP_TYPE_ENUM:
    case TUYA_BLE_DP_TYPE_BITMAP:
        if (value_len != 1 && value_len != 2 && value_len != 4) return -1;
        out->scalar.u32 = read_unsigned(raw, value_len);
        break;
    default:
        return -1;
    }

    *offset += 4 + value_len;
    return 1;
}

int tuya_ble_dp_validate(const uint8_t *tlv, size_t len)
{
    uint8_t seen[32] = {0};
    if (!tlv || !len) return -1;

    size_t offset = 0;
    tuya_ble_dp_tlv_t item;
    int step;
    while ((step = tuya_ble_dp_next(tlv, len, &offset, &item)) == 1) {
        if (!mark_dp_id_seen(seen, item.id)) return -1;
        if (item.type == TUYA_BLE_DP_TYPE_STRING &&
            utf8_without_nul(item.raw, item.len)) return -1;
    }
    return step == 0 ? 0 : -1;
}

typedef struct {
    char *out;
    size_t cap;
    size_t used;
} json_writer_t;

static int append(json_writer_t *writer, const char *text, size_t len)
{
    if (len >= writer->cap - writer->used) return -1;
    memcpy(writer->out + writer->used, text, len);
    writer->used += len;
    writer->out[writer->used] = '\0';
    return 0;
}

static int append_string(json_writer_t *writer, const uint8_t *value, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    if (append(writer, "\"", 1)) return -1;
    for (size_t i = 0; i < len; i++) {
        unsigned c = value[i];
        if (c == '"' || c == '\\') {
            char escaped[2] = {'\\', (char)c};
            if (append(writer, escaped, sizeof(escaped))) return -1;
        } else if (c < 0x20) {
            char escaped[6] = {'\\', 'u', '0', '0', hex[c >> 4], hex[c & 15]};
            if (append(writer, escaped, sizeof(escaped))) return -1;
        } else {
            char byte = (char)c;
            if (append(writer, &byte, 1)) return -1;
        }
    }
    return append(writer, "\"", 1);
}

static int append_base64(json_writer_t *writer, const uint8_t *value, size_t len)
{
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    if (append(writer, "\"", 1)) return -1;
    for (size_t i = 0; i < len;) {
        size_t remaining = len - i;
        unsigned a = value[i++];
        unsigned b = remaining > 1 ? value[i++] : 0;
        unsigned c = remaining > 2 ? value[i++] : 0;
        char group[4] = {
            alphabet[a >> 2], alphabet[((a & 3) << 4) | (b >> 4)],
            remaining > 1 ? alphabet[((b & 15) << 2) | (c >> 6)] : '=',
            remaining > 2 ? alphabet[c & 63] : '='
        };
        if (append(writer, group, sizeof(group))) return -1;
    }
    return append(writer, "\"", 1);
}

int tuya_ble_dp_to_json(const uint8_t *tlv, size_t len,
                        char *out, size_t cap, size_t *written)
{
    if (written) *written = 0;
    if (out && cap) out[0] = '\0';
    if (!out || !cap || !written || tuya_ble_dp_validate(tlv, len)) return -1;

    json_writer_t writer = {.out = out, .cap = cap};
    if (append(&writer, "{", 1)) goto fail;
    size_t offset = 0;
    tuya_ble_dp_tlv_t item;
    for (bool first = true; tuya_ble_dp_next(tlv, len, &offset, &item) == 1; first = false) {
        char key[8];
        int count = snprintf(key, sizeof(key), "%s\"%u\":", first ? "" : ",", item.id);
        if (count < 0 || (size_t)count >= sizeof(key) ||
            append(&writer, key, (size_t)count)) goto fail;

        if (item.type == TUYA_BLE_DP_TYPE_RAW) {
            if (append_base64(&writer, item.raw, item.len)) goto fail;
        } else if (item.type == TUYA_BLE_DP_TYPE_STRING) {
            if (append_string(&writer, item.raw, item.len)) goto fail;
        } else if (item.type == TUYA_BLE_DP_TYPE_BOOL) {
            const char *boolean = item.scalar.boolean ? "true" : "false";
            if (append(&writer, boolean, item.scalar.boolean ? 4 : 5)) goto fail;
        } else {
            char number[16];
            if (item.type == TUYA_BLE_DP_TYPE_VALUE) {
                count = snprintf(number, sizeof(number), "%" PRId32, item.scalar.value);
            } else {
                count = snprintf(number, sizeof(number), "%" PRIu32, item.scalar.u32);
            }
            if (count < 0 || (size_t)count >= sizeof(number) ||
                append(&writer, number, (size_t)count)) goto fail;
        }
    }
    if (append(&writer, "}", 1)) goto fail;
    *written = writer.used;
    return 0;

fail:
    out[0] = '\0';
    return -1;
}

/* Dual-mode products can obtain their schema through Cloud Activation. */
static bool dp_enabled(const tuya_ble_prov_state_t *state)
{
    return state->cfg.comm_ability != TUYA_BLE_COMM_ABILITY_BLE ||
           (state->cfg.schema && state->cfg.schema[0]);
}

static int report(tuya_ble_prov_state_t *state, const uint8_t *tlv, size_t len,
                   bool with_time, uint32_t utc_seconds, bool query_response,
                   tuya_ble_dp_report_target_t target)
{
    uint8_t payload[TUYA_BLE_TX_BUF_SIZE];
    size_t prefix = DP_REPORT_PREFIX + (with_time ? DP_TIME_PREFIX : 0);
    size_t plaintext_cap = ((TUYA_BLE_TX_BUF_SIZE - DP_PACKET_OVERHEAD) / 16) * 16;
    if (target != TUYA_BLE_DP_REPORT_CLOUD_AND_PANEL && target != TUYA_BLE_DP_REPORT_PANEL_ONLY)
        return -1;
    if (!tuya_ble_prov_is_bound_session_ready(state)) {
        TUYA_BLE_HAL_LOGW("[DP] report dropped: not authorized (paired=%d authed=%d)",
                          state ? state->paired : 0, state ? state->authenticated : 0);
        return -1;
    }
    if (!dp_enabled(state)) {
        TUYA_BLE_HAL_LOGW("[DP] report dropped: no product schema");
        return -1;
    }
    if (state->dp_report_sn == UINT32_MAX) {
        TUYA_BLE_HAL_LOGW("[DP] report dropped: report SN exhausted");
        return -1;
    }
    if (len > plaintext_cap - DP_FRAME_OVERHEAD - prefix) {
        TUYA_BLE_HAL_LOGW("[DP] report dropped: %u-byte TLV over %u cap", (unsigned)len,
                          (unsigned)(plaintext_cap - DP_FRAME_OVERHEAD - prefix));
        return -1;
    }
    if (tuya_ble_dp_validate(tlv, len)) {
        TUYA_BLE_HAL_LOGW("[DP] report dropped: TLV invalid");
        return -1;
    }

    uint32_t report_sn = state->dp_report_sn + 1;
    payload[0] = 0; /* DP protocol version. */
    write_u32(payload + 1, report_sn);
    payload[5] = query_response ? 1 : 0;
    payload[6] = (uint8_t)target;
    if (with_time) {
        payload[7] = 1; /* Unix UTC seconds, not a monotonic timestamp. */
        write_u32(payload + 8, utc_seconds);
    }
    memcpy(payload + prefix, tlv, len);
    int rc = tuya_ble_prov_send_report_frame(state,
                                            with_time ? TUYA_BLE_CMD_DP_REPORT_TIME : TUYA_BLE_CMD_DP_REPORT,
                                            payload, (uint16_t)(prefix + len));
    if (!rc) {
        state->dp_report_sn = report_sn;
        TUYA_BLE_HAL_LOGD("[DP] report sent: cmd=0x%04X sn=%lu tlv=%u bytes%s",
                          with_time ? TUYA_BLE_CMD_DP_REPORT_TIME : TUYA_BLE_CMD_DP_REPORT,
                          (unsigned long)report_sn, (unsigned)len,
                          query_response ? " (query response)" : "");
    }
    return rc == 0 ? 0 : -1;
}

int tuya_ble_dp_report(tuya_ble_prov_state_t *state,
                       const uint8_t *tlv, size_t len, bool query_response)
{
    return tuya_ble_dp_report_to(state, tlv, len, query_response, TUYA_BLE_DP_REPORT_CLOUD_AND_PANEL);
}

int tuya_ble_dp_report_with_time(tuya_ble_prov_state_t *state,
                                 const uint8_t *tlv, size_t len,
                                 uint32_t utc_seconds, bool query_response)
{
    return tuya_ble_dp_report_with_time_to(state, tlv, len, utc_seconds, query_response,
                                           TUYA_BLE_DP_REPORT_CLOUD_AND_PANEL);
}

int tuya_ble_dp_report_to(tuya_ble_prov_state_t *state, const uint8_t *tlv, size_t len,
                          bool query_response, tuya_ble_dp_report_target_t target)
{
    return report(state, tlv, len, false, 0, query_response, target);
}

int tuya_ble_dp_report_with_time_to(tuya_ble_prov_state_t *state, const uint8_t *tlv, size_t len,
                                    uint32_t utc_seconds, bool query_response,
                                    tuya_ble_dp_report_target_t target)
{
    return report(state, tlv, len, true, utc_seconds, query_response, target);
}

static int query_ids_valid(const uint8_t *ids, size_t count)
{
    uint8_t seen[32] = {0};
    if (count > UINT8_MAX || (count && !ids)) return -1;
    for (size_t i = 0; i < count; i++) {
        if (!mark_dp_id_seen(seen, ids[i])) return -1;
    }
    return 0;
}

int tuya_ble_dp_on_frame(tuya_ble_prov_state_t *state, uint16_t cmd,
                         const uint8_t *data, uint16_t len)
{
    if (!tuya_ble_prov_is_bound_session_ready(state) || (len && !data)) {
        TUYA_BLE_HAL_LOGW("[DP] cmd=0x%04X len=%u dropped: %s", cmd, (unsigned)len,
                          state == NULL ? "null state"
                          : !state->authenticated || !state->paired ? "not authorized"
                          : "null data");
        return -1;
    }
    if (cmd == TUYA_BLE_CMD_DP_REPORT || cmd == TUYA_BLE_CMD_DP_REPORT_TIME) return 0;
    /* Do not admit application work if its immediate ACK has no queue slot. */
    if (state->tx_count >= TUYA_BLE_TX_QUEUE_DEPTH || state->sn == UINT32_MAX ||
        !state->cfg.send_fn) {
        TUYA_BLE_HAL_LOGW("[DP] cmd=0x%04X dropped: tx queue full (%u/%d) or SN exhausted",
                          cmd, (unsigned)state->tx_count, TUYA_BLE_TX_QUEUE_DEPTH);
        return -1;
    }
    if (cmd == TUYA_BLE_CMD_DP_WRITE) {
        if (len < 5) {
            TUYA_BLE_HAL_LOGW("[DP] write too short: %u bytes", (unsigned)len);
            return -1;
        }
        TUYA_BLE_HAL_LOGD("[DP] write: pkt_ver=%u sn=%lu, %u-byte TLV",
                          data[0], (unsigned long)read_unsigned(data + 1, 4),
                          (unsigned)(len - 5));
        TUYA_BLE_HAL_HEXDUMP(data + 5, len - 5 > 32 ? 32 : len - 5);
        uint8_t response[6];
        memcpy(response, data, 5);
        response[5] = 1;
        if (!dp_enabled(state)) {
            TUYA_BLE_HAL_LOGW("[DP] write rejected: no product schema");
        } else if (data[0] != 0) {
            TUYA_BLE_HAL_LOGW("[DP] write rejected: pkt_ver=%u unsupported", data[0]);
        } else if (tuya_ble_dp_validate(data + 5, len - 5)) {
            TUYA_BLE_HAL_LOGW("[DP] write rejected: TLV invalid");
        } else if (!state->cfg.dp_write) {
            TUYA_BLE_HAL_LOGW("[DP] write rejected: no dp_write callback configured");
        } else if (state->cfg.dp_write(data + 5, len - 5, state->cfg.dp_ctx) == 0) {
            response[5] = 0;
        } else {
            TUYA_BLE_HAL_LOGW("[DP] write rejected: dp_write callback declined");
        }
        TUYA_BLE_HAL_LOGD("[DP] write ACK: ret=%u (0 = accepted)", response[5]);
        return tuya_ble_prov_send_frame(state, cmd, response, sizeof(response),
                                         TUYA_BLE_ENCRYPTION_MODE_KEY_15);
    }
    if (cmd == TUYA_BLE_CMD_DP_QUERY) {
        TUYA_BLE_HAL_LOGD("[DP] query: %u id(s) (0 bytes = all)", (unsigned)len);
        if (len) TUYA_BLE_HAL_HEXDUMP(data, len > 32 ? 32 : len);
        uint8_t response = 1;
        if (!dp_enabled(state)) {
            TUYA_BLE_HAL_LOGW("[DP] query rejected: no product schema");
        } else if (query_ids_valid(data, len)) {
            TUYA_BLE_HAL_LOGW("[DP] query rejected: invalid/duplicate id list");
        } else if (!state->cfg.dp_query) {
            TUYA_BLE_HAL_LOGW("[DP] query rejected: no dp_query callback configured");
        } else if (state->cfg.dp_query(data, len, state->cfg.dp_ctx) == 0) {
            response = 0;
        }
        TUYA_BLE_HAL_LOGD("[DP] query ACK: ret=%u (0 = accepted)", response);
        return tuya_ble_prov_send_frame(state, cmd, &response, 1,
                                         TUYA_BLE_ENCRYPTION_MODE_KEY_15);
    }
    TUYA_BLE_HAL_LOGW("[DP] unhandled cmd=0x%04X len=%u", cmd, (unsigned)len);
    return -1;
}
