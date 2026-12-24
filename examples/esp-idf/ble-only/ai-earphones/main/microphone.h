#ifndef BLE_ONLY_MICROPHONE_H
#define BLE_ONLY_MICROPHONE_H

#include "ble_only_voice.h"

/* App-lifetime audio resources. Only poll from the NimBLE owner. */
bool microphone_init(void);
void microphone_poll(ble_only_voice_t *voice, tuya_ble_prov_state_t *state, bool subscribed);

#endif
