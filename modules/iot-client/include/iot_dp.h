#ifndef _IOT_DP_H_
#define _IOT_DP_H_

/*
 * Data Point (DP) management layer for the Tuya IoT client.
 *
 * Sits on top of the existing transport layer: uplink reuses iot_client_publish()
 * (P2.3 encryption -> smart/device/out/{devid}); downlink is intercepted on the
 * existing iot_client_process() receive path. Authenticated LAN/BLE DP sets can
 * enter through iot_dp_apply_local_batch().
 * No new threads/timers.
 *
 * With no usable schema, DP value, report and snapshot operations return
 * OPRT_DP_INVALID_ID. DP sets pass through to the raw message callback.
 * Callback registration and schema upgrades remain available.
 *
 * Persistence is NOT performed by the SDK. The SDK only provides the mechanism:
 *   - export current DP state via iot_dp_dump_json() (pull) or the save callback (push);
 *   - restore schema/schema_id via iot_client_config_t and DP values via
 *     iot_client_config_t.dp_state / iot_dp_restore_json() on startup.
 * The application decides when/where/how to persist.
 */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "iot_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- DP error codes ----
 * The OPRT_* space is hand-partitioned between two public headers and nothing
 * enforces it: this file owns -0x0008..-0x000C, iot_client.h owns
 * -0x0001..-0x0007 plus -0x000D onwards.  Read BOTH before allocating a new
 * code and append after the current maximum -- reusing a number under a new
 * name draws no diagnostic, and callers branch on exact values (an app's
 * `rc == OPRT_NOT_SUPPORTED` skip test would start firing on your condition).
 */
#define OPRT_DP_SCHEMA_PARSE_FAILED  (-0x0008) //-8,  Schema JSON could not be parsed
#define OPRT_DP_INVALID_ID           (-0x0009) //-9,  No such DP id in the schema registry
#define OPRT_DP_TYPE_MISMATCH        (-0x000A) //-10, Value type does not match the DP type
#define OPRT_DP_VALUE_OUT_OF_RANGE   (-0x000B) //-11, Value out of range / too long / not in enum
#define OPRT_DP_PAYLOAD_TOO_LARGE    (-0x000C) //-12, Report payload exceeds the MQTT packet budget — split via iot_dp_report()

/**
 * @brief DP value types (mirrors the Tuya product schema types).
 */
typedef enum {
    IOT_DP_TYPE_BOOL = 0,   // boolean
    IOT_DP_TYPE_VALUE,      // integer value (with optional min/max/scale/step)
    IOT_DP_TYPE_STRING,     // UTF-8 string (with optional maxlen)
    IOT_DP_TYPE_ENUM,       // enumeration (stored as an index into the schema range[])
    IOT_DP_TYPE_RAW,        // opaque bytes (with optional maxlen)
    IOT_DP_TYPE_BITMAP,     // unsigned bitmask (with optional maxlen in bits, 1..32)
} iot_dp_type_t;

/**
 * @brief Tagged DP value.
 *
 * Ownership of string/raw pointers:
 *  - In iot_dp_callback_t the string/raw pointers are SDK-owned and valid ONLY
 *    during the callback. Copy them if you need to retain.
 *  - In iot_dp_set()/iot_dp_report() the SDK copies string/raw internally, so the
 *    caller may free the input immediately after the call returns.
 *  - In iot_dp_get() the returned string/raw point into SDK-owned storage, valid
 *    until the next set/dispatch for that dp_id (or deinit). Do not free, and do
 *    NOT retain the pointer: the next iot_dp_set/iot_dp_report or downlink for that
 *    dp_id frees the backing buffer, leaving any stored pointer dangling. Copy the
 *    bytes out if you need them beyond the immediate read. (Scalar bool/value/enum/
 *    bitmap values are returned by copy and carry no such hazard.)
 */
