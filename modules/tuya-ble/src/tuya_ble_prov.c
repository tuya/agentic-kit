#include "tuya_ble_internal.h"
#include "tuya_ble_bigdata.h"

#include "cJSON.h"
#include "mbedtls/aes.h"
#include "mbedtls/md5.h"

#include <stdio.h>
#include <string.h>

/* WiFi credentials JSON buffer capacity, including the terminating NUL. */
#define WIFI_CREDS_JSON_CAPACITY     512

#define ENCRYPTION_MODE_NONE        TUYA_BLE_ENCRYPTION_MODE_NONE
#define ENCRYPTION_MODE_KEY_11      TUYA_BLE_ENCRYPTION_MODE_KEY_11
#define ENCRYPTION_MODE_KEY_12      TUYA_BLE_ENCRYPTION_MODE_KEY_12
#define ENCRYPTION_MODE_KEY_14      TUYA_BLE_ENCRYPTION_MODE_KEY_14
#define ENCRYPTION_MODE_KEY_15      TUYA_BLE_ENCRYPTION_MODE_KEY_15

/* Device-info protocol version, read by the App as two BCD nibble-pairs
 * (0x04 0x08 -> "4.8"); it gates the App's v4.8 behaviour (the pair-request
 * extension tail parsed in accept_pair_binding). Keep values BCD-valid --
 * 0x10 would decode as ".16". The advertisement and Trsmitr carry only the
 * major version nibble (4), which does not change across 4.x. */
#define TUYA_BLE_PROTOCOL_VER_HI    0x04
#define TUYA_BLE_PROTOCOL_VER_LO    0x08

/* The App disconnects the link immediately (ThingBLESecretNewConfig, error
 * 115 "THE_BLE_SECRET_ERROR") when the V2 secret flags disagree between the
 * advertisement (Frame Control bits 2/3) and the device-info response (Flag2
 * bits 1/2). Both artefacts derive from this one predicate, so the pair can
 * never drift. V2 pairing is the only implemented secret form, so both
 * flags are on whenever a session exists. */
#define SECRET_V2_SUPPORTED 1
#define SECRET_V2_EXECUTED  1

#define BLE_FRAME_HEADER_LEN        12
#define BLE_FRAME_CRC_LEN           2
#define BLE_FRAME_MIN_LEN           (BLE_FRAME_HEADER_LEN + BLE_FRAME_CRC_LEN)

#define AUTH_KEY_LEN         32
#define TUYA_SVC_UUID_LO    0x50
#define TUYA_SVC_UUID_HI    0xFD
#define TUYA_COMPANY_ID_LO  0xD0
#define TUYA_COMPANY_ID_HI  0x07
#define TUYA_ENCRY_MODE     0x00
#define ADV_FLAG_WIFI_LIST  (1U << 5)
#define COMBOS_FLAG_WIFI_LIST (1U << 0)
#define COMBOS_FLAG_NCFG_STAT (1U << 1)

#define ADV_FLAG_UUID_COMP  (1 << 0)
#define ADV_FLAG_BOUND      (1U << 7)
#define SETBIT(val, bit)    ((val) |= (1 << (bit)))

static int random_fill(tuya_ble_prov_state_t *state, uint8_t *out, size_t len)
{
    memset(out, 0, len);
    if (state->cfg.random_fn) {
        if (state->cfg.random_fn(out, len, state->cfg.random_ctx) != (int)len) {
            memset(out, 0, len);
            return -1;
        }
    } else {
        tuya_ble_hal_random(out, len);
    }
    return 0;
}

static int md5_hash(const uint8_t *input, size_t ilen, uint8_t output[16])
{
    return mbedtls_md5(input, ilen, output);
}

static uint16_t crc16_modbus(const uint8_t *data, uint16_t size)
{
    static const uint16_t poly[2] = {0, 0xA001};
    uint16_t crc = 0xFFFF;
    for (uint16_t j = 0; j < size; j++) {
        uint8_t ds = data[j];
        for (int i = 0; i < 8; i++) {
            crc = (crc >> 1) ^ poly[(crc ^ ds) & 1];
            ds >>= 1;
        }
    }
    return crc;
}

static int generate_key_11(const uint8_t *auth_key, const uint8_t *uuid,
                           const uint8_t *iv, uint8_t *out_key)
{
    uint8_t buf[AUTH_KEY_LEN + TUYA_BLE_ID_LEN + 16];
    memcpy(buf, auth_key, AUTH_KEY_LEN);
    memcpy(buf + AUTH_KEY_LEN, uuid, TUYA_BLE_ID_LEN);
    memcpy(buf + AUTH_KEY_LEN + TUYA_BLE_ID_LEN, iv, 16);
    return md5_hash(buf, sizeof(buf), out_key);
}

static int generate_key_12(const uint8_t *key_11, const uint8_t *pair_rand,
                           uint8_t *out_key)
{
    uint8_t buf[16 + TUYA_BLE_PAIR_RAND_LEN];
    memcpy(buf, key_11, 16);
    memcpy(buf + 16, pair_rand, TUYA_BLE_PAIR_RAND_LEN);
    return md5_hash(buf, sizeof(buf), out_key);
}

static bool is_bound(const tuya_ble_prov_state_t *state)
{
    return state->cfg.local_key != NULL;
}

static int build_adv_data(tuya_ble_prov_state_t *state);

static uint8_t session_mode(const tuya_ble_prov_state_t *state)
{
    return is_bound(state) ? ENCRYPTION_MODE_KEY_15 : ENCRYPTION_MODE_KEY_12;
}

static bool paired_session(const tuya_ble_prov_state_t *state)
{
    return state && state->handshake_ready && state->authenticated && state->paired &&
           (!is_bound(state) || state->handshake_bound);
}

bool tuya_ble_prov_is_bound_session_ready(const tuya_ble_prov_state_t *state)
{
    return paired_session(state) && is_bound(state) && !state->unbind_pending;
}

static int generate_bound_key(const tuya_ble_prov_state_t *state, bool session,
                              uint8_t out[16])
{
    uint8_t input[32 + TUYA_BLE_PAIR_RAND_LEN];
    if (!is_bound(state) || !state->cfg.secret_key) return -1;
    memcpy(input, state->cfg.local_key, 16);
    memcpy(input + 16, state->cfg.secret_key, 16);
    if (session) memcpy(input + 32, state->pair_rand, TUYA_BLE_PAIR_RAND_LEN);
    int rc = md5_hash(input, session ? sizeof(input) : 32, out);
    memset(input, 0, sizeof(input));
    return rc;
}

static int generate_register_key(const uint8_t *auth_key, const uint8_t *service_rand,
                                 uint8_t *out_key)
{
    mbedtls_aes_context aes;

    mbedtls_aes_init(&aes);
    int ret = mbedtls_aes_setkey_enc(&aes, auth_key, 128);
    if (ret == 0) {
        ret = mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, service_rand, out_key);
    }
    mbedtls_aes_free(&aes);
    return ret;
}

static int aes_cbc_encrypt(const uint8_t *key, const uint8_t *iv,
                           const uint8_t *in, uint16_t in_len,
                           uint8_t *out, uint16_t *out_len)
{
    uint16_t padded_len;
    uint8_t padded[TUYA_BLE_TX_BUF_SIZE];

    if (in_len % 16 == 0) {
        padded_len = in_len;
        memcpy(padded, in, in_len);
    } else {
        uint8_t pad = 16 - (in_len % 16);
        padded_len = in_len + pad;
        if (padded_len > sizeof(padded)) return -1;
        memcpy(padded, in, in_len);
        memset(padded + in_len, pad, pad);
    }

    uint8_t iv_copy[16];
    memcpy(iv_copy, iv, 16);

    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    int ret = mbedtls_aes_setkey_enc(&aes, key, 128);
    if (ret == 0) {
        ret = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, padded_len,
                                    iv_copy, padded, out);
    }
    mbedtls_aes_free(&aes);
    if (ret == 0) {
        *out_len = padded_len;
    }
    return ret;
}

static int aes_cbc_decrypt(const uint8_t *key, const uint8_t *iv,
                           const uint8_t *in, uint16_t in_len,
                           uint8_t *out, uint16_t *out_len)
{
    if (in_len == 0 || in_len % 16 != 0) return -1;

    uint8_t iv_copy[16];
    memcpy(iv_copy, iv, 16);

    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    int ret = mbedtls_aes_setkey_dec(&aes, key, 128);
    if (ret == 0) {
        ret = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_DECRYPT, in_len,
                                    iv_copy, in, out);
    }
    mbedtls_aes_free(&aes);
    if (ret != 0) return ret;

    *out_len = in_len;
    return 0;
}

static void ble_id_compress(const uint8_t *in, uint8_t *out)
{
    uint8_t i, j, temp[4];
    for (i = 0; i < 5; i++) {
        for (j = i * 4; j < (i * 4 + 4); j++) {
            if (in[j] >= 0x30 && in[j] <= 0x39)
                temp[j - i * 4] = in[j] - 0x30;
            else if (in[j] >= 0x41 && in[j] <= 0x5A)
                temp[j - i * 4] = in[j] - 0x41 + 36;
            else if (in[j] >= 0x61 && in[j] <= 0x7A)
                temp[j - i * 4] = in[j] - 0x61 + 10;
            else
                temp[j - i * 4] = 0;
        }
        out[i * 3]     = (temp[0] & 0x3F) << 2 | ((temp[1] >> 4) & 0x03);
        out[i * 3 + 1] = (temp[1] & 0x0F) << 4 | ((temp[2] >> 2) & 0x0F);
        out[i * 3 + 2] = (temp[2] & 0x03) << 6 | (temp[3] & 0x3F);
    }
    out[15] = 0xFF;
}

