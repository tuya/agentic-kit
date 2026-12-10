/**
 * @file tuya_time.h
 * @brief Device clock service: server time reference, timezone and DST rules.
 *
 * Wraps `tuya.device.dynamic.config.get` v1.0 (type "timezone"). This returns a
 * time reference, it is not a live clock query: the device calls it once at
 * boot and again whenever it needs a fresh reference, then keeps time locally
 * from a monotonic source. Do not poll it to ask "what time is it now".
 *
 * The cloud answers `config` incrementally: when the timezone and DST rules are
 * unchanged it omits them, so timezone_present can be false while the call
 * still succeeds. That is not an error, the app keeps the copy it stored last
 * time. The module holds no state and never writes the device clock; the app
 * owns UTC synchronisation and decides what to do with server_utc.
 *
 * ## Blocking
 *
 * Call from the application thread, never from an MQTT receive callback or the
 * TAI worker.
 */
#ifndef __TUYA_TIME_H__
#define __TUYA_TIME_H__

#include <stdbool.h>
#include <stdint.h>

#include "iot_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/** DST windows the reference can hold. Override at build time. When a
 *  response carries more windows than this, only the first N (nearest in time)
 *  are kept and a warning is logged. */
#ifndef TUYA_TIME_MAX_DST_INTERVALS
#define TUYA_TIME_MAX_DST_INTERVALS 4
#endif

/** One daylight-saving window. A UTC instant inside [start, end) is in DST. */
typedef struct {
    int64_t start;   /**< window start, UTC epoch seconds */
    int64_t end;     /**< window end,   UTC epoch seconds */
} tuya_time_dst_interval_t;

/** The timezone and daylight-saving rule for the device's location.
 *  std_offset_seconds is the base offset WITHOUT daylight saving; add one hour
 *  while the current instant falls inside a DST window. */
typedef struct {
    int32_t std_offset_seconds; /**< base UTC offset from stdTimeZone, DST excluded, e.g. "-05:00" -> -18000; range UTC-12:00..UTC+14:00 */
    uint8_t dst_count;          /**< intervals stored in dst[]; 0 => the region has no DST */

    /** Nearest DST windows first. A UTC instant inside one is in DST (+1h).
     *  Empty (dst_count == 0) means no daylight saving at this location. */
    tuya_time_dst_interval_t dst[TUYA_TIME_MAX_DST_INTERVALS];
} tuya_timezone_t;

/** A time reference. server_utc is always present; the timezone rule is
 *  present only when this response carried one (it is sent incrementally). */
typedef struct {
    int64_t server_utc;        /**< `time`: server clock in UTC epoch seconds, sampled when the cloud answered. Pair it with a monotonic reading to derive elapsed time; do not treat it as a live clock. */
    bool    timezone_present;  /**< true when this response carried stdTimeZone/dstIntervals. false => the cloud omitted an unchanged config; keep the last one you stored. Not an error, and not "no timezone". */
    tuya_timezone_t timezone;  /**< valid only when timezone_present is true */
} tuya_time_reference_t;

/* ------------------------------------------------------------------------- */
/* Entry point                                                               */
/* ------------------------------------------------------------------------- */

/**
 * @brief Fetch the server time reference and the timezone/DST rule.
 *
 * One ATOP request with no body. The returned server_utc is the reference point
 * for the app's own clock; the module never sets the device clock and keeps no
 * state. Re-sync on the app's own schedule. No heap is returned and no free
 * function exists.
 *
 * @param[in]  client     Activated IoT client (supplies credentials + endpoint).
 * @param[out] out        Zeroed on entry; filled only on OPRT_OK.
 * @param[out] rejection  Optional; cloud error code and message.
 * @return OPRT_OK; OPRT_INVALID_PARAMETER on bad arguments; OPRT_UNINITIALIZED
 *         without credentials or a valid UTC clock; OPRT_INVALID_RESULT when
 *         `time` is missing; OPRT_ATOP_BUSINESS_ERROR when the cloud rejected
 *         the call; otherwise a transport error.
 */
int tuya_time_reference_get(iot_client_t *client, tuya_time_reference_t *out,
                       iot_atop_rejection_t *rejection);

#ifdef __cplusplus
}
#endif
#endif /* __TUYA_TIME_H__ */