typedef struct {
    iot_dp_type_t type;
    union {
        bool        boolean;
        int32_t     integer;       // IOT_DP_TYPE_VALUE: raw integer value
        const char *string;        // IOT_DP_TYPE_STRING: NUL-terminated UTF-8
        int32_t     enum_index;    // IOT_DP_TYPE_ENUM: index into schema range[]
        struct {
            const uint8_t *data;
            size_t         len;
        } raw;                     // IOT_DP_TYPE_RAW
        uint32_t    bitmap;        // IOT_DP_TYPE_BITMAP: unsigned bitmask
    } value;
} iot_dp_value_t;

/** An entry in an authenticated local DP set. */
typedef struct iot_dp_write {
    uint8_t dp_id;
    iot_dp_value_t value;
} iot_dp_write_t;

/**
 * @brief Application DP-set callback for cloud and authenticated local requests.
 *
 * Fired once per supplied DP after a downlink DP-set or successful local DP
 * set, after the internal lock is released. @p value (and any string/raw it
 * points to) is valid only for the duration of the call.
 */
typedef void (*iot_dp_callback_t)(uint8_t dp_id, const iot_dp_value_t *value, void *user_data);

/**
 * @brief Schema-upgrade notification.
 *
 * Fired after iot_dp_schema_check_update() commits the schema and DP state,
 * outside the DP lock. @p new_schema is SDK-owned and valid only during the
 * callback. The application should dump the committed DP state and persist the
 * matching snapshot and schema together.
 */
typedef void (*iot_schema_update_callback_t)(const char *schema_id, const char *new_schema, void *user_data);

/**
 * @brief DP-state-changed (persistence) callback.
 *
 * Fired (batched once per change event, after the internal lock is released)
 * whenever a DP is written — via a downlink DP-set, a local DP set,
 * iot_dp_set(), or iot_dp_report(). It fires even when the value
 * written equals the current one (there is no value-equality check), so treat
 * it as "a DP was written" rather
 * than strictly "the value differs". @p dp_state_json is the current snapshot
 * {"dps":{...}},
 * SDK-owned and valid only during the callback; write it (or copy it) before
 * returning. Each callback carries the complete current state, so dropping
 * intermediate callbacks (debounce / rate-limit flash writes) is safe.
 *
 * RAW DPs are omitted from the snapshot: raw carries transient binary frames
 * that are reported uplink but never persisted/restored.
 *
 * NOT fired by iot_dp_restore_json(), startup dp_state restore, the report_all*
 * helpers, or a protocol-5 query.
 *
 * Do NOT mutate DP state (iot_dp_set / iot_dp_report) from within this callback;
 * doing so would trigger a re-entrant save. Persist (or copy) and return.
 */
typedef void (*iot_dp_save_callback_t)(const char *dp_state_json, void *user_data);

/* ---- Callback registration ---- */

/**
 * @brief Register the application DP-set callback. cb/user_data may be NULL.
 * @return OPRT_OK, or OPRT_INVALID_PARAMETER if client is NULL,
 *         OPRT_UNINITIALIZED if the DP context could not be allocated.
 */
IOT_API int iot_dp_set_callback(iot_client_t *client, iot_dp_callback_t cb, void *user_data);

/**
 * @brief Register the schema-upgrade notification callback. cb/user_data may be NULL.
 */
IOT_API int iot_dp_set_schema_update_callback(iot_client_t *client, iot_schema_update_callback_t cb, void *user_data);

/**
 * @brief Register the DP-state-changed (persistence) callback. cb/user_data may be NULL.
 */
IOT_API int iot_dp_set_save_callback(iot_client_t *client, iot_dp_save_callback_t cb, void *user_data);

/* ---- Local state ---- */

/**
 * @brief Validate and update a DP in the local cache, marking it dirty. Does NOT publish.
 *
 * Use for sensor/state changes that will later be batch-reported via
 * iot_dp_report_all_dirty(). Fires the save callback (if registered).
 *
 * @return OPRT_OK, or OPRT_DP_INVALID_ID / OPRT_DP_TYPE_MISMATCH /
 *         OPRT_DP_VALUE_OUT_OF_RANGE on validation failure.
 */
