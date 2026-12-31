#ifndef TUYA_BLE_DP_H
#define TUYA_BLE_DP_H

#include "tuya_ble_prov.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Each DP TLV is [id:1][type:1][length:2, big-endian][value:length].
 * IDs are nonzero and unique within one batch. Multi-byte scalars are
 * big-endian. A value is signed int32; enums and bitmaps are unsigned. */
#define TUYA_BLE_DP_TYPE_RAW    0
#define TUYA_BLE_DP_TYPE_BOOL   1
#define TUYA_BLE_DP_TYPE_VALUE  2
#define TUYA_BLE_DP_TYPE_STRING 3
#define TUYA_BLE_DP_TYPE_ENUM   4
#define TUYA_BLE_DP_TYPE_BITMAP 5

/* Decoded DP TLV entry returned by tuya_ble_dp_next(). raw borrows the caller's
 * TLV buffer for the lifetime of that buffer. */
typedef struct {
    uint8_t id;
    uint8_t type;
    uint16_t len;
    const uint8_t *raw;
    union {
        bool boolean;
        int32_t value;
        uint32_t u32; /* enum or bitmap */
    } scalar;
} tuya_ble_dp_tlv_t;

/* Decode the next entry from a TLV buffer at *offset and advance *offset past
 * it. Checks entry framing, non-zero ID, and scalar byte lengths (big-endian;
 * signed two's-complement int32 for TUYA_BLE_DP_TYPE_VALUE). Call
 * tuya_ble_dp_validate() first to enforce batch-wide uniqueness and UTF-8.
 * Returns 1 when an entry is decoded, 0 at end of buffer, or -1 if malformed. */
int tuya_ble_dp_next(const uint8_t *tlv, size_t len, size_t *offset,
                     tuya_ble_dp_tlv_t *out);

/* Validate a complete, nonempty batch before accepting any of its DPs.
 * Strings must be valid UTF-8 without embedded NUL. Empty raw/string values
 * are supported. Returns 0 on success, -1 on invalid input. */
int tuya_ble_dp_validate(const uint8_t *tlv, size_t len);

/* Convert a validated batch to a bare JSON object, for example
 * {"1":true,"2":-3}. Raw bytes use base64. Enums and bitmaps use numbers.
 *
 * No allocation occurs. cap includes the trailing NUL; written excludes it.
 * On failure, written is zero and out[0] is NUL when out/cap permit it.
 * Copy or queue requests to the application owner before applying DP writes. */
int tuya_ble_dp_to_json(const uint8_t *tlv, size_t len,
                        char *out, size_t cap, size_t *written);

/* Explicitly report DP TLVs on an authenticated bound-device connection.
 * query_response selects type 1 (query response); false selects type 0
 * (application-initiated report). These calls do not publish to MQTT or
 * mutate IoT DP state. Call only on the BLE owner context, outside callbacks.
 * An accepted write/query ACK does not automatically send a report.
 *
 * Returns 0 after the bounded TX queue accepts the Packet, TUYA_BLE_SEND_BUSY
 * while that queue is full (retry later; nothing is consumed), -1 for invalid
 * TLVs, absent authorization, exhausted counters, insufficient capacity or
 * send failure.
 * The report sequence is independent of the Frame SN. */
int tuya_ble_dp_report(tuya_ble_prov_state_t *state,
                       const uint8_t *tlv, size_t len, bool query_response);
int tuya_ble_dp_report_with_time(tuya_ble_prov_state_t *state,
                                 const uint8_t *tlv, size_t len,
                                 uint32_t utc_seconds, bool query_response);

typedef enum {
    TUYA_BLE_DP_REPORT_CLOUD_AND_PANEL = 0,
    TUYA_BLE_DP_REPORT_PANEL_ONLY = 2,
} tuya_ble_dp_report_target_t;

/* Select whether the App should forward the report to the cloud. The
 * existing report functions use TUYA_BLE_DP_REPORT_CLOUD_AND_PANEL. Same
 * contract as tuya_ble_dp_report(): call only on the BLE owner context outside
 * callbacks, tlv is borrowed only for the call, 0 after the bounded TX queue
 * accepts the Packet, TUYA_BLE_SEND_BUSY while it is full and -1 otherwise,
 * including for an unknown target. */
int tuya_ble_dp_report_to(tuya_ble_prov_state_t *state, const uint8_t *tlv, size_t len,
                          bool query_response, tuya_ble_dp_report_target_t target);
int tuya_ble_dp_report_with_time_to(tuya_ble_prov_state_t *state, const uint8_t *tlv, size_t len,
                                    uint32_t utc_seconds, bool query_response,
                                    tuya_ble_dp_report_target_t target);

#ifdef __cplusplus
}
#endif

#endif /* TUYA_BLE_DP_H */
