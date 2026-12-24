#include "ble_only_persistence.h"

#include <string.h>

#include "iot_dp.h"

enum {
    RECORD_VERSION = 1,
    RECORD_ACCEPTED = 1,
    RECORD_REMOVING = 2,
    RECORD_MAX_SIZE = 4096,
    RETRY_DELAY_MS = 1000,
};

typedef struct {
    uint32_t version;
    uint32_t phase;
    uint32_t device_crc;
    uint32_t schema_crc;
    ble_only_activation_credentials_t credentials;
    uint8_t reserved[3];
} activation_record_t;

/* Keep reading the original credential-only blob and the version-1 header
 * already stored by the ESP-IDF example. The DP snapshot follows the header. */
_Static_assert(sizeof(ble_only_activation_credentials_t) == 57, "legacy Activation record size");
_Static_assert(sizeof(activation_record_t) == 76, "version-1 Activation record size");

static bool valid_credentials(const ble_only_activation_credentials_t *credentials)
{
    size_t id_len = strnlen(credentials->devid, sizeof(credentials->devid));
    return id_len > 0 && id_len < sizeof(credentials->devid) &&
           strnlen(credentials->local_key, sizeof(credentials->local_key)) == 16 &&
           strnlen(credentials->secret_key, sizeof(credentials->secret_key)) == 16;
}

static iot_client_t *open_local_client(const char *schema,
                                       const ble_only_activation_credentials_t *credentials,
                                       const char *dp_state)
{
    if (!valid_credentials(credentials)) return NULL;
    iot_client_config_t cfg = {.schema = schema, .dp_state = dp_state};
    memcpy(cfg.devid, credentials->devid, sizeof(credentials->devid));
    memcpy(cfg.local_key, credentials->local_key, sizeof(credentials->local_key));
    memcpy(cfg.secret_key, credentials->secret_key, sizeof(credentials->secret_key));
    return iot_client_init_local(&cfg);
}

static activation_record_t accepted_record(const ble_only_persistence_t *p,
                                            const ble_only_activation_credentials_t *credentials)
{
    return (activation_record_t){
        .version = RECORD_VERSION, .phase = RECORD_ACCEPTED,
        .device_crc = p->device_crc, .schema_crc = p->schema_crc,
        .credentials = *credentials,
    };
}

static int restore_record(ble_only_persistence_t *p, const uint8_t *blob, size_t len)
{
    activation_record_t record = {0};
    const char *dp_state = p->initial_dp_state;
    if (len == sizeof(record.credentials)) {
        memcpy(&record.credentials, blob, len);
    } else {
        memcpy(&record, blob, sizeof(record));
        if (record.version != RECORD_VERSION) return OPRT_INVALID_RESULT;
        if (record.phase == RECORD_REMOVING) {
            p->work = BLE_ONLY_PERSIST_ERASE;
            return OPRT_OK;
        }
        if (record.phase != RECORD_ACCEPTED || record.device_crc != p->device_crc) {
            return OPRT_INVALID_RESULT;
        }
        if (record.schema_crc == p->schema_crc && len > sizeof(record)) {
            const char *snapshot = (const char *)blob + sizeof(record);
            size_t snapshot_len = len - sizeof(record);
            if (memchr(snapshot, '\0', snapshot_len) != snapshot + snapshot_len - 1) {
                return OPRT_INVALID_RESULT;
            }
            dp_state = snapshot;
        }
    }
    p->client = open_local_client(p->schema, &record.credentials, dp_state);
    if (!p->client) return OPRT_INVALID_RESULT;
    p->credentials = record.credentials;
    return OPRT_OK;
}

int ble_only_restore_activation(ble_only_persistence_t *p)
{
    size_t len = 0;
    int rc = p->storage.read(p->storage.ctx, NULL, &len);
    if (rc != OPRT_OK || len == 0) return rc;
    if (len > RECORD_MAX_SIZE || (len < sizeof(activation_record_t) &&
                                  len != sizeof(ble_only_activation_credentials_t))) {
        return OPRT_INVALID_RESULT;
    }

    uint8_t *blob = p->pal->malloc(len);
    if (!blob) return OPRT_MALLOC_FAILED;
    size_t actual_len = len;
    rc = p->storage.read(p->storage.ctx, blob, &actual_len);
    if (rc == OPRT_OK) {
        rc = actual_len == len ? restore_record(p, blob, len) : OPRT_INVALID_RESULT;
    }
    p->pal->free(blob);
    return rc;
}

