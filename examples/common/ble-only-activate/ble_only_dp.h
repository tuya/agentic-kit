#ifndef BLE_ONLY_DP_H
#define BLE_ONLY_DP_H

#include <string.h>

#include "iot_dp.h"
#include "tuya_ble_dp.h"

static const uint8_t BLE_DP_WIRE_TYPE[] = {
    [IOT_DP_TYPE_BOOL] = TUYA_BLE_DP_TYPE_BOOL,
    [IOT_DP_TYPE_VALUE] = TUYA_BLE_DP_TYPE_VALUE,
    [IOT_DP_TYPE_STRING] = TUYA_BLE_DP_TYPE_STRING,
    [IOT_DP_TYPE_ENUM] = TUYA_BLE_DP_TYPE_ENUM,
    [IOT_DP_TYPE_RAW] = TUYA_BLE_DP_TYPE_RAW,
};

static inline int ble_only_apply_dps(iot_client_t *client, const uint8_t *tlv, size_t len)
{
    if (!client || len > TUYA_BLE_RX_BUF_SIZE || tuya_ble_dp_validate(tlv, len)) {
        return OPRT_INVALID_PARAMETER;
    }
    uint8_t types[TUYA_BLE_RX_BUF_SIZE / 4];
    size_t count = 0;
    size_t string_bytes = 0;
    for (size_t pos = 0; pos < len;) {
        iot_dp_type_t schema_type;
        bool read_only;
        int rc = iot_dp_get_schema_info(client, tlv[pos], &schema_type, &read_only);
        if (rc != OPRT_OK) return rc;
        if (read_only) return OPRT_NOT_SUPPORTED;
        if (tlv[pos + 1] != BLE_DP_WIRE_TYPE[schema_type]) return OPRT_DP_TYPE_MISMATCH;
        size_t value_len = ((size_t)tlv[pos + 2] << 8) | tlv[pos + 3];
        types[count++] = (uint8_t)schema_type;
        if (schema_type == IOT_DP_TYPE_STRING) string_bytes += value_len + 1;
        pos += 4 + value_len;
    }

    const pal_t *pal = client->pal;
    iot_dp_write_t *writes = pal->malloc(count * sizeof(*writes) + string_bytes);
    if (!writes) return OPRT_MALLOC_FAILED;
    /* Strings need a terminator. RAW values can borrow the TLV until commit. */
    char *string = (char *)(writes + count);
    int rc = OPRT_OK;
    for (size_t i = 0, pos = 0; i < count; ++i) {
        size_t value_len = ((size_t)tlv[pos + 2] << 8) | tlv[pos + 3];
        const uint8_t *data = tlv + pos + 4;
        writes[i].dp_id = tlv[pos];
        iot_dp_value_t *value = &writes[i].value;
        value->type = (iot_dp_type_t)types[i];
        switch (value->type) {
        case IOT_DP_TYPE_BOOL:
            value->value.boolean = data[0] != 0;
            break;
        case IOT_DP_TYPE_VALUE:
        case IOT_DP_TYPE_ENUM: {
            uint32_t scalar = 0;
            for (size_t byte = 0; byte < value_len; ++byte) scalar = (scalar << 8) | data[byte];
            if (value->type == IOT_DP_TYPE_VALUE) {
                int64_t signed_value = scalar;
                if (scalar > INT32_MAX) signed_value -= INT64_C(0x100000000);
                value->value.integer = (int32_t)signed_value;
            } else {
                if (scalar > INT32_MAX) {
                    rc = OPRT_DP_VALUE_OUT_OF_RANGE;
                    goto done;
                }
                value->value.enum_index = (int32_t)scalar;
            }
            break;
        }
        case IOT_DP_TYPE_STRING:
            memcpy(string, data, value_len);
            string[value_len] = '\0';
            value->value.string = string;
            string += value_len + 1;
            break;
        case IOT_DP_TYPE_RAW:
            value->value.raw.data = data;
            value->value.raw.len = value_len;
            break;
        }
        pos += 4 + value_len;
    }
    rc = iot_client_apply_local_dp_values(client, writes, count);
done:
    pal->free(writes);
    return rc;
}

/* Pass NULL for tlv to check whether the DP fits without writing it. */
static inline size_t ble_only_encode_dp(uint8_t id, const iot_dp_value_t *dp,
                                        uint8_t *tlv, size_t cap)
{
    uint8_t scalar[4];
    const uint8_t *data = scalar;
    size_t len = sizeof(scalar);
    switch (dp->type) {
    case IOT_DP_TYPE_BOOL:
        len = 1;
        scalar[0] = dp->value.boolean;
        break;
    case IOT_DP_TYPE_ENUM:
        if (dp->value.enum_index < 0 || dp->value.enum_index > UINT8_MAX) return 0;
        len = 1;
        scalar[0] = (uint8_t)dp->value.enum_index;
        break;
    case IOT_DP_TYPE_VALUE: {
        uint32_t value = (uint32_t)dp->value.integer;
        scalar[0] = (uint8_t)(value >> 24);
        scalar[1] = (uint8_t)(value >> 16);
        scalar[2] = (uint8_t)(value >> 8);
        scalar[3] = (uint8_t)value;
        break;
    }
    case IOT_DP_TYPE_STRING:
        data = (const uint8_t *)dp->value.string;
        len = strlen(dp->value.string);
        break;
    case IOT_DP_TYPE_RAW:
        data = dp->value.raw.data;
        len = dp->value.raw.len;
        break;
    default:
        return 0;
    }

    if (cap < 4 || len > cap - 4 || len > UINT16_MAX) return 0;
    if (!tlv) return 4 + len;
    tlv[0] = id;
    tlv[1] = BLE_DP_WIRE_TYPE[dp->type];
    tlv[2] = (uint8_t)(len >> 8);
    tlv[3] = (uint8_t)len;
    if (len) memcpy(tlv + 4, data, len);
    return 4 + len;
}

#endif /* BLE_ONLY_DP_H */