IOT_API int iot_dp_set(iot_client_t *client, uint8_t dp_id, const iot_dp_value_t *value);

/**
 * @brief Atomically apply an authenticated batch of local DP writes.
 *
 * Supply 1 to 255 writes with unique DP IDs in 1..255. Strings are
 * NUL-terminated UTF-8, enum values are schema indices, bitmap values are
 * unsigned bitmasks, and raw values are byte spans. The caller owns the
 * array and its buffers through the call. The SDK copies values into the DP
 * state.
 *
 * The whole batch is validated and its storage and notification snapshots
 * prepared before commit. Success marks each supplied DP dirty and invokes the
 * save callback once, then the DP callback once per supplied DP in request order.
 * Callbacks run outside the lock using borrowed snapshots. Raw DPs are omitted
 * from the persistence snapshot. On failure, DP state and dirty flags are
 * untouched and no callback fires.
 *
 * The application owns authentication, access mode policy, and cloud reporting.
 * Serialize callback-initiated MQTT operations with the IoT process loop.
 * Keep @p client alive through all callbacks and until the call returns.
 *
 * @return OPRT_OK on success. OPRT_INVALID_PARAMETER for NULL arguments, an
 *         empty or oversized batch, or duplicate IDs. OPRT_UNINITIALIZED when
 *         the DP context is unavailable. OPRT_DP_INVALID_ID for a zero or
 *         unregistered ID. OPRT_DP_TYPE_MISMATCH or
 *         OPRT_DP_VALUE_OUT_OF_RANGE for schema violations. OPRT_MALLOC_FAILED
 *         if staging or notification allocation fails.
 */
IOT_API int iot_dp_apply_local_batch(iot_client_t *client,
                                     const iot_dp_write_t *writes, size_t count);

/**
 * @brief Read the current cached value of a DP into @p out.
 *
 * For STRING/RAW, the pointers in @p out reference SDK-owned storage; do not free.
 *
 * RISK — the returned STRING/RAW pointer aliases the live DP cache and has no
 * independent lifetime. The backing buffer is freed by the NEXT write to the same
 * dp_id (iot_dp_set, iot_dp_report, a local DP set, or a downlink DP-set).
 * A retained pointer then dangles (use-after-free if dereferenced):
 *   - Single-threaded: safe only if you consume or copy the value BEFORE the next
 *     write to that dp_id; never stash the pointer across such a call.
 *   - Multi-threaded: a concurrent write to the same dp_id on another thread can
 *     free the buffer WHILE you read it. The caller MUST serialize its read-and-use
 *     against writes to that dp_id, or copy the bytes out under its own lock.
 * Scalar (bool/value/enum/bitmap) results are returned by copy and carry no such hazard.
 *
 * @return OPRT_OK, OPRT_DP_INVALID_ID if unknown, OPRT_INVALID_RESULT if no value yet.
 */
IOT_API int iot_dp_get(iot_client_t *client, uint8_t dp_id, iot_dp_value_t *out);

/**
 * @brief Read a registered DP's schema type and whether its mode is "ro".
 *
 * This also works before the DP has a cached value. A local transport adapter
 * can use it to check the original wire tag and reject writes to read-only DPs
 * before applying a local batch. Serialize this check with schema upgrades
 * and the subsequent apply on the application owner context.
 *
 * @return OPRT_OK, OPRT_INVALID_PARAMETER, or OPRT_DP_INVALID_ID.
 */
IOT_API int iot_dp_get_schema_info(iot_client_t *client, uint8_t dp_id,
                                  iot_dp_type_t *type, bool *read_only);

/* ---- Reporting (uplink) ---- */

/**
 * @brief Validate, cache, and queue a single DP report.
 * Fires the save callback (if registered). A failed or discarded send restores
 * the dirty bit for retry. Call iot_client_process() to send the queued report.
 */
IOT_API int iot_dp_report(iot_client_t *client, uint8_t dp_id, const iot_dp_value_t *value);