static int rsp_id_encrypt(uint8_t *key, uint8_t key_len,
                          uint8_t *in_buf, uint8_t in_len, uint8_t *out_buf)
{
    uint8_t aes_key[16], aes_iv[16];
    int ret = md5_hash(key, key_len, aes_key);
    if (ret != 0) return ret;
    memcpy(aes_iv, aes_key, 16);
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    ret = mbedtls_aes_setkey_enc(&aes, aes_key, 128);
    if (ret == 0) {
        ret = mbedtls_aes_crypt_cbc(&aes, MBEDTLS_AES_ENCRYPT, in_len,
                                    aes_iv, in_buf, out_buf);
    }
    mbedtls_aes_free(&aes);
    return ret;
}

static int send_frame_with_ack(tuya_ble_prov_state_t *state, uint16_t cmd,
                         const uint8_t *data, uint16_t data_len,
                         uint8_t encrypt_mode, uint32_t ack_sn)
{
    if (!state || state->cfg.send_fn == NULL || state->unbind_pending) return -1;
    if (encrypt_mode != ENCRYPTION_MODE_NONE &&
        encrypt_mode != ENCRYPTION_MODE_KEY_11 && encrypt_mode != ENCRYPTION_MODE_KEY_12 &&
        encrypt_mode != ENCRYPTION_MODE_KEY_14 && encrypt_mode != ENCRYPTION_MODE_KEY_15)
        return -1;
    if ((is_bound(state) && (encrypt_mode == ENCRYPTION_MODE_KEY_11 || encrypt_mode == ENCRYPTION_MODE_KEY_12)) ||
        (!is_bound(state) && (encrypt_mode == ENCRYPTION_MODE_KEY_14 || encrypt_mode == ENCRYPTION_MODE_KEY_15)))
        return -1;
    if ((encrypt_mode == ENCRYPTION_MODE_KEY_12 || encrypt_mode == ENCRYPTION_MODE_KEY_15) &&
        !state->handshake_ready) return -1;

    size_t needed = BLE_FRAME_MIN_LEN + (size_t)data_len;
    size_t packet_needed = encrypt_mode == ENCRYPTION_MODE_NONE
        ? 1 + needed : 17 + ((needed + 15) & ~(size_t)15);
    if ((data_len && !data) || packet_needed > TUYA_BLE_TX_BUF_SIZE ||
        state->tx_count == TUYA_BLE_TX_QUEUE_DEPTH || state->sn == UINT32_MAX) {
        TUYA_BLE_HAL_LOGE("[TX] rejected: cmd=0x%04X len=%u needed=%u queue=%u sn=%lu",
                          cmd, data_len, (unsigned)packet_needed,
                          state->tx_count, (unsigned long)state->sn);
        return -1;
    }
    uint16_t frame_len = (uint16_t)needed;
    uint8_t *frame = state->tx_frame;
    if (frame_len > sizeof(state->tx_frame)) {
        TUYA_BLE_HAL_LOGE("[TX] frame too large: %u > %u",
                          (unsigned)frame_len, (unsigned)sizeof(state->tx_frame));
        return -1;
    }

    uint32_t send_sn = ++state->sn;
    frame[0] = (send_sn >> 24) & 0xFF;
    frame[1] = (send_sn >> 16) & 0xFF;
    frame[2] = (send_sn >> 8) & 0xFF;
    frame[3] = send_sn & 0xFF;
    frame[4] = (ack_sn >> 24) & 0xFF;
    frame[5] = (ack_sn >> 16) & 0xFF;
    frame[6] = (ack_sn >> 8) & 0xFF;
    frame[7] = ack_sn & 0xFF;
    frame[8] = (cmd >> 8) & 0xFF;
    frame[9] = cmd & 0xFF;
    frame[10] = (data_len >> 8) & 0xFF;
    frame[11] = data_len & 0xFF;
    if (data_len > 0 && data) {
        memcpy(&frame[12], data, data_len);
    }
    uint16_t crc = crc16_modbus(frame, BLE_FRAME_HEADER_LEN + data_len);
    frame[BLE_FRAME_HEADER_LEN + data_len] = (crc >> 8) & 0xFF;
    frame[BLE_FRAME_HEADER_LEN + data_len + 1] = crc & 0xFF;

    TUYA_BLE_HAL_LOGD("[TX] sn=%lu ack_sn=%lu cmd=0x%04X, data_len=%d, encrypt=0x%02X",
                      (unsigned long)send_sn, (unsigned long)ack_sn,
                      cmd, data_len, encrypt_mode);

    uint8_t *enc_pkt = state->tx_enc_pkt;
    uint16_t enc_pkt_len;

    if (encrypt_mode == ENCRYPTION_MODE_NONE) {
        enc_pkt[0] = ENCRYPTION_MODE_NONE;
        memcpy(&enc_pkt[1], frame, frame_len);
        enc_pkt_len = 1 + frame_len;
    } else {
        uint16_t enc_len;
        int ret = 0;
        uint8_t iv[16];
        uint8_t enc_key[16];
        if (encrypt_mode == ENCRYPTION_MODE_KEY_11 && !is_bound(state)) {
            memcpy(iv, state->server_rand, 16);
            memcpy(enc_key, state->key_11, 16);
        } else if (encrypt_mode == ENCRYPTION_MODE_KEY_14) {
            memcpy(iv, state->server_rand, 16);
            ret = generate_bound_key(state, false, enc_key);
            if (ret != 0) return ret;
        } else {
            if (random_fill(state, iv, sizeof(iv)) != 0) return -1;
            if (encrypt_mode == ENCRYPTION_MODE_KEY_12) {
                ret = generate_key_12(state->key_11, state->pair_rand, enc_key);
                if (ret != 0) return ret;
            } else if (encrypt_mode == ENCRYPTION_MODE_KEY_15) {
                ret = generate_bound_key(state, true, enc_key);
                if (ret != 0) return ret;
            }
        }

        enc_pkt[0] = encrypt_mode;
        memcpy(&enc_pkt[1], iv, 16);

        ret = aes_cbc_encrypt(enc_key, iv, frame, frame_len,
                              &enc_pkt[17], &enc_len);
        if (ret != 0) {
            TUYA_BLE_HAL_LOGE("Encryption failed, ret=%d", ret);
            return ret;
        }
        enc_pkt_len = 17 + enc_len;
    }

    unsigned slot = (state->tx_head + state->tx_count) % TUYA_BLE_TX_QUEUE_DEPTH;
    memcpy(state->tx_queue[slot], enc_pkt, enc_pkt_len);
    state->tx_queue_len[slot] = enc_pkt_len;
    if (!state->tx_count) state->tx_started_ms = state->now_ms;
    state->tx_count++;
    int rc = tuya_ble_prov_tx_ready(state);
    return rc == TUYA_BLE_SEND_BUSY ? 0 : rc;
}

static int tuya_ble_send(tuya_ble_prov_state_t *state, uint16_t cmd,
                         const uint8_t *data, uint16_t data_len, uint8_t mode)
{
    return send_frame_with_ack(state, cmd, data, data_len, mode,
                               state ? state->last_rx_sn : 0);
}

int tuya_ble_prov_send_report_frame(tuya_ble_prov_state_t *state, uint16_t cmd,
                                   const uint8_t *data, uint16_t len)
{
    /* Reports ride the bound KEY_15 session, which requires a handshake that
     * happened in the bound form (not the stale pre-bind unbound one). */
    if (!state || !state->handshake_bound) return -1;
    /* A full TX queue is transient, as for the other send APIs. */
    if (state->tx_count >= TUYA_BLE_TX_QUEUE_DEPTH) return TUYA_BLE_SEND_BUSY;
    return send_frame_with_ack(state, cmd, data, len, ENCRYPTION_MODE_KEY_15, 0);
}

int tuya_ble_prov_send_frame(tuya_ble_prov_state_t *state, uint16_t cmd,
                             const uint8_t *data, uint16_t data_len,
                             uint8_t encrypt_mode)
{
    return tuya_ble_send(state, cmd, data, data_len, encrypt_mode);
}

static int send_passthrough_cmd(tuya_ble_prov_state_t *state, uint16_t cmd,
                                const uint8_t *data, uint16_t len)
{
    if (!paired_session(state) || !data || !len || len > TUYA_BLE_PASSTHROUGH_MAX_LEN)
        return -1;
    if (state->tx_count >= TUYA_BLE_TX_QUEUE_DEPTH) return TUYA_BLE_SEND_BUSY;
    return send_frame_with_ack(state, cmd, data, len, session_mode(state), 0);
}

int tuya_ble_send_passthrough(tuya_ble_prov_state_t *state,
                              const uint8_t *data, uint16_t len)
{
    return send_passthrough_cmd(state, TUYA_BLE_CMD_DATA_PASSTHROUGH, data, len);
}

int tuya_ble_send_general_passthrough(tuya_ble_prov_state_t *state,
                                      const uint8_t *data, uint16_t len)
{
    return send_passthrough_cmd(state, TUYA_BLE_CMD_GENERAL_PASSTHROUGH, data, len);
}

int tuya_ble_send_voice_control(tuya_ble_prov_state_t *state, uint8_t opcode)
{
    if (!paired_session(state)) return -1;
    if (opcode != TUYA_BLE_VOICE_OP_REQUEST_START &&
        opcode != TUYA_BLE_VOICE_OP_REQUEST_STOP) {
        TUYA_BLE_HAL_LOGW("[PROTO] Voice control: opcode 0x%02X is not device-originated",
                          opcode);
        return -1;
    }
    /* A full TX queue is transient, as for the other send APIs. */
    if (state->tx_count >= TUYA_BLE_TX_QUEUE_DEPTH) return TUYA_BLE_SEND_BUSY;
    uint8_t payload[3] = {0, 0, opcode}; /* Version=0, Type=0 (reserved). */
    return tuya_ble_send(state, TUYA_BLE_CMD_VOICE_CTRL, payload, sizeof(payload),
                         session_mode(state));
}

