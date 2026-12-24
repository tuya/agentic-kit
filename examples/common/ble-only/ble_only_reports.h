#ifndef BLE_ONLY_REPORTS_H
#define BLE_ONLY_REPORTS_H

#include "iot_client.h"
#include "tuya_ble_prov.h"

enum { BLE_ONLY_DP_MASK_SIZE = (UINT8_MAX + 1) / 8 };

typedef struct {
    uint8_t queries[BLE_ONLY_DP_MASK_SIZE];
    uint8_t writes[BLE_ONLY_DP_MASK_SIZE];
    uint32_t connection_generation;
    /* Read-only registry defaults are not measurements. Optional bitmap
     * metadata describes a single read-only status outside the registry. */
    uint8_t measured[BLE_ONLY_DP_MASK_SIZE];
    uint8_t bitmap_id, bitmap_bits, bitmap_value;
} ble_only_reports_t;

/* Zero-initialize and keep this state on the same owner as BLE and the local
 * IoT client. Poll after each incoming write so session changes are observed
 * before the next command, and periodically to retry reports. */
void ble_only_reports_poll(ble_only_reports_t *reports, iot_client_t *client,
                           tuya_ble_prov_state_t *state);
void ble_only_reports_clear(ble_only_reports_t *reports);
/* Log the original App batch once, including transient recording commands. */
void ble_only_log_write(const uint8_t *tlv, size_t len, int result);
/* Call on the BLE owner for a measured value, enum index or fault bitmap. */
int ble_only_reports_set_status(ble_only_reports_t *reports, iot_client_t *client,
                                uint8_t id, uint32_t value);
int ble_only_reports_apply_write(ble_only_reports_t *reports, iot_client_t *client,
                                 const uint8_t *tlv, size_t len);
int ble_only_reports_queue_query(ble_only_reports_t *reports, iot_client_t *client,
                                 const uint8_t *ids, size_t count);

#endif /* BLE_ONLY_REPORTS_H */