/**
 * @brief Queue all dirty DPs in one batched report.
 * @return OPRT_DP_INVALID_ID without a schema. OPRT_OK on success or when
 *         nothing is dirty. An oversized batch returns OPRT_DP_PAYLOAD_TOO_LARGE.
 *         Split it via iot_dp_report(). Enqueue errors propagate to the caller.
 *         Failed or discarded sends restore the dirty bits.
 */
IOT_API int iot_dp_report_all_dirty(iot_client_t *client);

/**
 * @brief Queue a report of every known DP regardless of dirty state, including after reconnect.
 *        A DP counts as "known" once it has a value (set/reported/
 *        restored, or seeded by first-activation defaults); schema DPs that have
 *        never held a value are skipped. If no DP has a value yet (e.g. a clean
 *        first boot with no defaults seeded), it returns OPRT_OK without queueing a report.
 * @return OPRT_DP_INVALID_ID without a schema. OPRT_OK on success.
 *         OPRT_DP_PAYLOAD_TOO_LARGE if the batch exceeds the MQTT packet
 *         budget (split via iot_dp_report()); or an enqueue error.
 */
IOT_API int iot_dp_report_all(iot_client_t *client);

/* ---- Persistence mechanism ---- */

/**
 * @brief Export the current DP state as a {"dps":{...}} JSON string for persistence.
 *
 * RAW DPs are omitted: raw carries transient binary frames that are reported
 * uplink but never persisted/restored.
 *
 * @param[out] out_json  Receives a newly allocated string; the caller MUST free
 *                       it via the PAL allocator (client->pal->free). Empty
 *                       ({"dps":{}}) when no persistable value is set.
 * @return OPRT_OK on success. Without a schema, returns OPRT_DP_INVALID_ID
 *         and sets *out_json to NULL to protect any saved snapshot.
 */
IOT_API int iot_dp_dump_json(iot_client_t *client, char **out_json);

/**
 * @brief Validate a {"dps":{...}} JSON string against the current schema, WITHOUT
 *        applying it (no cache mutation, no dirty, no save callback).
 *
 * Use on boot to vet a persisted dp_state before restoring it: validate first,
 * then restore only on OPRT_OK (all-or-nothing), discard otherwise. This is
 * stricter than iot_dp_restore_json, which skips bad entries individually.
 *
 * @return OPRT_OK if every entry matches a schema DP with a valid value;
 *         otherwise the first failure: OPRT_DP_SCHEMA_PARSE_FAILED (bad JSON),
 *         OPRT_INVALID_PARAMETER (no "dps" object), OPRT_DP_INVALID_ID,
 *         OPRT_DP_TYPE_MISMATCH, or OPRT_DP_VALUE_OUT_OF_RANGE.
 */
IOT_API int iot_dp_validate_json(iot_client_t *client, const char *dp_state_json);

/**
 * @brief Restore DP values from a {"dps":{...}} JSON string.
 *
 * Restores cached values WITHOUT marking dirty and WITHOUT publishing; the save
 * callback is NOT fired. Unknown / mistyped / out-of-range entries are logged
 * and skipped with a usable schema. Without one, returns OPRT_DP_INVALID_ID.
 * To reject a non-conforming snapshot as a whole, call iot_dp_validate_json() first.
 */
IOT_API int iot_dp_restore_json(iot_client_t *client, const char *dp_state_json);

/* ---- Schema upgrade ---- */

/**
 * @brief Query the cloud for the newest schema (tuya.device.schema.newest.get).
 *
 * Stages a new registry, retains compatible values and their dirty flags, and
 * marks defaults dirty. If preparation fails, the active schema and all DP
 * state are preserved and the function returns an error. A successful commit
 * fires the schema-update callback. No update (empty / []) returns OPRT_OK.
 * Call this from the application's IoT owner loop.
 */
IOT_API int iot_dp_schema_check_update(iot_client_t *client);

#ifdef __cplusplus
}
#endif

#endif /* _IOT_DP_H_ */