/* AI voice data frame (cmd 0x0091): [Version=0][Sn:2 BE][Type]
 * [Flag][Length:2 BE][audio]. Type bit7 asks the App to skip the per-frame
 * response; Flag bits 3-0 carry the audio format from the Start Speech
 * parameter table. The whole frame rides the bounded TX queue like a
 * report, so a BUSY result just means retry with the same buffer. The App
 * dispatches 0x0031 as Alexa audio and 0x0091 as AI audio. */
int tuya_ble_send_voice_frame(tuya_ble_prov_state_t *state, uint16_t sn,
                              uint8_t format, const uint8_t *audio,
                              uint16_t len, bool need_response)
{
    if (!tuya_ble_prov_is_bound_session_ready(state) || !audio || !len) return -1;
    if (len > TUYA_BLE_TX_BUF_SIZE - 64) {
        TUYA_BLE_HAL_LOGW("[PROTO] Voice frame too long (%u bytes)", len);
        return -1;
    }
    if (state->tx_count >= TUYA_BLE_TX_QUEUE_DEPTH) return TUYA_BLE_SEND_BUSY;
    uint8_t payload[TUYA_BLE_TX_BUF_SIZE];
    payload[0] = 0;                              /* VERSION <= V5 */
    payload[1] = (uint8_t)(sn >> 8);
    payload[2] = (uint8_t)sn;
    payload[3] = need_response ? 0x00 : 0x80;    /* Type bit7: skip response */
    payload[4] = (uint8_t)(format & 0x0F);       /* Flag: audio format */
    payload[5] = (uint8_t)(len >> 8);
    payload[6] = (uint8_t)len;
    memcpy(payload + 7, audio, len);
    TUYA_BLE_HAL_LOGD("[PROTO] Voice frame: sn=%u format=%u %u bytes%s",
                      sn, format, len, need_response ? " (response wanted)" : "");
    return send_frame_with_ack(state, TUYA_BLE_CMD_VOICE_DATA, payload, (uint16_t)(len + 7),
                                ENCRYPTION_MODE_KEY_15, 0);
}

int tuya_ble_try_send_voice_frame(tuya_ble_prov_state_t *state, uint16_t sn,
                                  uint8_t format, const uint8_t *audio,
                                  uint16_t len, bool need_response)
{
    if (!tuya_ble_prov_is_bound_session_ready(state) || !audio || !len ||
        len > TUYA_BLE_TX_BUF_SIZE - 64) return -1;
    if (state->tx_count) return TUYA_BLE_SEND_BUSY;

    /* The BLE owner is serialized. Starting with an empty queue means the
     * only possible pending Packet is ours. Roll back only if the port has
     * accepted none of its bytes, preserving any in-progress transfer. */
    int rc = tuya_ble_send_voice_frame(state, sn, format, audio, len, need_response);
    if (rc || !state->tx_count || state->tx_offset) return rc;
    unsigned slot = state->tx_head;
    memset(state->tx_queue[slot], 0, state->tx_queue_len[slot]);
    state->tx_queue_len[slot] = 0;
    state->tx_count = 0;
    --state->sn;
    return TUYA_BLE_SEND_BUSY;
}

static void handle_dev_info_req(tuya_ble_prov_state_t *state, uint16_t cmd,
                                const uint8_t *data, uint16_t data_len)
{
    /* cmd/data/data_len feed only the protocol trace; keep -Wextra quiet when
     * the module ceiling compiles it out. */
    (void)cmd;
    (void)data;
    (void)data_len;
    TUYA_BLE_HAL_LOGD("[PROTO] TUYA_BLE_CMD_DEV_INFO, data_len=%d (pkt_len=%u)",
                      data_len, state->peer_pkt_len);
    TUYA_BLE_HAL_HEXDUMP(data, data_len > 32 ? 32 : data_len);

    state->handshake_ready = false;
    state->handshake_bound = false;
    state->paired = false;
    state->authenticated = false;
    state->connection_generation++;
    state->credentials_pending = false;
    state->wifi_scan_pending = false;
    state->wifi_scan_token = tuya_ble_next_scan_token(state->wifi_scan_token);
    if (random_fill(state, state->pair_rand, TUYA_BLE_PAIR_RAND_LEN) != 0) {
        TUYA_BLE_HAL_LOGE("[PROTO] pair_rand generation failed");
        return;
    }



    uint8_t resp[200];
    memset(resp, 0, sizeof(resp));

    resp[0] = 0x00;
    resp[1] = 0x00;
    resp[2] = TUYA_BLE_PROTOCOL_VER_HI;
    resp[3] = TUYA_BLE_PROTOCOL_VER_LO;
    resp[4] = 0x05;
    resp[5] = is_bound(state) ? 1 : 0;
    memcpy(&resp[6], state->pair_rand, TUYA_BLE_PAIR_RAND_LEN);

    int reg_key_ret = generate_register_key((const uint8_t *)state->cfg.auth_key,
                                            state->server_rand, &resp[14]);
    if (reg_key_ret != 0) return;
    TUYA_BLE_HAL_LOGD("[PROTO] register_key ret=%d", reg_key_ret);

    resp[52] = (state->cfg.comm_ability >> 8) & 0xFF;
    resp[53] = state->cfg.comm_ability & 0xFF;
    /* Flag2: bits 1/2 carry the V2 secret flags; bit 5 marks the Hey Tuya
     * capability (protocol cmd 0x0000 flag2, PV >= 4.8) and rides only when
     * the integrator registered the voice_control callback, so products
     * without voice stay byte-identical. */
    resp[54] = (uint8_t)((SECRET_V2_SUPPORTED ? 0x02 : 0) | (SECRET_V2_EXECUTED ? 0x04 : 0)
                         | (state->cfg.voice_control ? 0x20 : 0));
    resp[83] = 0x01;
    /* 3-byte big-endian device capability; zero config keeps the legacy
     * fixed byte so existing products stay byte-identical. */
    uint32_t caps = state->cfg.dev_capability ? state->cfg.dev_capability
                                              : TUYA_BLE_DEV_CAP_LEGACY;
    resp[85] = (uint8_t)(caps >> 16);
    resp[86] = (uint8_t)(caps >> 8);
    resp[87] = (uint8_t)caps;
    resp[95] = TUYA_BLE_ID_LEN;
    memset(&resp[96], 0, TUYA_BLE_ID_LEN);

    uint8_t payload_len = 96 + TUYA_BLE_ID_LEN;
    resp[payload_len++] = 0x08;
    payload_len = payload_len + 0x08;
    resp[payload_len++] = 0x08;
    payload_len = payload_len + 0x08;
    uint16_t pkt_len = state->peer_pkt_len;
    TUYA_BLE_HAL_LOGD("[PROTO] pkt_len=%d", pkt_len);

    if (pkt_len < 256) {
        resp[payload_len++] = 1;
        resp[payload_len++] = pkt_len & 0xFF;
    } else {
        resp[payload_len++] = 2;
        resp[payload_len++] = (pkt_len >> 8) & 0xFF;
        resp[payload_len++] = pkt_len & 0xFF;
    }

    if (state->cfg.wifi_scan_request != NULL && !is_bound(state)) {
        resp[payload_len++] = 0;
        resp[payload_len++] = 1;
        resp[payload_len++] = COMBOS_FLAG_WIFI_LIST | COMBOS_FLAG_NCFG_STAT;
    }

    TUYA_BLE_HAL_LOGD("[PROTO] DevInfo response, %d bytes", payload_len);
    state->handshake_ready = tuya_ble_send(state, TUYA_BLE_CMD_DEV_INFO, resp,
                                          payload_len, is_bound(state) ? ENCRYPTION_MODE_KEY_14 : ENCRYPTION_MODE_KEY_11) == 0;
    state->handshake_bound = state->handshake_ready && is_bound(state);
    TUYA_BLE_HAL_LOGD("[PROTO] handshake_ready=%d", state->handshake_ready);
}

/* v4.4 single-mode binding: BLE ID[16], legacy login[6], virtual ID[22],
 * beacon length[1], optional beacon[16], source[1], login[16], secret[16],
 * verify[4]. The beacon length moves the trailing fields (82 or 98 bytes).
 *
 * v4.8 apps (device-info PV >= 4.8) always append one AppFlagLength byte
 * after verify[4] -- even when the value is 0 -- plus AppFlagLength bytes of
 * AppFlag when nonzero (bit 0: the App asks for the transparent DP channel;
 * only sent when the device advertised capability bit 19), and for
 * mesh-control products (capability bit 21, provisioning connection only) a
 * node_id_len + node_id + net_key_len + net_key tail. A frame that ends
 * exactly at verify[4] is a legacy 4.4 app. Anything after the AppFlag that
 * fails to parse as the complete mesh tail is rejected outright. */
#define PAIR_V48_APP_FLAG_MAX 2
#define PAIR_V48_NODE_ID_MAX  8
#define PAIR_V48_NET_KEY_MAX  32

static bool add_hex_json_field(cJSON *root, const char *key,
                               const uint8_t *bytes, size_t len)
{
    static const char digits[] = "0123456789abcdef";
    char hex[2 * PAIR_V48_NET_KEY_MAX + 1];
    if (len > PAIR_V48_NET_KEY_MAX) return false;
    for (size_t i = 0; i < len; ++i) {
        hex[2 * i] = digits[bytes[i] >> 4];
        hex[2 * i + 1] = digits[bytes[i] & 15];
    }
    hex[2 * len] = '\0';
    return cJSON_AddStringToObject(root, key, hex) != NULL;
}

