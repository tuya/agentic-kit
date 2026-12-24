#ifndef BLE_ONLY_PERSISTENCE_H
#define BLE_ONLY_PERSISTENCE_H

#include "iot_client.h"
#include "tuya_ble_prov.h"

typedef struct {
    char devid[23];
    char local_key[17];
    char secret_key[17];
} ble_only_activation_credentials_t;

typedef struct {
    void *ctx;
    /* A NULL buffer queries the length. For a missing record, return 0
     * with length zero. Write and erase return 0 once committed. */
    int (*read)(void *ctx, void *buf, size_t *len);
    int (*write)(void *ctx, const void *buf, size_t len);
    int (*erase)(void *ctx);
} ble_only_storage_t;

typedef enum {
    BLE_ONLY_PERSIST_IDLE,
    BLE_ONLY_PERSIST_SNAPSHOT,
    BLE_ONLY_PERSIST_UNBIND_PREPARED,
    BLE_ONLY_PERSIST_ERASE,
} ble_only_persistence_work_t;

/* Initialize the storage, PAL and firmware identity with zeroed runtime fields
 * before restoring once at startup.
 * After startup, drive all operations from the same application owner.
 * The application owns the accepted credentials. Release BLE's borrowed
 * references to them before finishing an Unbind. */
typedef struct {
    ble_only_storage_t storage;
    const pal_t *pal;
    const char *schema;
    const char *initial_dp_state; /* Only when no matching snapshot exists. */
    uint32_t device_crc;
    uint32_t schema_crc;
    iot_client_t *client;
    ble_only_activation_credentials_t credentials;
    ble_only_persistence_work_t work;
    uint64_t retry_at_ms;
} ble_only_persistence_t;

int ble_only_restore_activation(ble_only_persistence_t *p);
int ble_only_accept_activation(ble_only_persistence_t *p, const tuya_ble_activation_info_t *info);
int ble_only_prepare_unbind(ble_only_persistence_t *p);
void ble_only_finish_unbind(ble_only_persistence_t *p);

void ble_only_mark_dp_changed(ble_only_persistence_t *p);
/* Drive from a monotonic application tick, including while BLE is disconnected. */
int ble_only_poll_persistence(ble_only_persistence_t *p, uint64_t now_ms);

#endif /* BLE_ONLY_PERSISTENCE_H */
