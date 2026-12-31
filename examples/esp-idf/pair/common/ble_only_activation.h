#ifndef BLE_ONLY_ACTIVATION_H
#define BLE_ONLY_ACTIVATION_H

#include "ble_only_persistence.h"
#include "tuya_ble_nimble.h"

/* The application supplies optional product callbacks and retains its
 * persistence object for the lifetime of the NimBLE host. */
void ble_only_start(ble_only_persistence_t *p, tuya_ble_prov_cfg_ext_t cfg,
                    tuya_ble_nimble_poll_fn poll);
/* Same as ble_only_start(), but clears any saved Activation record first so
 * every boot starts in the unbound Pairing state. */
void ble_only_start_unbound(ble_only_persistence_t *p, tuya_ble_prov_cfg_ext_t cfg,
                            tuya_ble_nimble_poll_fn poll);

#endif