static int accept_pair_binding(tuya_ble_prov_state_t *state, const uint8_t *data,
                               uint16_t data_len, char local[17], char secret[17],
                               bool *app_dp_transport)
{
    if (!state->cfg.activation_info || data_len < 82) return -1;
    size_t beacon_len = data[44];
    if ((beacon_len != 0 && beacon_len != 16) || data_len < 82 + beacon_len)
        return -1;
    size_t key_offset = 46 + beacon_len;
    /* The field is fixed-width, but BLE-only Apps also send a shorter virtual
     * ID padded with zeros (observed: 16-byte ID plus six zero bytes). */
    size_t dev_id_len = 0;
    while (dev_id_len < 22 && data[22 + dev_id_len]) ++dev_id_len;
    if (!dev_id_len || memchr(data + key_offset, 0, 32)) return -1;
    for (size_t i = dev_id_len; i < 22; ++i) if (data[22 + i]) return -1;

    /* Field diagnostics: the virtual ID is public identity (it also rides
     * the persisted JSON); the login/secret credentials stay redacted. */
    TUYA_BLE_HAL_LOGD("[PROTO] Pair binding fields: vID=%.*s beacon_len=%u "
                      "login[16]+secret[16] present (values redacted)",
                      (int)dev_id_len, (const char *)&data[22], (unsigned)beacon_len);

    uint8_t material[64], digest[16];
    memcpy(material, data + key_offset, 32);
    memcpy(material + 32, state->cfg.auth_key, AUTH_KEY_LEN);
    int rc = md5_hash(material, sizeof(material), digest);
    memset(material, 0, sizeof(material));
    if (rc != 0) return -1;
    uint8_t mismatch = 0;
    for (size_t i = 0; i < 4; ++i) mismatch |= digest[i] ^ data[key_offset + 32 + i];
    if (mismatch) {
        TUYA_BLE_HAL_LOGW("[PROTO] Pair binding verification failed");
        return -1;
    }

    /* v4.8 extension tail (see the block comment above). */
    size_t base = key_offset + 36; /* verify[4] ends the v4.4 body */
    uint16_t app_flag = 0;
    bool dp_transport = false;
    size_t node_id_len = 0, net_key_len = 0;
    const uint8_t *node_id = NULL, *net_key = NULL;
    if (data_len > base) {
        size_t off = base;
        uint8_t app_flag_len = data[off++];
        if (app_flag_len > PAIR_V48_APP_FLAG_MAX || off + app_flag_len > data_len) {
            TUYA_BLE_HAL_LOGW("[PROTO] Pair binding rejected: bad AppFlagLength=%u", app_flag_len);
            return -1;
        }
        for (size_t i = 0; i < app_flag_len; ++i)
            app_flag = (uint16_t)((app_flag << 8) | data[off + i]);
        off += app_flag_len;
        dp_transport = (app_flag & 0x0001) != 0;
        if (off < data_len) {
            /* Mesh tail must consume the rest of the frame exactly. */
            node_id_len = data[off++];
            if (node_id_len > PAIR_V48_NODE_ID_MAX || off + node_id_len + 1 > data_len) {
                TUYA_BLE_HAL_LOGW("[PROTO] Pair binding rejected: bad node_id_len=%u",
                                  (unsigned)node_id_len);
                return -1;
            }
            node_id = &data[off];
            off += node_id_len;
            net_key_len = data[off++];
            if (net_key_len > PAIR_V48_NET_KEY_MAX || off + net_key_len != data_len) {
                TUYA_BLE_HAL_LOGW("[PROTO] Pair binding rejected: bad ble_net_key_len=%u",
                                  (unsigned)net_key_len);
                return -1;
            }
            net_key = &data[off];
        }
        TUYA_BLE_HAL_LOGD("[PROTO] Pair v4.8 tail: app_flag_len=%u app_flag=0x%04X "
                          "dp_transport=%u mesh(node_id=%u, net_key=%u bytes)",
                          app_flag_len, app_flag, dp_transport ? 1u : 0u,
                          (unsigned)node_id_len, (unsigned)net_key_len);
    } else {
        TUYA_BLE_HAL_LOGD("[PROTO] Pair v4.4 body ends at verify (no v4.8 tail)");
    }

    char dev_id[23] = {0};
    memcpy(dev_id, data + 22, dev_id_len);
    memcpy(local, data + key_offset, 16);
    memcpy(secret, data + key_offset + 16, 16);
    /* Reuse the activation persistence boundary. Binary pair requests carry no
     * schema. Expose equivalent JSON for consumers that save info.json.
     * The v4.8 negotiation facts ride along when the App sent them. */
    cJSON *root = cJSON_CreateObject();
    if (!root) return -1;
    if (!cJSON_AddStringToObject(root, "devID", dev_id) ||
        !cJSON_AddStringToObject(root, "localKey", local) ||
        !cJSON_AddStringToObject(root, "secKey", secret)) {
        cJSON_Delete(root);
        return -1;
    }
    if (data_len > base) {
        if (!cJSON_AddNumberToObject(root, "appFlag", app_flag) ||
            (node_id && !add_hex_json_field(root, "nodeId", node_id, node_id_len)) ||
            (net_key && !add_hex_json_field(root, "bleNetKey", net_key, net_key_len))) {
            cJSON_Delete(root);
            return -1;
        }
    }
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return -1;
    tuya_ble_activation_info_t info = {
        .dev_id = dev_id, .local_key = local, .secret_key = secret, .json = json,
    };
    rc = state->cfg.activation_info(&info, state->cfg.activation_ctx);
    cJSON_free(json);
    if (rc == 0 && app_dp_transport) *app_dp_transport = dp_transport;
    return rc;
}

static void handle_pair_req(tuya_ble_prov_state_t *state, uint16_t cmd,
                            const uint8_t *data, uint16_t data_len)
{
    (void)cmd;
    /* Pair forms: 16 bytes = BLE ID only; 82/98 = v4.4 credential
     * binding; longer carries the v4.8 AppFlag/mesh tail. */
    TUYA_BLE_HAL_LOGD("[PROTO] TUYA_BLE_CMD_PAIR, data_len=%d (%s)", data_len,
                      data_len <= TUYA_BLE_ID_LEN ? "BLE ID pair" :
                      data_len <= 98 ? "v4.4 credential binding" : "extended binding");

    uint8_t result = data_len < TUYA_BLE_ID_LEN ? 0x01 : 0x00;
    if (data_len >= TUYA_BLE_ID_LEN) {
        if (memcmp(data, state->ble_id, TUYA_BLE_ID_LEN) != 0) {
            TUYA_BLE_HAL_LOGW("[PROTO] BLE ID mismatch in pair request!");

            result = 0x01;
        }
    }

    char local[17] = {0}, secret[17] = {0};
    bool pair_dp_transport = false;
    bool install_binding = result == 0 && !is_bound(state) &&
        state->cfg.comm_ability == TUYA_BLE_COMM_ABILITY_BLE && data_len > TUYA_BLE_ID_LEN;
    if (install_binding &&
        accept_pair_binding(state, data, data_len, local, secret, &pair_dp_transport) != 0) {
        TUYA_BLE_HAL_LOGW("[PROTO] Pair binding rejected (len=%u)", data_len);
        result = 0x01;
        install_binding = false;
    }

    if (result == 0x00) {
        state->paired = true;
        state->authenticated = true;
        TUYA_BLE_HAL_LOGI("[PROTO] Paired successfully");
    }

    uint8_t resp[1] = {result == 0 && is_bound(state) ? 2 : result};
    if (tuya_ble_send(state, TUYA_BLE_CMD_PAIR, resp, 1, session_mode(state)) != 0) {
        TUYA_BLE_HAL_LOGE("[PROTO] Pair response send failed");
        state->paired = state->authenticated = false;
        return;
    }

    if (install_binding) {
        /* The first pair ACK belongs to KEY_12. Install only after it has been
         * encrypted and queued; close() then retains the bound credentials. */
        if (tuya_ble_prov_bind(state, local, secret) == 0) {
            /* A verified pair request authenticated both the current handshake
             * and the delivered credentials. The real App continues this same
             * connection with KEY_15 derived using the existing pair_rand.
             * A direct call to tuya_ble_prov_bind() requires a fresh handshake. */
            state->app_dp_transport = pair_dp_transport;
            state->handshake_bound = true;
            state->paired = true;
            state->authenticated = true;
            TUYA_BLE_HAL_LOGI("[PROTO] Pair binding installed; bound session ready");
        }
    }

    if (state->paired &&
        (state->cfg.comm_ability & (TUYA_BLE_COMM_ABILITY_2_4_GHZ | TUYA_BLE_COMM_ABILITY_5_GHZ))) {
        uint8_t net_stat = 0x00;
        tuya_ble_send(state, TUYA_BLE_CMD_NET_STAT, &net_stat, 1, session_mode(state));
    }
}

void tuya_ble_prov_flush_pending(tuya_ble_prov_state_t *state)
{
    if (state->tx_count) return;
    if (state->unbind_pending) {
        (void)tuya_ble_prov_unbind(state);
        return;
    }
    if (state->credentials_pending) {
        state->credentials_pending = false;
        if (state->cfg.cb) state->cfg.cb(&state->creds);
    }
}

/* Parse the WiFi-credentials JSON carried by both credential channels -- the
 * legacy transparent channel (0x801B) and the direct provisioning command
 * (0x0021) -- validate its fields, and commit them to state->creds. Both
 * channels carry the same {ssid, pwd, token} object. Returns 0 on success,
 * -1 on parse or validation failure (creds untouched). */
static int wifi_creds_from_json(tuya_ble_prov_state_t *state, const char *json_str)
{
    cJSON *root = cJSON_ParseWithOpts(json_str, NULL, true);
    if (root == NULL) {
        TUYA_BLE_HAL_LOGE("[PROTO] WiFi credentials JSON parse failed");
        return -1;
    }

    cJSON *ssid = cJSON_GetObjectItemCaseSensitive(root, "ssid");
    cJSON *pwd = cJSON_GetObjectItemCaseSensitive(root, "pwd");
    cJSON *token = cJSON_GetObjectItemCaseSensitive(root, "token");
    if (!cJSON_IsObject(root) || !cJSON_IsString(ssid) || !cJSON_IsString(pwd) ||
        !cJSON_IsString(token) || !ssid->valuestring[0] || !token->valuestring[0] ||
        strlen(ssid->valuestring) > TUYA_BLE_SSID_MAX_LEN ||
        strlen(pwd->valuestring) > TUYA_BLE_PASSWORD_MAX_LEN ||
        strlen(token->valuestring) > TUYA_BLE_TOKEN_MAX_LEN) {
        TUYA_BLE_HAL_LOGW("[PROTO] WiFi JSON rejected field validation");
        cJSON_Delete(root);
        return -1;
    }
    memset(&state->creds, 0, sizeof(state->creds));
    strcpy(state->creds.ssid, ssid->valuestring);
    strcpy(state->creds.password, pwd->valuestring);
    strcpy(state->creds.token, token->valuestring);

    cJSON_Delete(root);
    return 0;
}

