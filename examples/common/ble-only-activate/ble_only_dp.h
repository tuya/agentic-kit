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
    for (size_t pos = 0; pos < len;) {
        iot_dp_type_t schema_type;
        bool read_only;
        int rc = iot_dp_get_schema_info(client, tlv[pos], &schema_type, &read_only);
        if (rc != OPRT_OK) return rc;
        if (read_only) return OPRT_NOT_SUPPORTED;
        if (tlv[pos + 1] != BLE_DP_WIRE_TYPE[schema_type]) return OPRT_DP_TYPE_MISMATCH;
        pos += 4 + ((size_t)tlv[pos + 2] << 8) + tlv[pos + 3];
    }

    /* A four-byte TLV can require up to seven key characters and each
     * string byte can require six JSON characters. Include braces and NUL. */
    size_t cap = 6 * len + 3;
    char *json = client->pal->malloc(cap);
    if (!json) return OPRT_MALLOC_FAILED;
    size_t written;
    int rc = OPRT_INVALID_PARAMETER;
    if (tuya_ble_dp_to_json(tlv, len, json, cap, &written) == 0) {
        rc = iot_client_apply_local_dps(client, json, written);
    }
    client->pal->free(json);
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
