#ifndef BLE_ONLY_MICROPHONE_H
#define BLE_ONLY_MICROPHONE_H

#include "ble_only_voice.h"

typedef struct {
    bool capture;
    bool playback;
} ble_only_audio_caps_t;

/* App-lifetime audio resources. Only poll/enqueue from the NimBLE owner. */
ble_only_audio_caps_t microphone_init(void);
void microphone_poll(ble_only_voice_t *voice, tuya_ble_prov_state_t *state, bool subscribed);
int microphone_enqueue_playback(uint16_t sn, uint8_t format,
                                const uint8_t *audio, uint16_t len, void *ctx);
void microphone_reset_playback(void *ctx);
void microphone_set_volume(int volume);

#endif