int ble_only_accept_activation(ble_only_persistence_t *p, const tuya_ble_activation_info_t *info)
{
    if (p->work == BLE_ONLY_PERSIST_UNBIND_PREPARED) return OPRT_NOT_SUPPORTED;
    if (!info || !info->dev_id || !info->local_key || !info->secret_key) {
        return OPRT_INVALID_PARAMETER;
    }

    ble_only_activation_credentials_t credentials = {0};
    size_t id_len = strnlen(info->dev_id, sizeof(credentials.devid));
    if (!id_len || id_len == sizeof(credentials.devid) ||
        strnlen(info->local_key, sizeof(credentials.local_key)) != 16 ||
        strnlen(info->secret_key, sizeof(credentials.secret_key)) != 16) {
        return OPRT_INVALID_PARAMETER;
    }

    if (p->client) {
        /* A Pairing ACK can fail after credentials were committed. Permit
         * the same verified binding to retry without replacing its state. */
        bool same = strcmp(p->credentials.devid, info->dev_id) == 0 &&
                    strcmp(p->credentials.local_key, info->local_key) == 0 &&
                    strcmp(p->credentials.secret_key, info->secret_key) == 0;
        return same ? OPRT_OK : OPRT_INVALID_RESULT;
    }

    memcpy(credentials.devid, info->dev_id, id_len);
    memcpy(credentials.local_key, info->local_key, sizeof(credentials.local_key));
    memcpy(credentials.secret_key, info->secret_key, sizeof(credentials.secret_key));
    iot_client_t *client = open_local_client(p->schema, &credentials, p->initial_dp_state);
    if (!client) return OPRT_INVALID_RESULT;

    const activation_record_t record = accepted_record(p, &credentials);
    int rc = p->storage.write(p->storage.ctx, &record, sizeof(record));
    if (rc != OPRT_OK) {
        iot_client_deinit(client);
        return rc;
    }

    p->client = client;
    p->credentials = credentials;
    /* A new binding replaces any removal marker. A pending erase must
     * never delete the record that was just committed. */
    p->work = BLE_ONLY_PERSIST_IDLE;
    p->retry_at_ms = 0;
    return OPRT_OK;
}

int ble_only_prepare_unbind(ble_only_persistence_t *p)
{
    if (!p->client) return OPRT_UNINITIALIZED;
    if (p->work == BLE_ONLY_PERSIST_UNBIND_PREPARED) return OPRT_OK;

    const activation_record_t marker = {.version = RECORD_VERSION, .phase = RECORD_REMOVING};
    int rc = p->storage.write(p->storage.ctx, &marker, sizeof(marker));
    if (rc == OPRT_OK) {
        /* The marker supersedes DP snapshots before the BLE success ACK. */
        p->work = BLE_ONLY_PERSIST_UNBIND_PREPARED;
        p->retry_at_ms = 0;
    }
    return rc;
}

void ble_only_finish_unbind(ble_only_persistence_t *p)
{
    if (p->work != BLE_ONLY_PERSIST_UNBIND_PREPARED) return;
    iot_client_deinit(p->client);
    p->client = NULL;
    memset(&p->credentials, 0, sizeof(p->credentials));
    p->work = BLE_ONLY_PERSIST_ERASE;
}

void ble_only_mark_dp_changed(ble_only_persistence_t *p)
{
    if (p->client && p->work != BLE_ONLY_PERSIST_UNBIND_PREPARED) {
        p->work = BLE_ONLY_PERSIST_SNAPSHOT;
    }
}

static int save_dp_snapshot(ble_only_persistence_t *p)
{
    char *snapshot = NULL;
    int rc = iot_dp_dump_json(p->client, &snapshot);
    if (rc != OPRT_OK) return rc;

    const activation_record_t record = accepted_record(p, &p->credentials);
    size_t snapshot_len = strlen(snapshot) + 1;
    if (snapshot_len > RECORD_MAX_SIZE - sizeof(record)) {
        rc = OPRT_INVALID_RESULT;
        goto done;
    }
    size_t blob_len = sizeof(record) + snapshot_len;
    uint8_t *blob = p->pal->malloc(blob_len);
    if (!blob) {
        rc = OPRT_MALLOC_FAILED;
        goto done;
    }
    memcpy(blob, &record, sizeof(record));
    memcpy(blob + sizeof(record), snapshot, snapshot_len);
    rc = p->storage.write(p->storage.ctx, blob, blob_len);
    p->pal->free(blob);

done:
    /* The snapshot was allocated by the client's PAL; free it on the same
     * one even where the persistence PAL is a different table. */
    p->client->pal->free(snapshot);
    return rc;
}

int ble_only_poll_persistence(ble_only_persistence_t *p, uint64_t now_ms)
{
    if (now_ms < p->retry_at_ms) return OPRT_OK;
    int rc;
    switch (p->work) {
    case BLE_ONLY_PERSIST_SNAPSHOT:
        rc = save_dp_snapshot(p);
        break;
    case BLE_ONLY_PERSIST_ERASE:
        rc = p->storage.erase(p->storage.ctx);
        break;
    default:
        return OPRT_OK;
    }
    if (rc == OPRT_OK) {
        p->work = BLE_ONLY_PERSIST_IDLE;
        p->retry_at_ms = 0;
    } else {
        p->retry_at_ms = now_ms + RETRY_DELAY_MS;
    }
    return rc;
}