/* Shared core: validate the bare JSON span, parse it into creds, send the
 * channel's ACK, and fire delivery. Each channel normalizes its own wire
 * format to (json, json_len) and picks the ACK; this core has no cmd branch. */
static void commit_wifi_credentials(tuya_ble_prov_state_t *state,
                                    const uint8_t *json, uint16_t json_len,
                                    uint16_t ack_cmd, const uint8_t *ack_data,
                                    uint16_t ack_len)
{
    if (state->credentials_pending) {
        TUYA_BLE_HAL_LOGW("[PROTO] Credentials awaiting acknowledgement; ignoring replacement");
        return;
    }

    char json_str[WIFI_CREDS_JSON_CAPACITY];
    if (json_len == 0 || json_len >= sizeof(json_str) || memchr(json, '\0', json_len)) {
        TUYA_BLE_HAL_LOGW("[PROTO] WiFi credentials JSON empty, too long or contains NUL (%u)", json_len);
        return;
    }
    memcpy(json_str, json, json_len);
    json_str[json_len] = '\0';

    if (wifi_creds_from_json(state, json_str) != 0) {
        return;
    }

    if (tuya_ble_send(state, ack_cmd, ack_data, ack_len, ENCRYPTION_MODE_KEY_12) != 0) {
        TUYA_BLE_HAL_LOGE("[PROTO] Credentials ACK send failed");
        return;
    }

    state->credentials_pending = true;
    tuya_ble_prov_flush_pending(state);
}

/* BT device-info query (0x0060, V6 doc, added in V4.4-beta2): dual-mode BT state
 * probe. The App parses the response as status[1], MAC[6], ability[1]
 * (bit0 CTKD), bond[1] (bit0 paired), connect[1] (0 disconnected / 1
 * connecting / 2 connected), name_len[1], BT name (UTF-8). Leaving it
 * unanswered stalls App flows that wait on this query. */
static void handle_bt_dev_info_req(tuya_ble_prov_state_t *state, uint16_t cmd,
                                   const uint8_t *data, uint16_t data_len)
{
    (void)cmd;
    (void)data;
    (void)data_len;
    TUYA_BLE_HAL_LOGD("[PROTO] TUYA_BLE_CMD_BT_DEV_INFO");

    tuya_ble_bt_info_t info = {0};
    uint8_t resp[11 + TUYA_BLE_BT_NAME_MAX_LEN] = {1};
    uint16_t resp_len = 11;
    static const uint8_t zero_mac[6] = {0};
    if (state->cfg.bt_info && state->cfg.bt_info(&info, state->cfg.bt_info_ctx) == 0 &&
        info.name_len <= sizeof(info.name) && info.connection_state <= 2 &&
        memcmp(info.mac, zero_mac, sizeof(zero_mac)) != 0) {
        resp[0] = 0;
        memcpy(resp + 1, info.mac, sizeof(info.mac));
        resp[7] = info.ctkd;
        resp[8] = info.paired;
        resp[9] = info.connection_state;
        resp[10] = info.name_len;
        memcpy(resp + 11, info.name, info.name_len);
        resp_len += info.name_len;
    }

    if (tuya_ble_send(state, TUYA_BLE_CMD_BT_DEV_INFO, resp, resp_len,
                      session_mode(state)) != 0) {
        TUYA_BLE_HAL_LOGE("[PROTO] BT device-info response send failed");
    }
}

/* Protocol section 8.34 (0x001D) and general data passthrough (0x0023) leave
 * the payload format to the App. Deliver only the declared bytes; no DP/JSON
 * parsing or automatic reply is defined. */
static void handle_passthrough(tuya_ble_prov_state_t *state, uint16_t cmd,
                               const uint8_t *data, uint16_t len)
{
    if (!len || len > TUYA_BLE_PASSTHROUGH_MAX_LEN) {
        TUYA_BLE_HAL_LOGW("[PROTO] Passthrough CMD=0x%04X length rejected (%u)",
                          cmd, len);
        return;
    }
    bool general = (cmd == TUYA_BLE_CMD_GENERAL_PASSTHROUGH);
    void (*cb)(const uint8_t *, size_t, void *) =
        general ? state->cfg.general_passthrough : state->cfg.passthrough;
    void *ctx = general ? state->cfg.general_passthrough_ctx
                        : state->cfg.passthrough_ctx;
    if (!cb) {
        TUYA_BLE_HAL_LOGW("[PROTO] Passthrough CMD=0x%04X without a callback", cmd);
        return;
    }
    cb(data, len, ctx);
}

/* Hey Tuya voice-mode control (0x0094): a 3-byte [Version][Type][Opcode]
 * payload, both directions, in the established session. The App sends
 * START_RECORD / STOP_RECORD / ERROR_NOTIFY; the device asks for a turn
 * with REQUEST_START / REQUEST_STOP via tuya_ble_send_voice_control(). There
 * is no same-frame business ACK — the App answers a request with a fresh
 * 0x0094 frame — so this handler only ACKs at the frame level (1-byte 0),
 * mirroring how the App treats inbound device-originated opcodes: consumed,
 * logged, not echoed. */
static void handle_voice_control(tuya_ble_prov_state_t *state, uint16_t cmd,
                                 const uint8_t *data, uint16_t data_len)
{
    (void)cmd;
    TUYA_BLE_HAL_LOGD("[PROTO] TUYA_BLE_CMD_VOICE_CTRL (%d bytes)", data_len);

    if (!state->cfg.voice_control) {
        TUYA_BLE_HAL_LOGW("[PROTO] Voice control without a callback");
        return;
    }
    if (data_len < 3) {
        TUYA_BLE_HAL_LOGW("[PROTO] Voice control payload too short (%u)", data_len);
        return;
    }
    uint8_t version = data[0], type = data[1], opcode = data[2];
    if (version != 0) {
        TUYA_BLE_HAL_LOGW("[PROTO] Unsupported voice control version %u", version);
    } else if (type == TUYA_BLE_VOICE_TYPE_ERROR) {
        if (opcode <= 6)
            state->cfg.voice_control(opcode, version, type, state->cfg.voice_ctx);
    } else if (type == TUYA_BLE_VOICE_TYPE_CONTROL) {
        switch (opcode) {
        case TUYA_BLE_VOICE_OP_START_RECORD:
        case TUYA_BLE_VOICE_OP_STOP_RECORD:
        case TUYA_BLE_VOICE_OP_HEARTBEAT:
        case TUYA_BLE_VOICE_OP_ERROR_NOTIFY:
            state->cfg.voice_control(opcode, version, type, state->cfg.voice_ctx);
            break;
        default:
            TUYA_BLE_HAL_LOGW("[PROTO] Unsupported inbound voice control opcode 0x%02X", opcode);
            break;
        }
    }
    /* Frame-level ACK keeps the App's publish callback from waiting. */
    uint8_t ack = 0x00;
    if (tuya_ble_send(state, TUYA_BLE_CMD_VOICE_CTRL, &ack, 1,
                      session_mode(state)) != 0) {
        TUYA_BLE_HAL_LOGE("[PROTO] Voice control ACK send failed");
    }
}

static void handle_unbind_req(tuya_ble_prov_state_t *state, uint16_t cmd,
                              const uint8_t *data, uint16_t data_len)
{
    (void)data;
    (void)data_len;
    TUYA_BLE_HAL_LOGI("[PROTO] Unbind/Device reset, CMD=0x%04X", cmd);

    uint8_t result = is_bound(state) && state->cfg.unbound ? 0x00 : 0x01;
    bool prepared = false;
    if (result == 0 && state->cfg.prepare_unbind) {
        prepared = state->cfg.prepare_unbind(state->cfg.unbound_ctx) == 0;
        if (!prepared) result = 0x01;
    }
    int rc = tuya_ble_send(state, cmd, &result, 1, session_mode(state));
    if (rc != 0) {
        TUYA_BLE_HAL_LOGE("[PROTO] Unbind ACK send failed");
    }
    if (prepared || (rc == 0 && result == 0)) {
        state->unbind_pending = true;
        tuya_ble_prov_flush_pending(state);
    }
}

/* General transparent downlink channel (0x801B): a two-byte flag plus a
 * two-byte subcommand select the function. Only the WiFi-config subcommand
 * (0x0001) is handled today; other subcommands are reserved. */
static void handle_transparent_downlink(tuya_ble_prov_state_t *state, uint16_t cmd,
                                        const uint8_t *data, uint16_t data_len)
{
    (void)cmd;
    if (data_len < 4) {
        TUYA_BLE_HAL_LOGW("[PROTO] Transparent data too short");
        return;
    }
    uint16_t flag = (data[0] << 8) | data[1];
    uint16_t subcmd = (data[2] << 8) | data[3];
    if (flag != 0x0000) {
        TUYA_BLE_HAL_LOGW("[PROTO] Unexpected transparent flag 0x%04X", flag);
        return;
    }
    switch (subcmd) {
    case 0x0001: { /* WiFi credentials */
        const uint8_t ack[] = {0x00, 0x00, 0x00, 0x01, 0x00};
        commit_wifi_credentials(state, data + 4, data_len - 4,
                                TUYA_BLE_CMD_TRANSPARENT_UPLINK, ack, sizeof(ack));
        break;
    }
    default:
        TUYA_BLE_HAL_LOGW("[PROTO] Unhandled transparent subcommand 0x%04X", subcmd);
        break;
    }
}

