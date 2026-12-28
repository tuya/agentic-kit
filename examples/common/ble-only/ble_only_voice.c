#include "ble_only_voice.h"

#include <string.h>

#include "log.h"
#include "tuya_ble_dp.h"

/* judaytxe record_control uses ASCII hexadecimal digits:
 * CMD(0..6) + Format(0..2) + Type(0, 1, 3, 4) + Flag. */
static bool parse_command(const uint8_t *data, size_t len, uint8_t cmd[4])
{
    if (len != 1 && len != 3 && len != 4) return false;
    memcpy(cmd, data, len);
    if (cmd[0] < '0' || cmd[0] > '6') return false;
    if (len == 1 && (cmd[0] == '0' || cmd[0] == '5')) return false;
    if (cmd[1] < '0' || cmd[1] > '2') return false;
    if (cmd[2] < '0' || cmd[2] > '4' || cmd[2] == '2') return false;
    return (cmd[3] >= '0' && cmd[3] <= '9') || (cmd[3] >= 'a' && cmd[3] <= 'f') ||
           (cmd[3] >= 'A' && cmd[3] <= 'F');
}

static void reply(ble_only_voice_t *v, const uint8_t *cmd, bool failed)
{
    /* A pause must still stop capture if the App is not draining replies. */
    if (v->reply_count == BLE_RECORD_REPLIES) {
        --v->reply_count;
        memmove(v->replies, v->replies + 1, v->reply_count * sizeof(v->replies[0]));
        log_tag_warn("ble_only", "Dropped oldest record_control result during congestion");
    }
    uint8_t *text = v->replies[v->reply_count++];
    memcpy(text, cmd, 3);
    text[3] = failed ? '1' : '0';
}

static void start(ble_only_voice_t *v, const uint8_t *cmd, bool resume)
{
    if (!resume) {
        v->sn = 0;
        v->format = cmd && cmd[1] == '1' ? TUYA_BLE_VOICE_FORMAT_OPUS_16KBPS
                                        : TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS;
        v->mode = cmd ? cmd[2] : '0';
    }
    if (++v->serial == 0) ++v->serial;
    v->turn = v->serial;
    v->paused = false;
    v->from_dp = cmd != NULL;
    if (cmd) memcpy(v->pending, cmd, 3);
}

static void stop(ble_only_voice_t *v, bool pause)
{
    if (v->pending[0]) reply(v, v->pending, true);
    v->pending[0] = 0;
    v->turn = 0;
    v->paused = pause;
}

static void command(ble_only_voice_t *v, const uint8_t cmd[4])
{
    /* Device-originated notifications have no further business reply. */
    if (cmd[0] == '5' || cmd[0] == '6') return;
    if (cmd[3] != '0') {
        reply(v, cmd, true);
        return;
    }
    switch (cmd[0]) {
    case '0':
        if (!v->available || cmd[1] == '2') break; /* Only one microphone. */
        if (!v->turn) {
            start(v, cmd, false);
            return;
        }
        if (!v->from_dp || v->mode != cmd[2] ||
            v->format != (cmd[1] == '1' ? TUYA_BLE_VOICE_FORMAT_OPUS_16KBPS
                                        : TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS)) break;
        if (!v->pending[0]) reply(v, cmd, false);
        return;
    case '1':
        if (!v->from_dp || (!v->turn && !v->paused)) break;
        stop(v, true);
        reply(v, cmd, false);
        return;
    case '2':
        if (v->paused && v->available) {
            start(v, cmd, true);
            return;
        }
        if (!v->turn || !v->from_dp) break;
        if (!v->pending[0]) reply(v, cmd, false);
        return;
    case '3':
        /* The panel ends a recording without closing the BLE connection.
         * Repeated stops are harmless. Only a new start can reopen capture. */
        stop(v, false);
        reply(v, cmd, false);
        return;
    case '4':
        reply(v, cmd, false);
        return;
    }
    reply(v, cmd, true);
}

int ble_only_voice_write(ble_only_voice_t *v, ble_only_reports_t *reports,
                         iot_client_t *client, const uint8_t *tlv, size_t len,
                         bool *changed)
{
    *changed = false;
    if (!client || len > TUYA_BLE_RX_BUF_SIZE || tuya_ble_dp_validate(tlv, len))
        return OPRT_INVALID_PARAMETER;
    uint8_t cmd[4] = {'0', '0', '0', '0'};
    size_t offset = 0, skip = 0;
    tuya_ble_dp_tlv_t item;
    for (size_t pos = 0; tuya_ble_dp_next(tlv, len, &pos, &item) == 1;) {
        if (item.id != BLE_RECORD_DP) continue;
        if (item.type != TUYA_BLE_DP_TYPE_STRING || !parse_command(item.raw, item.len, cmd))
            return OPRT_INVALID_PARAMETER;
        /* Reserve space for a pending start or asynchronous capture failure. */
        bool stopping = (cmd[0] == '1' || cmd[0] == '3') && cmd[3] == '0';
        if (!stopping && cmd[0] < '5' && v->reply_count >= BLE_RECORD_REPLIES - 1)
            return OPRT_NOT_SUPPORTED;
        skip = (size_t)item.len + 4;
        offset = pos - skip;
        break;
    }

    /* DP 63 is transient. Never echo its request, persist it or replay it on
     * boot. Validate and commit the other DPs atomically before taking action. */
    if (len > skip) {
        uint8_t *batch = NULL;
        if (skip) {
            batch = client->pal->malloc(len - skip);
            if (!batch) return OPRT_MALLOC_FAILED;
            memcpy(batch, tlv, offset);
            memcpy(batch + offset, tlv + offset + skip, len - offset - skip);
        }
        int rc = ble_only_reports_apply_write(reports, client, batch ? batch : tlv, len - skip);
        if (batch) client->pal->free(batch);
        if (rc != OPRT_OK) return rc;
        *changed = true;
    }
    if (skip) command(v, cmd);
    return OPRT_OK;
}

