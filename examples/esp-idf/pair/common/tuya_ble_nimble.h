#ifndef TUYA_BLE_NIMBLE_H
#define TUYA_BLE_NIMBLE_H

#include "tuya_ble_prov.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Serialize start/stop on the application task, not a BLE or ESP event callback. */
int tuya_ble_nimble_start(const tuya_ble_prov_cfg_t *cfg);
/* Run poll after connection setup, incoming writes and periodic ticks on the
 * BLE owner. Ticks continue while disconnected so applications can finish
 * local work. Send queued reports only on an authorized session. */
typedef void (*tuya_ble_nimble_poll_fn)(tuya_ble_prov_state_t *state);
/* Read only on the BLE owner, e.g. when polling a microphone uplink. */
bool tuya_ble_nimble_subscribed(void);
int tuya_ble_nimble_start_ext(const tuya_ble_prov_cfg_ext_t *cfg,
                             tuya_ble_nimble_poll_fn poll);
/* Waits for admitted scans to finish. A stop failure retains resources for retry. */
int tuya_ble_nimble_stop(void);

#ifdef __cplusplus
}
#endif

#endif /* TUYA_BLE_NIMBLE_H */