/* 0x0021 direct WiFi-config command (protocol 8.37): bare JSON with exactly
 * one trailing NUL; acknowledged with a single STATE byte (0 = accepted). */
static void handle_direct_wifi_credentials(tuya_ble_prov_state_t *state, uint16_t cmd,
                                           const uint8_t *data, uint16_t data_len)
{
    (void)cmd;
    /* The direct command (protocol 8.37) carries bare JSON; a terminating NUL
     * is optional and senders vary, so strip any trailing NUL(s).
     * commit_wifi_credentials() rejects an empty or NUL-embedding body. */
    while (data_len > 0 && data[data_len - 1] == '\0') {
        data_len--;
    }
    const uint8_t ack[] = {0x00}; /* STATE: 0 = accepted */
    commit_wifi_credentials(state, data, data_len,
                            TUYA_BLE_CMD_DIRECT_CREDS, ack, sizeof(ack));
}

static void handle_bigdata_downlink(tuya_ble_prov_state_t *state, uint16_t cmd,
                                    const uint8_t *data, uint16_t data_len)
{
    (void)cmd;
    (void)tuya_ble_bigdata_on_downlink(state, data, data_len);
}

static void handle_voice_data_reply(tuya_ble_prov_state_t *state, uint16_t cmd,
                                    const uint8_t *data, uint16_t data_len)
{
    (void)state;
    (void)cmd;
    (void)data;
    /* App-to-device 0x0091 carries only the per-frame status reply
     * [Version][Sn:2][Type][Flag][Status]; frames are sent with the
     * response-skipping bit, so log the reply and stay quiet. */
    if (data_len >= 6) {
        TUYA_BLE_HAL_LOGD("[PROTO] Voice frame reply: sn=%u status=%u",
                          (unsigned)((data[1] << 8) | data[2]), data[5]);
    }
}

static void handle_voice_play(tuya_ble_prov_state_t *state, uint16_t cmd,
                              const uint8_t *data, uint16_t data_len)
{
    (void)cmd;
    if (data_len < 7) {
        TUYA_BLE_HAL_LOGW("[PROTO] Voice downlink too short (%u)", data_len);
        return;
    }
    uint8_t version = data[0];
    uint16_t sn = ((uint16_t)data[1] << 8) | data[2];
    uint8_t type = data[3];
    uint8_t flag = data[4];
    uint16_t audio_len = ((uint16_t)data[5] << 8) | data[6];
    if (version != 0 || !audio_len || (size_t)audio_len + 7 != data_len) {
        TUYA_BLE_HAL_LOGW("[PROTO] Voice downlink malformed: ver=%u len=%u total=%u hdr=%02X %02X %02X %02X %02X %02X %02X",
                          version, audio_len, data_len,
                          data[0], data[1], data[2], data[3], data[4], data[5], data[6]);
        return;
    }
    uint8_t status = 1;
    if (!state->cfg.voice_data) {
        TUYA_BLE_HAL_LOGW("[PROTO] Voice downlink without a callback");
    } else if (state->cfg.voice_data(sn, (uint8_t)(flag & 0x0F), data + 7,
                                     audio_len, state->cfg.voice_data_ctx) == 0) {
        status = 0;
    }
    if (!(type & 0x80)) {
        uint8_t reply[6] = {version, data[1], data[2], type, flag, status};
        if (tuya_ble_send(state, TUYA_BLE_CMD_VOICE_PLAY, reply, sizeof(reply),
                          ENCRYPTION_MODE_KEY_15) != 0) {
            TUYA_BLE_HAL_LOGE("[PROTO] Voice downlink reply send failed");
        }
    }
}

static void handle_dp_frame(tuya_ble_prov_state_t *state, uint16_t cmd,
                            const uint8_t *data, uint16_t data_len)
{
    (void)tuya_ble_dp_on_frame(state, cmd, data, data_len);
}

typedef enum {
    CMD_GATE_DEV_INFO,
    CMD_GATE_PAIR,
    CMD_GATE_PROVISIONING,
    CMD_GATE_SESSION,
    CMD_GATE_BOUND,
} cmd_gate_t;

typedef void (*cmd_handler_fn)(tuya_ble_prov_state_t *state, uint16_t cmd,
                               const uint8_t *data, uint16_t data_len);

typedef struct {
    uint16_t cmd;
    cmd_gate_t gate;
    cmd_handler_fn handler;
} cmd_entry_t;

static const cmd_entry_t k_cmd_table[] = {
    { TUYA_BLE_CMD_DEV_INFO,             CMD_GATE_DEV_INFO,     handle_dev_info_req },
    { TUYA_BLE_CMD_PAIR,                 CMD_GATE_PAIR,         handle_pair_req },
    { TUYA_BLE_CMD_TRANSPARENT_DOWNLINK, CMD_GATE_PROVISIONING, handle_transparent_downlink },
    { TUYA_BLE_CMD_DIRECT_CREDS,         CMD_GATE_PROVISIONING, handle_direct_wifi_credentials },
    { TUYA_BLE_CMD_BIGDATA_DOWNLINK,     CMD_GATE_PROVISIONING, handle_bigdata_downlink },
    { TUYA_BLE_CMD_DATA_PASSTHROUGH,     CMD_GATE_SESSION,      handle_passthrough },
    { TUYA_BLE_CMD_GENERAL_PASSTHROUGH,  CMD_GATE_SESSION,      handle_passthrough },
    { TUYA_BLE_CMD_VOICE_CTRL,           CMD_GATE_SESSION,      handle_voice_control },
    { TUYA_BLE_CMD_BT_DEV_INFO,          CMD_GATE_SESSION,      handle_bt_dev_info_req },
    { TUYA_BLE_CMD_UNBIND,               CMD_GATE_SESSION,      handle_unbind_req },
    { TUYA_BLE_CMD_DEVICE_RESET,         CMD_GATE_SESSION,      handle_unbind_req },
    { TUYA_BLE_CMD_DP_WRITE,             CMD_GATE_BOUND,        handle_dp_frame },
    { TUYA_BLE_CMD_DP_QUERY,             CMD_GATE_BOUND,        handle_dp_frame },
    { TUYA_BLE_CMD_DP_REPORT,            CMD_GATE_BOUND,        handle_dp_frame },
    { TUYA_BLE_CMD_DP_REPORT_TIME,       CMD_GATE_BOUND,        handle_dp_frame },
    { TUYA_BLE_CMD_VOICE_DATA,           CMD_GATE_BOUND,        handle_voice_data_reply },
    { TUYA_BLE_CMD_VOICE_PLAY,           CMD_GATE_BOUND,        handle_voice_play },
};

static const cmd_entry_t *find_cmd_entry(uint16_t cmd)
{
    for (size_t i = 0; i < sizeof(k_cmd_table) / sizeof(k_cmd_table[0]); ++i) {
        if (k_cmd_table[i].cmd == cmd) return &k_cmd_table[i];
    }
    return NULL;
}

static bool authorize_cmd(tuya_ble_prov_state_t *state, cmd_gate_t gate,
                          uint16_t cmd, uint8_t encrypt_mode,
                          const uint8_t *packet, const uint8_t candidate_key[16],
                          const uint8_t *data, uint16_t data_len)
{
    (void)cmd;
    switch (gate) {
    case CMD_GATE_DEV_INFO: {
        uint8_t info_mode = is_bound(state) ? ENCRYPTION_MODE_KEY_14 : ENCRYPTION_MODE_KEY_11;
        if (encrypt_mode != info_mode || state->tx_count || data_len < 2) {
            TUYA_BLE_HAL_LOGW("[RX] DevInfo gate: mode=0x%02X tx=%d len=%u",
                              encrypt_mode, state->tx_count, data_len);
            return false;
        }
        uint16_t peer = ((uint16_t)data[0] << 8) | data[1];
        if (peer < 20 || peer > TUYA_BLE_TX_BUF_SIZE) {
            TUYA_BLE_HAL_LOGW("[RX] DevInfo peer_pkt_len=%u out of range", peer);
            return false;
        }
        memcpy(state->server_rand, packet + 1, 16);
        memcpy(state->key_11, candidate_key, 16);
        state->peer_pkt_len = peer;
        return true;
    }
    case CMD_GATE_PAIR:
        if (encrypt_mode != session_mode(state) || !state->handshake_ready ||
            state->authenticated || data_len < TUYA_BLE_ID_LEN) {
            TUYA_BLE_HAL_LOGW("[RX] Pair gate: mode=0x%02X hs=%d auth=%d len=%u",
                              encrypt_mode, state->handshake_ready, state->authenticated, data_len);
            return false;
        }
        return true;
    case CMD_GATE_PROVISIONING:
        if (is_bound(state) || encrypt_mode != ENCRYPTION_MODE_KEY_12 || !paired_session(state)) {
            TUYA_BLE_HAL_LOGW("[RX] Provisioning CMD=0x%04X gate: mode=0x%02X", cmd, encrypt_mode);
            return false;
        }
        return true;
    case CMD_GATE_SESSION:
        if (encrypt_mode != session_mode(state) || !paired_session(state)) {
            TUYA_BLE_HAL_LOGW("[RX] Session CMD=0x%04X gate: mode=0x%02X", cmd, encrypt_mode);
            return false;
        }
        return true;
    case CMD_GATE_BOUND:
        if (encrypt_mode != ENCRYPTION_MODE_KEY_15 ||
            !tuya_ble_prov_is_bound_session_ready(state)) {
            TUYA_BLE_HAL_LOGW("[RX] Bound CMD=0x%04X gate: mode=0x%02X", cmd, encrypt_mode);
            return false;
        }
        return true;
    }
    return false;
}

