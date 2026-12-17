/**
 * @file tuya_dynamic_config.h
 * @brief Device dynamic configuration v2.0: server time reference, timezone
 *        and DST rules.
 *
 * Wraps `tuya.device.dynamic.config.get` 2.0 and
 * `tuya.device.dynamic.config.ack` 2.0 for the `timezone` config type. The get
 * returns a time reference, it is not a live clock query: the device calls it
 * once at boot and again whenever it needs a fresh reference, then keeps time
 * locally from a monotonic source. Do not poll it to ask "what time is it now".
 *
 * ## Persist first, then acknowledge
 *
 * A response that carries a config also carries an `ack_id`. Until the device
 * acks it, the cloud keeps that config pending for a short while and re-sends
 * it on every get. The ack is what lets the cloud suppress an unchanged rule for
 * up to a month — the mechanism exists to protect the device's flash from
 * repeated writes, so ack only after the rule is stored. The SDK keeps no state
 * and cannot persist (the PAL has no storage); persistence is the app's.
 *
 * When the rule has not changed since the last ack the cloud omits both the
 * config and the ack id, so `timezone_present` is false while the call still
 * succeeds. That is not an error and not "no timezone": keep the copy already
 * stored. A real timezone or DST change arrives again even inside the window.
 *
 * The module never writes the device clock; the app owns UTC synchronisation
 * and decides what to do with `server_utc`.
 *
 * ## Blocking
 *
 * Call from the application thread, never from an MQTT receive callback or the
 * TAI worker.
 */
#ifndef __TUYA_DYNAMIC_CONFIG_H__
#define __TUYA_DYNAMIC_CONFIG_H__

#include <stdbool.h>
#include <stdint.h>

#include "iot_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/** DST windows the reference can hold. Override at build time. When a
 *  response carries more windows than this, only the first N (nearest in time)
 *  are kept and a warning is logged. */
#ifndef TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS
#define TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS 4
#endif

/** Fits the timezone ack id ("0-0") and the numeric ids the other config types
 *  use, with room to spare. */
#define TUYA_DYNAMIC_CONFIG_ACK_ID_LEN 32

/** One daylight-saving window. A UTC instant inside [start, end) is in DST. */
typedef struct {
    int64_t start;   /**< window start, UTC epoch seconds */
    int64_t end;     /**< window end,   UTC epoch seconds */
} tuya_dynamic_config_dst_interval_t;

/** The timezone and daylight-saving rule for the device's location.
 *  std_offset_seconds is the base offset WITHOUT daylight saving; add one hour
 *  while the current instant falls inside a DST window. */
typedef struct {
    int32_t std_offset_seconds; /**< base UTC offset from stdTimeZone, DST excluded, e.g. "-05:00" -> -18000; range UTC-12:00..UTC+14:00 */
    uint8_t dst_count;          /**< intervals stored in dst[]; 0 => the region has no DST */

    /** Nearest DST windows first. A UTC instant inside one is in DST (+1h).
     *  Empty (dst_count == 0) means no daylight saving at this location. */
    tuya_dynamic_config_dst_interval_t dst[TUYA_DYNAMIC_CONFIG_MAX_DST_INTERVALS];
} tuya_dynamic_config_timezone_t;

/** One `timezone` config response. server_utc is always present; the rule and
 *  its ack id accompany each other and are absent when nothing changed. */
typedef struct {
    /** `time`: server clock in UTC epoch seconds, sampled when the cloud
     *  answered. Pair it with a monotonic reading to derive elapsed time; do
     *  not treat it as a live clock. */
    int64_t server_utc;

    /** Empty => nothing new to acknowledge. Non-empty exactly when the timezone
     *  rule was sent. Pass it back via tuya_dynamic_config_time_ack(). */
    char ack_id[TUYA_DYNAMIC_CONFIG_ACK_ID_LEN];

    /** true when this response carried stdTimeZone/dstIntervals. false => the
     *  cloud omitted an unchanged config; keep the last one you stored. Not an
     *  error, and not "no timezone". */
    bool timezone_present;

    /** valid only when timezone_present is true */
    tuya_dynamic_config_timezone_t timezone;
} tuya_dynamic_config_time_t;

/* ------------------------------------------------------------------------- */
/* Entry points                                                              */
/* ------------------------------------------------------------------------- */

/**
 * @brief Fetch the server time reference and, when it changed, the timezone
 *        rule plus the ack id that confirms it.
 *
 * One ATOP request. `server_utc` is the reference point for the app's own
 * clock; the module never sets the device clock and keeps no state. Re-sync on
 * the app's own schedule. No heap is returned and no free function exists.
 *
 * @param[in]  client     Activated IoT client (supplies credentials + endpoint).
 * @param[out] out        Zeroed on entry; filled only on OPRT_OK.
 * @param[out] rejection  Optional; cloud error code and message.
 * @return OPRT_OK; OPRT_INVALID_PARAMETER on bad arguments; OPRT_MALLOC_FAILED
 *         when the request cannot be built; OPRT_UNINITIALIZED without
 *         credentials; OPRT_INVALID_RESULT when the `timezone` entry or its
 *         `time` is missing or unusable; OPRT_ATOP_BUSINESS_ERROR when the
 *         cloud rejected the call; otherwise a transport error.
 */
int tuya_dynamic_config_time_get(iot_client_t *client,
                                 tuya_dynamic_config_time_t *out,
                                 iot_atop_rejection_t *rejection);

/**
 * @brief Acknowledge the timezone rule so the cloud stops re-sending it.
 *
 * Call after the rule in @p ref has been persisted, never before: acking tells
 * the cloud the device holds the rule and suppresses it for up to a month.
 *
 * @p ref must come from a successful get whose ack_id is non-empty; an empty id
 * means there was nothing new and returns OPRT_INVALID_PARAMETER — do not
 * retry. A failed ack is not fatal: the cloud offers the config again on the
 * next get until its pending window closes, so the app may retry later or at
 * the next boot.
 *
 * @param[in]  client     Activated IoT client.
 * @param[in]  ref        Result of a successful get.
 * @param[out] rejection  Optional; cloud error code and message.
 * @return OPRT_OK; OPRT_INVALID_PARAMETER on bad arguments or an empty ack id;
 *         OPRT_MALLOC_FAILED when the request cannot be built;
 *         OPRT_UNINITIALIZED without credentials; OPRT_ATOP_BUSINESS_ERROR when
 *         the cloud rejected the call; otherwise a transport error.
 */
int tuya_dynamic_config_time_ack(iot_client_t *client,
                                 const tuya_dynamic_config_time_t *ref,
                                 iot_atop_rejection_t *rejection);

#ifdef __cplusplus
}
#endif
#endif /* __TUYA_DYNAMIC_CONFIG_H__ */
