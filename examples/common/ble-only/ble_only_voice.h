#ifndef BLE_ONLY_VOICE_H
#define BLE_ONLY_VOICE_H

#include "ble_only_reports.h"

enum {
    BLE_RECORD_DP = 63,
    BLE_RECORD_REPLIES = 6,
    BLE_PLAY_MAX_BYTES = 480,
};

/* Only the BLE owner accesses these fields. A nonzero turn identifies one
 * continuous capture interval, including a fresh interval after resume. */
typedef struct {
    uint32_t generation, serial, turn;
    uint16_t sn;
    uint8_t format, mode;
    bool available, play_available, paused, from_dp, session_ready;
    uint8_t pending[3];
    uint8_t replies[BLE_RECORD_REPLIES][4];
    unsigned reply_count;
    int (*on_play)(uint16_t sn, uint8_t format, const uint8_t *audio,
                   uint16_t len, void *ctx);
    void (*on_play_reset)(void *ctx);
    void *play_ctx;
} ble_only_voice_t;

typedef struct {
    uint32_t turn;
    uint8_t len;  /* Zero signals a capture or encoding error. */
    uint8_t data[80];  /* 20 ms of 32 kbps CBR Opus. */
} ble_only_audio_frame_t;

int ble_only_voice_write(ble_only_voice_t *voice, ble_only_reports_t *reports,
                         iot_client_t *client, const uint8_t *tlv, size_t len,
                         bool *changed);
void ble_only_voice_control(uint8_t opcode, uint8_t version, uint8_t type, void *ctx);
int ble_only_voice_data(uint16_t sn, uint8_t format, const uint8_t *audio,
                        uint16_t len, void *ctx);
/* Call after each command and on owner ticks. Pass NULL if no frame is ready.
 * A false result retains the frame at the head of the capture queue. */
bool ble_only_voice_poll(ble_only_voice_t *voice, tuya_ble_prov_state_t *state,
                         bool subscribed, const ble_only_audio_frame_t *frame);

#endif