void tuya_ble_recv(tuya_ble_prov_state_t *state, const uint8_t *packet, uint16_t packet_len)
{
    if (state->unbind_pending) return;
    TUYA_BLE_HAL_LOGD("[RX] packet_len=%d", packet_len);

    if (packet_len < 2) {
        TUYA_BLE_HAL_LOGW("[RX] Packet too short (%u)", packet_len);
        return;
    }

    uint8_t encrypt_mode = packet[0];
    TUYA_BLE_HAL_LOGD("[RX] encrypt_mode=0x%02X", encrypt_mode);

    uint8_t candidate_key[16] = {0};
    uint8_t *frame = state->rx_frame;
    uint16_t frame_len;

    if (encrypt_mode == ENCRYPTION_MODE_NONE) {
        frame_len = packet_len - 1;
        if (frame_len > sizeof(state->rx_frame)) {
            TUYA_BLE_HAL_LOGW("[RX] plaintext frame too large: %u > %u",
                              (unsigned)frame_len, (unsigned)sizeof(state->rx_frame));
            return;
        }
        memcpy(frame, &packet[1], frame_len);
    } else {
        if (packet_len < 18) {
            TUYA_BLE_HAL_LOGW("[RX] Encrypted packet too short (%u)", packet_len);
            return;
        }
        const uint8_t *iv = &packet[1];
        const uint8_t *enc_data = &packet[17];
        uint16_t enc_len = packet_len - 17;

        uint8_t dec_key[16];
        int ret = 0;
        if (encrypt_mode == ENCRYPTION_MODE_KEY_11 && !is_bound(state)) {
            ret = generate_key_11((const uint8_t *)state->cfg.auth_key,
                                  state->ble_id, iv, dec_key);
            if (ret != 0) {
                TUYA_BLE_HAL_LOGE("[RX] key_11 derive failed, ret=%d", ret);
                return;
            }
            memcpy(candidate_key, dec_key, 16);

        } else if (encrypt_mode == ENCRYPTION_MODE_KEY_12 && !is_bound(state)) {
            if (!state->handshake_ready) {
                TUYA_BLE_HAL_LOGW("[RX] KEY_12 packet before handshake ready");
                return;
            }
            ret = generate_key_12(state->key_11, state->pair_rand, dec_key);
            if (ret != 0) {
                TUYA_BLE_HAL_LOGE("[RX] key_12 derive failed, ret=%d", ret);
                return;
            }
        } else if (encrypt_mode == ENCRYPTION_MODE_KEY_14 && is_bound(state)) {
            ret = generate_bound_key(state, false, dec_key);
            if (ret != 0) return;
        } else if (encrypt_mode == ENCRYPTION_MODE_KEY_15 && is_bound(state)) {
            if (!state->handshake_ready || !state->handshake_bound) return;
            ret = generate_bound_key(state, true, dec_key);
            if (ret != 0) return;
        } else {
            TUYA_BLE_HAL_LOGW("[RX] Unsupported encrypt_mode=0x%02X", encrypt_mode);
            return;
        }

        TUYA_BLE_HAL_HEXDUMP(packet, packet_len > 64 ? 64 : packet_len);
        ret = aes_cbc_decrypt(dec_key, iv, enc_data, enc_len,
                              frame, &frame_len);
        if (ret != 0) {
            TUYA_BLE_HAL_LOGE("[RX] Decryption failed, ret=%d", ret);
            return;
        }
    }

    if (frame_len < BLE_FRAME_MIN_LEN) {
        TUYA_BLE_HAL_LOGW("[RX] Frame too short (%d bytes)", frame_len);
        return;
    }

    uint32_t sn = ((uint32_t)frame[0] << 24) | ((uint32_t)frame[1] << 16) | ((uint32_t)frame[2] << 8) | frame[3];
    uint16_t cmd = (frame[8] << 8) | frame[9];
    uint16_t data_len = (frame[10] << 8) | frame[11];
    const uint8_t *data = &frame[12];

    size_t crc_offset = BLE_FRAME_HEADER_LEN + (size_t)data_len;
    if (crc_offset + BLE_FRAME_CRC_LEN > frame_len) {
        TUYA_BLE_HAL_LOGW("[RX] Invalid data_len=%d (frame=%u)", data_len, (unsigned)frame_len);
        return;
    }
    /* The Frame length is declared by its header; CBC padding after the CRC is
     * neither validated nor stripped (TuyaOpen ble_packet_recv). The real app
     * pads a block-aligned Frame with a full extra PKCS#7 block, so the
     * decrypted buffer is often longer than the Frame — never use it as the
     * length. */
    size_t exact_len = crc_offset + BLE_FRAME_CRC_LEN;
    if (frame_len != exact_len) {
        TUYA_BLE_HAL_LOGD("[RX] Frame %u bytes, buffer %u (padding ignored)",
                          (unsigned)exact_len, (unsigned)frame_len);
    }
    uint16_t recv_crc = (frame[crc_offset] << 8) | frame[crc_offset + 1];
    uint16_t calc_crc = crc16_modbus(frame, crc_offset);
    if (recv_crc != calc_crc) {
        TUYA_BLE_HAL_LOGW("[RX] CRC mismatch: recv=0x%04X calc=0x%04X", recv_crc, calc_crc);
        return;
    }

    const cmd_entry_t *entry = find_cmd_entry(cmd);
    /* Inspect only validated non-credential Frames in plaintext traces. */
    if (encrypt_mode != ENCRYPTION_MODE_NONE && entry &&
        entry->gate != CMD_GATE_PAIR && entry->gate != CMD_GATE_PROVISIONING) {
        TUYA_BLE_HAL_HEXDUMP(frame, exact_len > 64 ? 64 : exact_len);
    }

    TUYA_BLE_HAL_LOGD("[RX] SN=%lu, CMD=0x%04X, LEN=%d, CRC=OK",
                      (unsigned long)sn, cmd, data_len);

    /* Only validated, authorized Frames may commit counters or key material. */
    if (sn == 0 || sn <= state->last_rx_sn) {
        TUYA_BLE_HAL_LOGW("[RX] Stale/replayed SN=%lu (last=%lu)",
                          (unsigned long)sn, (unsigned long)state->last_rx_sn);
        return;
    }
    if (!entry) {
        TUYA_BLE_HAL_LOGW("[RX] Unhandled CMD=0x%04X", cmd);
        return;
    }
    if (!authorize_cmd(state, entry->gate, cmd, encrypt_mode,
                       packet, candidate_key, data, data_len)) {
        return;
    }
    state->last_rx_sn = sn;
    entry->handler(state, cmd, data, data_len);
}

static int build_adv_data(tuya_ble_prov_state_t *state)
{
    state->adv_len = 0;
    state->rsp_len = 0;

    state->adv_data[state->adv_len++] = 0x02;
    state->adv_data[state->adv_len++] = 0x01;
    state->adv_data[state->adv_len++] = 0x06;

    state->adv_data[state->adv_len++] = 0x03;
    state->adv_data[state->adv_len++] = 0x02;
    state->adv_data[state->adv_len++] = TUYA_SVC_UUID_LO;
    state->adv_data[state->adv_len++] = TUYA_SVC_UUID_HI;

    /* Bound devices advertise an AES-encrypted fixed 16-byte id block; an
     * unbound device writes the product key at its true length (Tuya
     * productIds are 8 chars, productKeys 16) — no zero padding. */
    size_t id_len = TUYA_BLE_ID_LEN;
    if (!is_bound(state)) {
        id_len = strnlen(state->cfg.product_key, TUYA_BLE_ID_LEN);
        if (id_len < 8) return -1;
    }

    state->adv_data[state->adv_len++] = 3 + 2 + 2 + id_len;
    state->adv_data[state->adv_len++] = 0x16;
    state->adv_data[state->adv_len++] = TUYA_SVC_UUID_LO;
    state->adv_data[state->adv_len++] = TUYA_SVC_UUID_HI;

    uint16_t frame_ctrl = 0;
    if (SECRET_V2_SUPPORTED) SETBIT(frame_ctrl, 2);
    if (SECRET_V2_EXECUTED) SETBIT(frame_ctrl, 3);
    SETBIT(frame_ctrl, 8);
    SETBIT(frame_ctrl, 9);
    SETBIT(frame_ctrl, 14);
    if (is_bound(state)) SETBIT(frame_ctrl, 11);

    uint8_t *key_in = &state->adv_data[state->adv_len];
    state->adv_data[state->adv_len++] = (frame_ctrl >> 8) & 0xFF;
    state->adv_data[state->adv_len++] = frame_ctrl & 0xFF;
    state->adv_data[state->adv_len++] = 0x00;
    state->adv_data[state->adv_len++] = id_len;

    if (is_bound(state)) {
        static const char hex[] = "0123456789ABCDEF";
        uint8_t text[16], digest[16];
        for (size_t i = 0; i < 8; ++i) {
            text[i * 2] = (uint8_t)hex[state->ble_id[i] >> 4];
            text[i * 2 + 1] = (uint8_t)hex[state->ble_id[i] & 15];
        }
        if (md5_hash((const uint8_t *)state->cfg.secret_key, 16, digest) != 0) return -1;
        mbedtls_aes_context aes;
        mbedtls_aes_init(&aes);
        int rc = mbedtls_aes_setkey_enc(&aes, digest, 128);
        if (rc == 0) rc = mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, text,
                                             &state->adv_data[state->adv_len]);
        mbedtls_aes_free(&aes);
        if (rc != 0) return -1;
    } else {
        memcpy(&state->adv_data[state->adv_len], state->cfg.product_key, id_len);
    }
    state->adv_len += id_len;

    state->rsp_data[state->rsp_len++] = 0x17;
    state->rsp_data[state->rsp_len++] = 0xFF;
    state->rsp_data[state->rsp_len++] = TUYA_COMPANY_ID_LO;
    state->rsp_data[state->rsp_len++] = TUYA_COMPANY_ID_HI;
    state->rsp_data[state->rsp_len++] = TUYA_ENCRY_MODE;
    state->rsp_data[state->rsp_len++] = (state->cfg.comm_ability >> 8) & 0xFF;
    state->rsp_data[state->rsp_len++] = state->cfg.comm_ability & 0xFF;

    uint8_t *flag = &state->rsp_data[state->rsp_len++];
    *flag = 0x00;
    if (state->cfg.wifi_scan_request != NULL && !is_bound(state)) *flag |= ADV_FLAG_WIFI_LIST;
    if (state->is_id_comp) *flag |= ADV_FLAG_UUID_COMP;
    if (is_bound(state)) *flag |= ADV_FLAG_BOUND;

    if (rsp_id_encrypt(key_in, id_len + 4, state->ble_id, TUYA_BLE_ID_LEN,
                       &state->rsp_data[state->rsp_len]) != 0) return -1;
    state->rsp_len += TUYA_BLE_ID_LEN;

    TUYA_BLE_HAL_LOGD("UUID raw: %s (len=%d, compressed=%d)", state->cfg.uuid,
                      (int)strlen(state->cfg.uuid), state->is_id_comp);


    size_t name_len = strlen(state->cfg.device_name);
    if (name_len > TUYA_BLE_NAME_MAX_LEN) name_len = TUYA_BLE_NAME_MAX_LEN;
    state->rsp_data[state->rsp_len++] = name_len + 1;
    state->rsp_data[state->rsp_len++] = 0x09;
    memcpy(&state->rsp_data[state->rsp_len], state->cfg.device_name, name_len);
    state->rsp_len += name_len;

    TUYA_BLE_HAL_LOGD("adv_data (%d bytes), rsp_data (%d bytes)", state->adv_len, state->rsp_len);
    return 0;
}