void ble_only_voice_control(uint8_t opcode, uint8_t version, uint8_t type, void *ctx)
{
    ble_only_voice_t *v = ctx;
    if (version) return;
    if (type == TUYA_BLE_VOICE_TYPE_ERROR || opcode == TUYA_BLE_VOICE_OP_STOP_RECORD ||
        opcode == TUYA_BLE_VOICE_OP_ERROR_NOTIFY) {
        stop(v, false);
    } else if (type == TUYA_BLE_VOICE_TYPE_CONTROL && opcode == TUYA_BLE_VOICE_OP_START_RECORD &&
               !v->turn && v->available) {
        start(v, NULL, false);
    }
}

int ble_only_voice_data(uint16_t sn, uint8_t format, const uint8_t *audio,
                        uint16_t len, void *ctx)
{
    ble_only_voice_t *v = ctx;
    if (!v || !v->play_available || !v->on_play || !audio || !len ||
        len > BLE_PLAY_MAX_BYTES ||
        (format != TUYA_BLE_VOICE_FORMAT_OPUS_DEFAULT &&
         format != TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS &&
         format != TUYA_BLE_VOICE_FORMAT_OPUS_16KBPS)) {
        log_tag_warn("ble_only", "Voice RX 0x0093 rejected: sn=%u format=%u len=%u avail=%d",
                     sn, format, len, v ? (int)v->play_available : 0);
        return -1;
    }
    v->session_ready = true;
    return v->on_play(sn, format, audio, len, v->play_ctx);
}

bool ble_only_voice_poll(ble_only_voice_t *v, tuya_ble_prov_state_t *state,
                         bool subscribed, const ble_only_audio_frame_t *frame)
{
    bool bound_ready = tuya_ble_prov_is_bound_session_ready(state);
    if (!subscribed || !bound_ready || v->generation != state->connection_generation) {
        if (v->on_play_reset &&
            (v->session_ready || v->generation != state->connection_generation)) {
            v->on_play_reset(v->play_ctx);
        }
        v->turn = v->reply_count = v->pending[0] = 0;
        v->paused = false;
        v->session_ready = false;
        v->generation = state->connection_generation;
        return true;
    }
    v->session_ready = true;
    bool current = frame && v->turn && frame->turn == v->turn;
    if (current && (!frame->len || frame->len > sizeof(frame->data))) {
        if (v->from_dp && !v->pending[0]) reply(v, (const uint8_t *)"600", true);
        stop(v, false);
        current = false;
    }
    if (current && v->pending[0]) {
        reply(v, v->pending, false);
        v->pending[0] = 0;
    }
    while (v->reply_count) {
        if (state->tx_count >= TUYA_BLE_TX_QUEUE_DEPTH) return !current;
        uint8_t tlv[8] = {BLE_RECORD_DP, TUYA_BLE_DP_TYPE_STRING, 0, 4};
        memcpy(tlv + 4, v->replies[0], 4);
        if (tuya_ble_dp_report_to(state, tlv, sizeof(tlv), false, TUYA_BLE_DP_REPORT_PANEL_ONLY))
            return !current;
        log_tag_info("ble_only", "DP report queued id=%u type=STRING len=4 record_control response: %.4s",
                     tlv[0], (const char *)tlv + 4);
        --v->reply_count;
        memmove(v->replies, v->replies + 1, v->reply_count * sizeof(v->replies[0]));
    }
    if (!current) return true;
    /* Keep unsent audio in the cancellable capture queue until GATT accepts it. */
    int rc = tuya_ble_try_send_voice_frame(state, v->sn, v->format, frame->data, frame->len, false);
    if (rc == TUYA_BLE_SEND_BUSY) return false;
    if (rc) {
        stop(v, false);
    } else {
        if (v->sn % 50 == 0)
            log_tag_info("ble_only", "Voice TX 0x0091 sn=%u format=%u bytes=%u", v->sn, v->format, frame->len);
        ++v->sn;
    }
    return true;
}