int tuya_ble_prov_init(tuya_ble_prov_state_t *state, const tuya_ble_prov_cfg_ext_t *cfg)
{
    if (state == NULL || cfg == NULL || cfg->device_name == NULL ||
        cfg->product_key == NULL || cfg->uuid == NULL || cfg->auth_key == NULL) {
        return -1;
    }
    if ((cfg->local_key == NULL) != (cfg->secret_key == NULL)) return -1;
    if (cfg->local_key && (strlen(cfg->local_key) != 16 || strlen(cfg->secret_key) != 16))
        return -1;

    size_t supplied_uuid_len = strlen(cfg->uuid);
    size_t supplied_pk_len = strlen(cfg->product_key);
    if (supplied_pk_len < 8 || supplied_pk_len > 16 ||
        strlen(cfg->auth_key) != 32 ||
        (supplied_uuid_len != 16 && supplied_uuid_len != 20)) return -1;
    if (supplied_uuid_len == 20) {
        for (size_t i = 0; i < supplied_uuid_len; i++) {
            unsigned char c = cfg->uuid[i];
            if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z'))) return -1;
        }
    }
    memset(state, 0, sizeof(*state));
    state->cfg = *cfg;
    /* Tuya productIds are 8 chars, productKeys 16. Copy zero-padded into the
     * state and re-point the config, so the bound-format fixed read never
     * overreads a short caller string and close() can carry product_key across
     * its state wipe; the unbound advertisement writes the true length
     * (see build_adv_data). */
    memcpy(state->product_key_pad, cfg->product_key, supplied_pk_len);
    state->cfg.product_key = state->product_key_pad;
    state->gatt_payload = 20;
    state->peer_pkt_len = 20;
    if (state->cfg.comm_ability == 0) {
        state->cfg.comm_ability = TUYA_BLE_COMM_ABILITY_2_4_GHZ;
    }

    size_t uuid_len = strlen(cfg->uuid);
    if (uuid_len >= 20) {
        ble_id_compress((const uint8_t *)cfg->uuid, state->ble_id);
        state->is_id_comp = true;
    } else {
        memset(state->ble_id, 0, sizeof(state->ble_id));
        memcpy(state->ble_id, cfg->uuid, uuid_len > TUYA_BLE_ID_LEN ? TUYA_BLE_ID_LEN : uuid_len);
        state->is_id_comp = false;
    }

    return build_adv_data(state);
}

void tuya_ble_prov_reset_conn(tuya_ble_prov_state_t *state)
{
    if (state == NULL) return;
    if (state->unbind_pending && state->cfg.prepare_unbind) {
        (void)tuya_ble_prov_unbind(state);
    }
    state->trsmitr_seq = 0;
    state->rx_len = 0;
    state->rx_total_len = 0;
    state->rx_next_subpkg = 0;
    state->unbind_pending = false;
    state->tx_count = state->tx_head = 0;
    state->tx_offset = 0;
    state->tx_subpkg = 0;
    state->credentials_pending = false;
    state->wifi_scan_pending = false;
    state->wifi_scan_token = tuya_ble_next_scan_token(state->wifi_scan_token);
}

void tuya_ble_prov_close(tuya_ble_prov_state_t *state)
{
    if (!state) return;
    if (state->unbind_pending && state->cfg.prepare_unbind) {
        (void)tuya_ble_prov_unbind(state);
    }
    tuya_ble_prov_cfg_ext_t cfg = state->cfg;
    /* Credentials installed in-session live inside the state that is about
     * to be wiped: carry them across the re-init instead of the dangling
     * self-pointers, then re-point the config at the restored arrays.
     * product_key always points into the state (init() pads it there), so
     * it is carried unconditionally. */
    char local_copy[17] = {0}, secret_copy[17] = {0};
    char product_key_copy[17] = {0};
    int carried = cfg.local_key == state->bound_local_key &&
                  cfg.secret_key == state->bound_secret_key;
    if (carried) {
        memcpy(local_copy, state->bound_local_key, sizeof(local_copy));
        memcpy(secret_copy, state->bound_secret_key, sizeof(secret_copy));
        cfg.local_key = NULL;
        cfg.secret_key = NULL;
    }
    memcpy(product_key_copy, state->product_key_pad, sizeof(product_key_copy));
    cfg.product_key = product_key_copy;
    uint64_t now_ms = state->now_ms;
    uint32_t generation = state->connection_generation + 1;
    uint32_t wifi_scan_token = tuya_ble_next_scan_token(state->wifi_scan_token);
    memset(state, 0, sizeof(*state));
    (void)tuya_ble_prov_init(state, &cfg);
    if (carried) {
        memcpy(state->bound_local_key, local_copy, sizeof(local_copy));
        memcpy(state->bound_secret_key, secret_copy, sizeof(secret_copy));
        state->cfg.local_key = state->bound_local_key;
        state->cfg.secret_key = state->bound_secret_key;
        (void)build_adv_data(state);
    }
    state->connection_generation = generation;
    state->wifi_scan_token = wifi_scan_token;
    state->now_ms = now_ms;
}

int tuya_ble_prov_bind(tuya_ble_prov_state_t *state,
                       const char *local_key, const char *secret_key)
{
    if (state == NULL || local_key == NULL || secret_key == NULL) return -1;
    if (strlen(local_key) != 16 || strlen(secret_key) != 16) return -1;
    if (is_bound(state)) return -1;

    memcpy(state->bound_local_key, local_key, sizeof(state->bound_local_key));
    memcpy(state->bound_secret_key, secret_key, sizeof(state->bound_secret_key));
    state->cfg.local_key = state->bound_local_key;
    state->cfg.secret_key = state->bound_secret_key;
    /* The unbound session's key material stays valid for the caller's KEY_12
     * ACK (handshake_ready), but nothing bound-form may flow until the app
     * reconnects and re-handshakes: no KEY_15 Frames, no DP traffic. */
    state->handshake_bound = false;
    state->paired = false;
    state->authenticated = false;
    state->credentials_pending = false;
    return build_adv_data(state);
}

int tuya_ble_prov_unbind(tuya_ble_prov_state_t *state)
{
    if (state == NULL) return -1;

    state->cfg.local_key = NULL;
    state->cfg.secret_key = NULL;
    memset(state->bound_local_key, 0, sizeof(state->bound_local_key));
    memset(state->bound_secret_key, 0, sizeof(state->bound_secret_key));
    memset(state->pair_rand, 0, sizeof(state->pair_rand));
    memset(state->server_rand, 0, sizeof(state->server_rand));
    memset(state->key_11, 0, sizeof(state->key_11));
    memset(&state->creds, 0, sizeof(state->creds));
    state->handshake_ready = false;
    state->handshake_bound = false;
    state->paired = false;
    state->authenticated = false;
    state->credentials_pending = false;
    state->unbind_pending = false;
    state->app_dp_transport = false;
    state->dp_report_sn = 0;
    state->wifi_scan_pending = false;
    state->wifi_scan_count = 0;
    state->wifi_scan_token = tuya_ble_next_scan_token(state->wifi_scan_token);
    state->connection_generation++;
    int rc = build_adv_data(state);
    if (state->cfg.unbound) state->cfg.unbound(state->cfg.unbound_ctx);
    return rc;
}

void tuya_ble_prov_get_adv_data(const tuya_ble_prov_state_t *state,
                                 const uint8_t **adv_data, uint8_t *adv_len,
                                 const uint8_t **rsp_data, uint8_t *rsp_len)
{
    if (adv_data) *adv_data = state->adv_data;
    if (adv_len) *adv_len = state->adv_len;
    if (rsp_data) *rsp_data = state->rsp_data;
    if (rsp_len) *rsp_len = state->rsp_len;
}

void tuya_ble_prov_get_read_payload(const tuya_ble_prov_state_t *state,
                                     const uint8_t **adv_data, uint8_t *adv_len,
                                     const uint8_t **rsp_data, uint8_t *rsp_len)
{
    tuya_ble_prov_get_adv_data(state, adv_data, adv_len, rsp_data, rsp_len);
}

void tuya_ble_prov_set_paired(tuya_ble_prov_state_t *state, bool paired)
{
    if (state) {
        state->paired = paired;
        if (!paired) state->authenticated = false;
    }
}
