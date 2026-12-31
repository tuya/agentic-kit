/* Independent bound-device peer: public GATT input, locally built Frames and
 * independently decrypted notifications. All credentials are synthetic. */
#include "ble_only_dp.h"
#include "ble_only_reports.h"
#include "test_log.h"
#include "ai_earphones.h"
#include "curtain.h"
#include "ble_only_voice.h"
#include "iot_dp.h"
#include "tuya_ble_prov.h"
#include "tuya_ble_dp.h"
#include "mbedtls/aes.h"
#include "mbedtls/md5.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); return 1; } } while (0)
#define PACKETS 24
static const char product[] = "0123456789abcdef";
static const char identity[] = "abcdefghijklmnop";
static const char auth[] = "0123456789abcdef0123456789abcdef";
static const char schema_json[] = "[{\"mode\":\"rw\",\"id\":1,\"type\":\"bool\"}]";
static const char local_key[] = "local_key_123456";
static const char secret_key[] = "secret_key_12345";
static const uint8_t phone_iv[16] = {19,18,17,16,15,14,13,12,11,10,9,8,7,6,5,4};
static unsigned credentials_called;

typedef struct {
    uint8_t packets[PACKETS][1024];
    size_t lengths[PACKETS], total, used, budget;
    unsigned complete, next, notifications, entropy;
    unsigned busy_after;
    int busy, bad, write_rc, query_rc, entropy_fail;
    unsigned writes, queries;
    uint8_t written_tlv[512], queried_ids[256];
    size_t written_len, queried_count;
    /* Single-mode binding scenario state. */
    unsigned activations, unbound_called, voice_events;
    unsigned prepare_unbind_called;
    int prepare_unbind_rc;
    int activation_rc;
    char activation_json[TUYA_BLE_RX_BUF_SIZE + 1];
    char activation_dev_id[32];
    char activation_local[17], activation_secret[17];
    uint8_t voice_op, voice_ver, voice_type;
    unsigned passthrough_events;
    uint8_t passthrough_data[TUYA_BLE_PASSTHROUGH_MAX_LEN];
    size_t passthrough_len;
    unsigned general_passthrough_events;
    uint8_t general_passthrough_data[TUYA_BLE_PASSTHROUGH_MAX_LEN];
    size_t general_passthrough_len;
} control_peer_t;

static void put32(uint8_t *p, uint32_t value)
{
    p[0] = value >> 24; p[1] = value >> 16; p[2] = value >> 8; p[3] = value;
}
static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint16_t checksum(const uint8_t *p, size_t len)
{
    uint16_t value = 0xffff;
    while (len--) {
        value ^= *p++;
        for (unsigned j = 0; j < 8; j++) value = (value & 1) ? (value >> 1) ^ 0xa001 : value >> 1;
    }
    return value;
}
static size_t varint(uint8_t *p, uint32_t value)
{
    size_t n = 0;
    do { p[n++] = (value & 127) | (value > 127 ? 128 : 0); value >>= 7; } while (value);
    return n;
}
static int read_varint(const uint8_t *p, size_t n, size_t *offset, uint32_t *value)
{
    *value = 0;
    for (unsigned shift = 0; shift < 28 && *offset < n; shift += 7) {
        uint8_t byte = p[(*offset)++];
        *value |= (uint32_t)(byte & 127) << shift;
        if (!(byte & 128)) return 0;
    }
    return -1;
}
static int capture(const uint8_t *p, uint16_t n, void *ctx)
{
    control_peer_t *peer = ctx;
    if (peer->busy || (peer->busy_after && peer->notifications >= peer->busy_after))
        return TUYA_BLE_SEND_BUSY;
    size_t offset = 0;
    uint32_t part;
    if (n > peer->budget || peer->complete >= PACKETS || read_varint(p, n, &offset, &part)) goto bad;
    if (!part) {
        uint32_t total;
        if (peer->used || read_varint(p, n, &offset, &total) || offset >= n) goto bad;
        if ((p[offset++] >> 4) != 4 || total > sizeof(peer->packets[0])) goto bad;
        peer->total = total;
        peer->next = 0;
    }
    if (part != peer->next++ || offset >= n || peer->used + n - offset > peer->total) goto bad;
    memcpy(peer->packets[peer->complete] + peer->used, p + offset, n - offset);
    peer->used += n - offset;
    peer->notifications++;
    if (peer->used == peer->total) {
        peer->lengths[peer->complete++] = peer->used;
        peer->used = 0;
    }
    return 0;
bad:
    peer->bad = 1;
    return -1;
}
static int random_bytes(uint8_t *p, size_t len, void *ctx)
{
    control_peer_t *peer = ctx;
    if (peer->entropy_fail) return -1;
    for (size_t i = 0; i < len; i++) p[i] = (uint8_t)(peer->entropy + i);
    peer->entropy += 17;
    return (int)len;
}
static void credentials(const tuya_ble_wifi_creds_t *creds)
{
    (void)creds;
    credentials_called++;
}
static int write_dps(const uint8_t *tlv, size_t len, void *ctx)
{
    control_peer_t *peer = ctx;
    if (len > sizeof(peer->written_tlv)) return -1;
    peer->writes++;
    memcpy(peer->written_tlv, tlv, len);
    peer->written_len = len;
    return peer->write_rc;
}
static int query_dps(const uint8_t *ids, size_t count, void *ctx)
{
    control_peer_t *peer = ctx;
    if (count > sizeof(peer->queried_ids)) return -1;
    peer->queries++;
    if (count) memcpy(peer->queried_ids, ids, count);
    peer->queried_count = count;
    return peer->query_rc;
}
static int activation_reply(const tuya_ble_activation_info_t *info, void *ctx)
{
    control_peer_t *peer = ctx;
    peer->activations++;
    if (peer->activation_rc) return peer->activation_rc;
    snprintf(peer->activation_json, sizeof(peer->activation_json), "%s", info->json);
    snprintf(peer->activation_dev_id, sizeof(peer->activation_dev_id), "%s",
             info->dev_id ? info->dev_id : "");
    memcpy(peer->activation_local, info->local_key, 16);
    peer->activation_local[16] = '\0';
    memcpy(peer->activation_secret, info->secret_key, 16);
    peer->activation_secret[16] = '\0';
    return 0;
}
static void unbound_notification(void *ctx)
{
    ((control_peer_t *)ctx)->unbound_called++;
}
static int prepare_unbind(void *ctx)
{
    control_peer_t *peer = ctx;
    peer->prepare_unbind_called++;
    return peer->prepare_unbind_rc;
}
static void voice_reply(uint8_t opcode, uint8_t version, uint8_t type, void *ctx)
{
    control_peer_t *peer = ctx;
    peer->voice_events++;
    peer->voice_op = opcode;
    peer->voice_ver = version;
    peer->voice_type = type;
}
static void passthrough_reply(const uint8_t *data, size_t len, void *ctx)
{
    control_peer_t *peer = ctx;
    peer->passthrough_events++;
    peer->passthrough_len = len;
    if (len <= sizeof(peer->passthrough_data))
        memcpy(peer->passthrough_data, data, len);
}
static void general_passthrough_reply(const uint8_t *data, size_t len, void *ctx)
{
    control_peer_t *peer = ctx;
    peer->general_passthrough_events++;
    peer->general_passthrough_len = len;
    if (len <= sizeof(peer->general_passthrough_data))
        memcpy(peer->general_passthrough_data, data, len);
}
static int crypt(int encrypt, const uint8_t key[16], const uint8_t iv[16],
                 const uint8_t *input, size_t len, uint8_t *output)
{
    mbedtls_aes_context aes;
    uint8_t copy[16];
    memcpy(copy, iv, sizeof(copy));
    mbedtls_aes_init(&aes);
    int rc = encrypt ? mbedtls_aes_setkey_enc(&aes, key, 128) : mbedtls_aes_setkey_dec(&aes, key, 128);
    if (!rc) rc = mbedtls_aes_crypt_cbc(&aes, encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                       len, copy, input, output);
    mbedtls_aes_free(&aes);
    return rc;
}
static size_t make_packet(uint8_t *packet, uint8_t mode, const uint8_t key[16],
                          uint16_t command, uint32_t sn, const void *data, size_t len)
{
    uint8_t frame[512] = {0};
    if (len > sizeof(frame) - 30) return 0;
    put32(frame, sn);
    frame[8] = command >> 8; frame[9] = command;
    frame[10] = len >> 8; frame[11] = len;
    if (len) memcpy(frame + 12, data, len);
    uint16_t crc = checksum(frame, 12 + len);
    frame[12 + len] = crc >> 8; frame[13 + len] = crc;
    size_t exact = len + 14;
    packet[0] = mode;
    if (!key) { memcpy(packet + 1, frame, exact); return exact + 1; }
    size_t padded = (exact + 15) & ~(size_t)15;
    memset(frame + exact, padded - exact, padded - exact);
    memcpy(packet + 1, phone_iv, 16);
    if (crypt(1, key, phone_iv, frame, padded, packet + 17)) return 0;
    return padded + 17;
}
static int deliver(tuya_ble_prov_state_t *state, const uint8_t *packet, size_t len)
{
    CHECK(len > 0);
    size_t sent = 0;
    for (uint32_t part = 0; sent < len; part++) {
        uint8_t segment[20];
        size_t offset = varint(segment, part);
        if (!part) { offset += varint(segment + offset, len); segment[offset++] = 0x40; }
        size_t count = len - sent;
        if (count > sizeof(segment) - offset) count = sizeof(segment) - offset;
        memcpy(segment + offset, packet + sent, count);
        CHECK(tuya_ble_prov_on_data(state, segment, offset + count) == 0);
        sent += count;
    }
    return 0;
}
static int receive(tuya_ble_prov_state_t *state, uint8_t mode, const uint8_t key[16],
                   uint16_t command, uint32_t sn, const void *data, size_t len)
{
    uint8_t packet[512];
    return deliver(state, packet, make_packet(packet, mode, key, command, sn, data, len));
}
static int response(control_peer_t *peer, unsigned index, const uint8_t key[16], uint8_t mode,
                    uint16_t command, uint32_t ack, uint8_t *data, size_t *len)
{
    uint8_t frame[1024];
    CHECK(!peer->bad && index < peer->complete && peer->lengths[index] >= 33);
    const uint8_t *packet = peer->packets[index];
    size_t n = peer->lengths[index] - 17;
    CHECK(packet[0] == mode && !(n % 16));
    CHECK(crypt(0, key, packet + 1, packet + 17, n, frame) == 0);
    CHECK(get32(frame) != 0 && get32(frame + 4) == ack);
    CHECK(((unsigned)frame[8] << 8 | frame[9]) == command);
    size_t size = (size_t)frame[10] << 8 | frame[11];
    CHECK(size + 14 <= n && checksum(frame, size + 12) == ((unsigned)frame[size + 12] << 8 | frame[size + 13]));
    if (data) memcpy(data, frame + 12, size);
    if (len) *len = size;
    return 0;
}
static int setup(tuya_ble_prov_state_t *state, control_peer_t *peer, int bound)
{
    memset(peer, 0, sizeof(*peer));
    peer->budget = 20;
    peer->entropy = 31;
    credentials_called = 0;
    tuya_ble_prov_cfg_ext_t cfg = {
        .device_name = "test", .product_key = product, .uuid = identity, .auth_key = auth,
        .send_fn = capture, .send_ctx = peer, .random_fn = random_bytes, .random_ctx = peer,
        .cb = credentials, .local_key = bound ? local_key : NULL, .secret_key = bound ? secret_key : NULL,
        .dp_write = write_dps, .dp_query = query_dps, .dp_ctx = peer,
        .activation_info = activation_reply, .activation_ctx = peer,
        .voice_control = voice_reply, .voice_ctx = peer,
        .unbound = unbound_notification, .unbound_ctx = peer,
        .passthrough = passthrough_reply, .passthrough_ctx = peer,
        .general_passthrough = general_passthrough_reply, .general_passthrough_ctx = peer
    };
    CHECK(tuya_ble_prov_init(state, &cfg) == 0);
    return 0;
}
static void clear_packets(control_peer_t *peer)
{
    peer->complete = peer->next = peer->notifications = 0;
    peer->used = peer->total = 0;
}
static int key14(uint8_t key[16])
{
    uint8_t material[32];
    memcpy(material, local_key, 16); memcpy(material + 16, secret_key, 16);
    return mbedtls_md5(material, sizeof(material), key);
}
static int key11(uint8_t key[16])
{
    uint8_t material[64];
    memcpy(material, auth, 32); memcpy(material + 32, identity, 16); memcpy(material + 48, phone_iv, 16);
    return mbedtls_md5(material, sizeof(material), key);
}
static int pair_bound(tuya_ble_prov_state_t *state, control_peer_t *peer, uint8_t key[16])
{
    uint8_t first[16], data[512], material[38], request[] = {0, 244};
    size_t len;
    CHECK(key14(first) == 0);
    CHECK(receive(state, 14, first, 0, 1, request, sizeof(request)) == 0);
    CHECK(peer->complete == 1 && state->handshake_ready && !state->authenticated);
    CHECK(response(peer, 0, first, 14, 0, 1, data, &len) == 0);
    CHECK(len >= 12 && data[2] == 4 && data[3] == 8 && data[5] == 1);
    memcpy(material, local_key, 16); memcpy(material + 16, secret_key, 16); memcpy(material + 32, data + 6, 6);
    CHECK(mbedtls_md5(material, sizeof(material), key) == 0);
    CHECK(receive(state, 15, key, 1, 2, identity, 16) == 0);
    CHECK(state->authenticated && state->paired && peer->complete >= 2);
    CHECK(response(peer, 1, key, 15, 1, 2, data, &len) == 0 && len == 1 && data[0] == 2);
    CHECK(peer->notifications > 10); /* Every direction uses the default low MTU. */
    clear_packets(peer);
    return 0;
}

static int handshake(tuya_ble_prov_state_t *state, control_peer_t *peer, uint8_t key[16])
{
    CHECK(setup(state, peer, 1) == 0);
    return pair_bound(state, peer, key);
}

/* Unbound (provisioning) form: KEY_11 device-info handshake plus KEY_12
 * pair, ending in an authenticated unbound session. pair_rand_out (may be
 * NULL) receives the handshake's pair random. */
static int unbound_handshake(tuya_ble_prov_state_t *state, control_peer_t *peer,
                             uint8_t key[16])
{
    uint8_t first[16], data[512], material[22], request[] = {0, 244};
    size_t len;
    CHECK(setup(state, peer, 0) == 0 && key11(first) == 0);
    CHECK(receive(state, 11, first, 0, 1, request, sizeof(request)) == 0);
    CHECK(peer->complete == 1 && state->handshake_ready && !state->authenticated);
    CHECK(response(peer, 0, first, 11, 0, 1, data, &len) == 0);
    CHECK(len >= 12 && data[5] == 0);
    memcpy(material, first, 16); memcpy(material + 16, data + 6, 6);
    CHECK(mbedtls_md5(material, sizeof(material), key) == 0);
    CHECK(receive(state, 12, key, 1, 2, identity, 16) == 0);
    CHECK(state->authenticated && state->paired && peer->complete >= 2);
    CHECK(response(peer, 1, key, 12, 1, 2, data, &len) == 0 && len == 1 && data[0] == 0);
    clear_packets(peer);
    return 0;
}

static const uint8_t all_types[] = {
    1, 0, 0, 3, 0, 1, 255,
    2, 1, 0, 1, 1,
    3, 2, 0, 4, 255, 255, 255, 214,
    4, 3, 0, 4, 'h', 'i', 0xc3, 0xa9,
    5, 4, 0, 2, 1, 2,
    6, 5, 0, 4, 0x80, 0, 0, 1
};
static size_t dp_command(uint8_t *out, const uint8_t *tlv, size_t len)
{
    static const uint8_t prefix[] = {0, 0x12, 0x34, 0x56, 0x78};
    memcpy(out, prefix, sizeof(prefix)); memcpy(out + sizeof(prefix), tlv, len);
    return len + sizeof(prefix);
}
static int bound_advertisement(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t digest[16], text[16], encrypted[16], decrypted[16], rspkey[16];
    static const char hex[] = "0123456789ABCDEF";
    CHECK(setup(&state, &peer, 1) == 0);
    CHECK(state.adv_len == 31 && state.rsp_len <= 31);
    CHECK((state.adv_data[11] & 8) && (state.rsp_data[7] & 128));
    CHECK(memcmp(state.adv_data + 15, product, 16) != 0);
    for (unsigned i = 0; i < 8; i++) { text[i * 2] = hex[(uint8_t)identity[i] >> 4]; text[i * 2 + 1] = hex[(uint8_t)identity[i] & 15]; }
    CHECK(mbedtls_md5((const uint8_t *)secret_key, 16, digest) == 0);
    mbedtls_aes_context aes;
    mbedtls_aes_init(&aes);
    CHECK(mbedtls_aes_setkey_enc(&aes, digest, 128) == 0);
    CHECK(mbedtls_aes_crypt_ecb(&aes, MBEDTLS_AES_ENCRYPT, text, encrypted) == 0);
    mbedtls_aes_free(&aes);
    CHECK(memcmp(encrypted, state.adv_data + 15, 16) == 0);
    CHECK(mbedtls_md5(state.adv_data + 11, 20, rspkey) == 0);
    CHECK(crypt(0, rspkey, rspkey, state.rsp_data + 8, 16, decrypted) == 0);
    CHECK(memcmp(decrypted, identity, 16) == 0);
    CHECK(setup(&state, &peer, 0) == 0);
    CHECK(!(state.adv_data[11] & 8) && !(state.rsp_data[7] & 128));
    CHECK(memcmp(state.adv_data + 15, product, 16) == 0);
    return 0;
}
static int bound_control_and_query(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], command[512], reply[512], ids[] = {1, 3};
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    size_t n = dp_command(command, all_types, sizeof(all_types));
    CHECK(receive(&state, 15, key, 0x27, 3, command, n) == 0);
    CHECK(peer.writes == 1 && peer.written_len == sizeof(all_types));
    CHECK(memcmp(peer.written_tlv, all_types, sizeof(all_types)) == 0 && peer.complete == 1);
    CHECK(response(&peer, 0, key, 15, 0x27, 3, reply, &len) == 0);
    CHECK(len == 6 && memcmp(reply, command, 5) == 0 && reply[5] == 0);
    CHECK(receive(&state, 15, key, 0x27, 3, command, n) == 0); /* Replay. */
    CHECK(peer.writes == 1 && peer.complete == 1);
    CHECK(receive(&state, 15, key, 3, 4, ids, sizeof(ids)) == 0);
    CHECK(peer.queries == 1 && peer.queried_count == sizeof(ids) && !memcmp(peer.queried_ids, ids, sizeof(ids)));
    CHECK(peer.complete == 2 && response(&peer, 1, key, 15, 3, 4, reply, &len) == 0 && len == 1 && reply[0] == 0);
    CHECK(receive(&state, 15, key, 3, 5, NULL, 0) == 0);
    CHECK(peer.queries == 2 && peer.queried_count == 0 && peer.complete == 3);
    CHECK(response(&peer, 2, key, 15, 3, 5, reply, &len) == 0 && len == 1 && reply[0] == 0);
    const uint8_t zero_id[] = {0}, duplicate_ids[] = {1, 1};
    CHECK(receive(&state, 15, key, 3, 6, zero_id, sizeof(zero_id)) == 0);
    CHECK(peer.queries == 2 && peer.complete == 4);
    CHECK(response(&peer, 3, key, 15, 3, 6, reply, &len) == 0 && len == 1 && reply[0] != 0);
    CHECK(receive(&state, 15, key, 3, 7, duplicate_ids, sizeof(duplicate_ids)) == 0);
    CHECK(peer.queries == 2 && peer.complete == 5);
    CHECK(response(&peer, 4, key, 15, 3, 7, reply, &len) == 0 && len == 1 && reply[0] != 0);
    return 0;
}
static int codec_all_types(void)
{
    char json[512]; size_t written = 99;
    CHECK(tuya_ble_dp_validate(all_types, sizeof(all_types)) == 0);
    CHECK(tuya_ble_dp_to_json(all_types, sizeof(all_types), json, sizeof(json), &written) == 0);
    CHECK(written == strlen(json));
    cJSON *root = cJSON_Parse(json);
    CHECK(root != NULL && cJSON_IsObject(root) && cJSON_GetArraySize(root) == 6);
    CHECK(cJSON_IsString(cJSON_GetObjectItem(root, "1")) && !strcmp(cJSON_GetObjectItem(root, "1")->valuestring, "AAH/"));
    CHECK(cJSON_IsTrue(cJSON_GetObjectItem(root, "2")));
    CHECK(cJSON_GetObjectItem(root, "3")->valuedouble == -42);
    CHECK(cJSON_IsString(cJSON_GetObjectItem(root, "4")) && !strcmp(cJSON_GetObjectItem(root, "4")->valuestring, "hi\xc3\xa9"));
    CHECK(cJSON_GetObjectItem(root, "5")->valuedouble == 258);
    CHECK(cJSON_GetObjectItem(root, "6")->valuedouble == 2147483649.0);
    cJSON_Delete(root);
    CHECK(tuya_ble_dp_to_json(all_types, sizeof(all_types), json, 2, &written) != 0 && written == 0 && json[0] == 0);
    const uint8_t empty[] = {1, 0, 0, 0, 2, 3, 0, 0};
    CHECK(tuya_ble_dp_to_json(empty, sizeof(empty), json, sizeof(json), &written) == 0);
    CHECK(!strcmp(json, "{\"1\":\"\",\"2\":\"\"}"));
    return 0;
}
static int invalid_batches_are_atomic(void)
{
    static const uint8_t invalid[][12] = {
        {1,1,0,1,2},                 /* Invalid Boolean. */
        {1,2,0,3,1,2,3},             /* Wrong signed-value width. */
        {1,4,0,3,1,2,3},             /* Wrong enum width. */
        {1,5,0,3,1,2,3},             /* Wrong bitmap width. */
        {1,3,0,1,0},                 /* Embedded NUL. */
        {1,3,0,2,0xc0,0x80},         /* Noncanonical UTF-8. */
        {1,6,0,1,0},                 /* Unknown TLV type. */
        {1,0,0,2,0},                 /* Truncated raw. */
        {0,1,0,1,1},                 /* Invalid ID. */
        {1,1,0,1,1,1,1,0,1,0}       /* Duplicate ID. */
    };
    static const size_t sizes[] = {5,7,7,7,5,6,5,5,5,10};
    const uint8_t first[] = {9, 1, 0, 1, 1};
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], tlv[40], command[64], reply[64];
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        char json[100] = "unchanged"; size_t written = 99;
        memcpy(tlv, first, sizeof(first)); memcpy(tlv + sizeof(first), invalid[i], sizes[i]);
        size_t n = sizeof(first) + sizes[i];
        CHECK(tuya_ble_dp_validate(tlv, n) != 0);
        CHECK(tuya_ble_dp_to_json(tlv, n, json, sizeof(json), &written) != 0 && written == 0 && json[0] == 0);
        CHECK(receive(&state, 15, key, 0x27, i + 3, command, dp_command(command, tlv, n)) == 0);
        CHECK(peer.writes == 0 && peer.complete == i + 1 && state.authenticated);
        CHECK(response(&peer, i, key, 15, 0x27, i + 3, reply, &len) == 0);
        CHECK(len == 6 && !memcmp(reply, command, 5) && reply[5] != 0);
    }
    CHECK(tuya_ble_dp_validate(NULL, 0) != 0);
    CHECK(receive(&state, 15, key, 0x27, 30, command, 4) == 0 && peer.writes == 0);
    return 0;
}
static int unauthorized_modes_and_credentials(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], initial[16], command[512], request[] = {0, 244};
    size_t len = dp_command(command, all_types, sizeof(all_types));
    CHECK(setup(&state, &peer, 1) == 0 && key14(initial) == 0);
    CHECK(receive(&state, 14, initial, 0x27, 1, command, len) == 0);
    CHECK(!peer.writes && !peer.complete && !state.authenticated && !state.last_rx_sn);
    CHECK(receive(&state, 0, NULL, 0x27, 2, command, len) == 0);
    CHECK(!peer.writes && !peer.complete && !state.last_rx_sn);
    CHECK(receive(&state, 14, initial, 0, 3, request, sizeof(request)) == 0);
    CHECK(peer.complete == 1 && state.handshake_ready && !state.authenticated);
    uint8_t material[38];
    memcpy(material, local_key, 16); memcpy(material + 16, secret_key, 16); memcpy(material + 32, state.pair_rand, 6);
    CHECK(mbedtls_md5(material, sizeof(material), key) == 0);
    CHECK(receive(&state, 15, key, 0x27, 4, command, len) == 0 && !peer.writes && peer.complete == 1);
    CHECK(handshake(&state, &peer, key) == 0);
    CHECK(receive(&state, 14, initial, 0x27, 3, command, len) == 0 && !peer.writes && !peer.complete);
    CHECK(receive(&state, 12, key, 0x27, 4, command, len) == 0 && !peer.writes && !peer.complete);
    CHECK(receive(&state, 0, NULL, 0x27, 5, command, len) == 0 && !peer.writes && !peer.complete);
    const char creds[] = "\0\0\0\1{\"ssid\":\"router\",\"pwd\":\"password\",\"token\":\"1234567890123456\"}";
    CHECK(receive(&state, 15, key, 0x801b, 6, creds, sizeof(creds) - 1) == 0 && !credentials_called && !peer.complete);
    CHECK(receive(&state, 15, key, 0x801e, 7, creds, sizeof(creds) - 1) == 0 && !credentials_called && !peer.complete);
    CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) == 0);
    CHECK(peer.complete == 1); /* Invalid modes do not destroy the authenticated session. */
    CHECK(setup(&state, &peer, 0) == 0);
    CHECK(receive(&state, 14, initial, 0, 1, request, sizeof(request)) == 0 && !peer.complete && !state.handshake_ready);
    CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) != 0 && !peer.complete);
    /* Completing provisioning Pairing still cannot authorize activated control. */
    uint8_t provisioning_material[64], response_data[512];
    size_t response_len;
    memcpy(provisioning_material, auth, 32);
    memcpy(provisioning_material + 32, identity, 16);
    memcpy(provisioning_material + 48, phone_iv, 16);
    CHECK(mbedtls_md5(provisioning_material, 64, initial) == 0);
    CHECK(receive(&state, 11, initial, 0, 2, request, sizeof(request)) == 0 && peer.complete == 1);
    CHECK(response(&peer, 0, initial, 11, 0, 2, response_data, &response_len) == 0 && response_data[5] == 0);
    memcpy(provisioning_material, initial, 16);
    memcpy(provisioning_material + 16, response_data + 6, 6);
    CHECK(mbedtls_md5(provisioning_material, 22, key) == 0);
    CHECK(receive(&state, 12, key, 1, 3, identity, 16) == 0 && state.authenticated && state.paired);
    CHECK(response(&peer, 1, key, 12, 1, 3, response_data, &response_len) == 0 && response_len == 1 && response_data[0] == 0);
    clear_packets(&peer);
    CHECK(receive(&state, 12, key, 0x27, 4, command, len) == 0 && !peer.writes && !peer.complete);
    CHECK(receive(&state, 12, key, 3, 5, NULL, 0) == 0 && !peer.queries && !peer.complete);
    CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) != 0 && !peer.complete);
    return 0;
}
static int explicit_reports_and_acks(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], reply[512], ack[] = {0,0,0,0,1,0};
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) == 0 && peer.complete == 1);
    CHECK(response(&peer, 0, key, 15, 0x8006, 0, reply, &len) == 0);
    CHECK(len == sizeof(all_types) + 7 && reply[0] == 0 && get32(reply + 1) != 0 && reply[5] == 0 && reply[6] == 0);
    uint32_t first_sn = get32(reply + 1);
    CHECK(!memcmp(reply + 7, all_types, sizeof(all_types)));
    CHECK(tuya_ble_dp_report_with_time(&state, all_types, sizeof(all_types), 1700000000, true) == 0 && peer.complete == 2);
    CHECK(response(&peer, 1, key, 15, 0x8007, 0, reply, &len) == 0);
    CHECK(len == sizeof(all_types) + 12 && reply[0] == 0 && get32(reply + 1) == first_sn + 1);
    CHECK(reply[5] == 1 && reply[6] == 0 && reply[7] == 1 && get32(reply + 8) == 1700000000);
    CHECK(!memcmp(reply + 12, all_types, sizeof(all_types)));
    CHECK(receive(&state, 15, key, 0x8006, 3, ack, sizeof(ack)) == 0 && peer.complete == 2);
    CHECK(receive(&state, 15, key, 0x8007, 4, ack, sizeof(ack)) == 0 && peer.complete == 2);
    const uint8_t bad[] = {1, 1, 0, 1, 2};
    CHECK(tuya_ble_dp_report(&state, bad, sizeof(bad), false) != 0 && peer.complete == 2);
    CHECK(tuya_ble_dp_report_to(&state, all_types, sizeof(all_types), false,
                                TUYA_BLE_DP_REPORT_PANEL_ONLY) == 0);
    CHECK(response(&peer, 2, key, 15, 0x8006, 0, reply, &len) == 0 && reply[6] == 2);
    CHECK(tuya_ble_dp_report_with_time_to(&state, all_types, sizeof(all_types), 1700000000, true,
                                          TUYA_BLE_DP_REPORT_PANEL_ONLY) == 0);
    CHECK(response(&peer, 3, key, 15, 0x8007, 0, reply, &len) == 0 && reply[5] == 1 && reply[6] == 2);
    CHECK(tuya_ble_dp_report_to(&state, all_types, sizeof(all_types), false,
                                (tuya_ble_dp_report_target_t)1) != 0 && peer.complete == 4);
    return 0;
}
static int callback_failure_and_backpressure(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], command[512], reply[512];
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    peer.write_rc = -1;
    CHECK(receive(&state, 15, key, 0x27, 3, command, dp_command(command, all_types, sizeof(all_types))) == 0);
    CHECK(peer.writes == 1 && peer.complete == 1 && response(&peer, 0, key, 15, 0x27, 3, reply, &len) == 0);
    CHECK(len == 6 && reply[5] != 0);
    peer.query_rc = -1;
    CHECK(receive(&state, 15, key, 3, 4, NULL, 0) == 0 && peer.queries == 1 && peer.complete == 2);
    CHECK(response(&peer, 1, key, 15, 3, 4, reply, &len) == 0 && len == 1 && reply[0] != 0);
    clear_packets(&peer);
    peer.busy = 1;
    CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) == 0 && !peer.complete && state.tx_count == 1);
    peer.busy = 0;
    CHECK(tuya_ble_prov_tx_ready(&state) == 0 && peer.complete == 1 && !state.tx_count);
    CHECK(response(&peer, 0, key, 15, 0x8006, 0, reply, &len) == 0 && len == sizeof(all_types) + 7);
    CHECK(!memcmp(reply + 7, all_types, sizeof(all_types)));
    clear_packets(&peer);
    uint32_t saved_sn = state.sn;
    state.sn = UINT32_MAX;
    CHECK(receive(&state, 15, key, 0x27, 5, command, dp_command(command, all_types, sizeof(all_types))) == 0);
    CHECK(receive(&state, 15, key, 3, 6, NULL, 0) == 0);
    CHECK(peer.writes == 1 && peer.queries == 1 && !peer.complete);
    state.sn = saved_sn;
    state.cfg.send_fn = NULL;
    CHECK(receive(&state, 15, key, 0x27, 7, command, dp_command(command, all_types, sizeof(all_types))) == 0);
    CHECK(receive(&state, 15, key, 3, 8, NULL, 0) == 0);
    CHECK(peer.writes == 1 && peer.queries == 1 && !peer.complete);
    state.cfg.send_fn = capture;
    return 0;
}
static int close_and_device_info_require_fresh_pairing(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], initial[16], command[512], request[] = {0,244}, reply[512], material[38];
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0 && key14(initial) == 0);
    size_t n = dp_command(command, all_types, sizeof(all_types));
    uint32_t generation = state.connection_generation;
    tuya_ble_prov_close(&state);
    CHECK(!state.authenticated && !state.paired && !state.handshake_ready);
    CHECK(state.connection_generation != generation);
    generation = state.connection_generation;
    CHECK(receive(&state, 15, key, 0x27, 3, command, n) == 0 && !peer.writes && !peer.complete);
    CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) != 0 && !peer.complete);
    CHECK(receive(&state, 14, initial, 0, 4, request, sizeof(request)) == 0 && peer.complete == 1);
    CHECK(state.connection_generation != generation);
    CHECK(response(&peer, 0, initial, 14, 0, 4, reply, &len) == 0 && reply[5] == 1);
    memcpy(material, local_key, 16); memcpy(material + 16, secret_key, 16); memcpy(material + 32, reply + 6, 6);
    uint8_t fresh[16];
    CHECK(mbedtls_md5(material, sizeof(material), fresh) == 0 && memcmp(fresh, key, 16));
    CHECK(receive(&state, 15, fresh, 1, 5, identity, 16) == 0 && state.authenticated);
    clear_packets(&peer);
    generation = state.connection_generation;
    CHECK(receive(&state, 14, initial, 0, 6, request, sizeof(request)) == 0 && peer.complete == 1);
    CHECK(state.connection_generation != generation);
    CHECK(state.handshake_ready && !state.authenticated && !state.paired);
    CHECK(tuya_ble_send_voice_control(&state, TUYA_BLE_VOICE_OP_REQUEST_START) != 0);
    CHECK(tuya_ble_send_voice_frame(&state, 1, TUYA_BLE_VOICE_FORMAT_OPUS, command, 1, false) != 0);
    CHECK(peer.complete == 1);
    CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) != 0 && peer.complete == 1);
    CHECK(receive(&state, 15, fresh, 0x27, 7, command, n) == 0 && !peer.writes && peer.complete == 1);
    return 0;
}

static int credential_configuration(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    CHECK(setup(&state, &peer, 1) == 0);
    tuya_ble_prov_cfg_ext_t good = state.cfg, bad = good;
    bad.local_key = NULL;
    CHECK(tuya_ble_prov_init(&state, &bad) != 0);
    bad = good; bad.secret_key = NULL;
    CHECK(tuya_ble_prov_init(&state, &bad) != 0);
    bad = good; bad.local_key = "123456789012345";
    CHECK(tuya_ble_prov_init(&state, &bad) != 0);
    bad = good; bad.local_key = "12345678901234567";
    CHECK(tuya_ble_prov_init(&state, &bad) != 0);
    bad = good; bad.secret_key = "123456789012345";
    CHECK(tuya_ble_prov_init(&state, &bad) != 0);
    bad = good; bad.secret_key = "12345678901234567";
    CHECK(tuya_ble_prov_init(&state, &bad) != 0);
    CHECK(tuya_ble_prov_init(&state, &good) == 0);
    return 0;
}

static int bound_entropy_failure(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t initial[16], key[16], request[] = {0, 244};
    CHECK(setup(&state, &peer, 1) == 0 && key14(initial) == 0);
    peer.entropy_fail = 1;
    CHECK(receive(&state, 14, initial, 0, 1, request, sizeof(request)) == 0);
    CHECK(!state.handshake_ready && !state.authenticated && !peer.complete);
    uint8_t zero[6] = {0};
    CHECK(!memcmp(state.pair_rand, zero, sizeof(zero)));
    CHECK(handshake(&state, &peer, key) == 0);
    uint32_t report_sn = state.dp_report_sn;
    peer.entropy_fail = 1;
    CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) != 0);
    CHECK(!peer.complete && !state.tx_count && state.dp_report_sn == report_sn);
    uint32_t generation = state.connection_generation;
    CHECK(receive(&state, 14, initial, 0, 4, request, sizeof(request)) == 0);
    CHECK(!state.handshake_ready && !state.authenticated && !state.paired && !peer.complete);
    CHECK(state.connection_generation != generation);
    return 0;
}

static int report_capacity_and_size_boundaries(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], reply[1024], large[972], command[512];
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    peer.busy = 1;
    for (unsigned i = 0; i < TUYA_BLE_TX_QUEUE_DEPTH; i++)
        CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) == 0);
    CHECK(state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH && !peer.complete);
    uint32_t sequence = state.dp_report_sn;
    CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) == TUYA_BLE_SEND_BUSY);
    CHECK(state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH && state.dp_report_sn == sequence);
    /* The other device-originated sends report the same transient condition
     * and consume no Frame SN. */
    uint32_t frame_sn = state.sn;
    CHECK(tuya_ble_send_voice_control(&state, TUYA_BLE_VOICE_OP_REQUEST_START) == TUYA_BLE_SEND_BUSY);
    CHECK(tuya_ble_send_passthrough(&state, command, 1) == TUYA_BLE_SEND_BUSY);
    CHECK(state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH && state.sn == frame_sn);
    CHECK(receive(&state, 15, key, 0x27, 3, command, dp_command(command, all_types, sizeof(all_types))) == 0);
    CHECK(receive(&state, 15, key, 3, 4, NULL, 0) == 0);
    CHECK(!peer.writes && !peer.queries && state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH);
    peer.busy = 0;
    CHECK(tuya_ble_prov_tx_ready(&state) == 0 && peer.complete == TUYA_BLE_TX_QUEUE_DEPTH);
    for (unsigned i = 0; i < TUYA_BLE_TX_QUEUE_DEPTH; i++) {
        CHECK(response(&peer, i, key, 15, 0x8006, 0, reply, &len) == 0);
        CHECK(get32(reply + 1) == i + 1 && len == sizeof(all_types) + 7);
    }
    clear_packets(&peer);
    memset(large, 0x5a, sizeof(large));
    large[0] = 1; large[1] = 0; large[2] = 967 >> 8; large[3] = 967 & 255;
    CHECK(tuya_ble_dp_report(&state, large, 971, false) == 0 && peer.complete == 1);
    CHECK(response(&peer, 0, key, 15, 0x8006, 0, reply, &len) == 0 && len == 978);
    CHECK(!memcmp(reply + 7, large, 971));
    sequence = state.dp_report_sn;
    large[3]++;
    CHECK(tuya_ble_dp_report(&state, large, 972, false) != 0);
    CHECK(state.dp_report_sn == sequence && peer.complete == 1);
    large[2] = 962 >> 8; large[3] = 962 & 255;
    CHECK(tuya_ble_dp_report_with_time(&state, large, 966, 1700000000, false) == 0 && peer.complete == 2);
    CHECK(response(&peer, 1, key, 15, 0x8007, 0, reply, &len) == 0 && len == 978);
    sequence = state.dp_report_sn;
    large[3]++;
    CHECK(tuya_ble_dp_report_with_time(&state, large, 967, 1700000000, false) != 0);
    CHECK(state.dp_report_sn == sequence && peer.complete == 2);
    return 0;
}

typedef struct {
    ble_only_reports_t reports;
    iot_client_t *client;
} report_app_t;

static int app_query(const uint8_t *ids, size_t count, void *ctx)
{
    report_app_t *app = ctx;
    return ble_only_reports_queue_query(&app->reports, app->client, ids, count);
}

static int report_app_init(report_app_t *app, tuya_ble_prov_state_t *state, const char *schema)
{
    iot_client_config_t cfg = {.schema = schema, .devid = "report-test"};
    memcpy(cfg.local_key, local_key, sizeof(local_key));
    memcpy(cfg.secret_key, secret_key, sizeof(secret_key));
    app->client = iot_client_init_local(&cfg);
    CHECK(app->client != NULL);
    state->cfg.dp_write = NULL;
    state->cfg.dp_query = app_query;
    state->cfg.dp_ctx = app;
    ble_only_reports_poll(&app->reports, app->client, state);
    return 0;
}

typedef struct {
    report_app_t app;
    ble_only_voice_t voice;
    bool changed;
} recording_app_t;

static int recording_write(const uint8_t *tlv, size_t len, void *ctx)
{
    recording_app_t *app = ctx;
    return ble_only_voice_write(&app->voice, &app->app.reports, app->app.client, tlv, len, &app->changed);
}

static int record_status(control_peer_t *peer, unsigned index, uint8_t key[16], const char *text)
{
    uint8_t reply[512];
    size_t len;
    const uint8_t prefix[] = {63, TUYA_BLE_DP_TYPE_STRING, 0, 4};
    CHECK(response(peer, index, key, 15, 0x8006, 0, reply, &len) == 0);
    CHECK(len == 15 && reply[6] == TUYA_BLE_DP_REPORT_PANEL_ONLY);
    CHECK(!memcmp(reply + 7, prefix, sizeof(prefix)) && !memcmp(reply + 11, text, 4));
    return 0;
}

static int example_recording_roundtrip(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    recording_app_t app = {.voice.available = true};
    uint8_t key[16], command[512], reply[512];
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    CHECK(report_app_init(&app.app, &state, AI_EARPHONES_SCHEMA) == 0);
    state.cfg.dp_write = recording_write;
    state.cfg.dp_ctx = &app;
    state.cfg.voice_control = ble_only_voice_control;
    state.cfg.voice_ctx = &app.voice;
    CHECK(ble_only_voice_poll(&app.voice, &state, true, NULL));
    const uint8_t start[] = {63, 3, 0, 3, '0', '1', '1'};
    CHECK(receive(&state, 15, key, 0x27, 3, command, dp_command(command, start, sizeof(start))) == 0);
    CHECK(response(&peer, 0, key, 15, 0x27, 3, reply, &len) == 0 && len == 6 && !reply[5]);
    CHECK(app.voice.turn && !app.changed && ble_only_voice_poll(&app.voice, &state, true, NULL));
    ble_only_reports_poll(&app.app.reports, app.app.client, &state);
    CHECK(peer.complete == 1); /* No command echo or premature success. */
    ble_only_audio_frame_t frame = {.turn = app.voice.turn, .len = 40, .data = {0xab, 0xcd}};
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame));
    CHECK(record_status(&peer, 1, key, "0110") == 0);
    CHECK(response(&peer, 2, key, 15, 0x91, 0, reply, &len) == 0 && len == 47);
    CHECK(reply[1] == 0 && reply[2] == 0 && reply[3] == 0x80 && reply[4] == 2);
    CHECK(reply[6] == 40 && !memcmp(reply + 7, frame.data, 40));

    const uint8_t pause[] = {63, 3, 0, 1, '1'};
    CHECK(receive(&state, 15, key, 0x27, 4, command, dp_command(command, pause, sizeof(pause))) == 0);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame) && !app.voice.turn);
    CHECK(record_status(&peer, 4, key, "1000") == 0);
    const uint8_t resume[] = {63, 3, 0, 3, '2', '1', '1'};
    CHECK(receive(&state, 15, key, 0x27, 5, command, dp_command(command, resume, sizeof(resume))) == 0);
    CHECK(app.voice.turn && app.voice.turn != frame.turn);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame) && peer.complete == 6);
    frame.turn = app.voice.turn;
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame));
    CHECK(record_status(&peer, 6, key, "2110") == 0);
    CHECK(response(&peer, 7, key, 15, 0x91, 0, reply, &len) == 0 && reply[2] == 1);

    peer.busy = 1;
    uint32_t send_sn = state.sn;
    uint16_t sn = app.voice.sn;
    CHECK(!ble_only_voice_poll(&app.voice, &state, true, &frame) && app.voice.sn == sn);
    CHECK(!state.tx_count && state.sn == send_sn);
    peer.busy = 0;
    CHECK(tuya_ble_prov_tx_ready(&state) == 0);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame) && app.voice.sn == sn + 1);
    CHECK(ble_only_voice_poll(&app.voice, &state, false, NULL) && !app.voice.turn);

    const uint8_t voice_start[] = {0, 0, TUYA_BLE_VOICE_OP_START_RECORD};
    const uint8_t voice_error[] = {0, 1, TUYA_BLE_VOICE_OP_START_RECORD};
    CHECK(receive(&state, 15, key, 0x94, 6, voice_start, 3) == 0 && app.voice.turn);
    CHECK(app.voice.format == TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS && app.voice.sn == 0);
    CHECK(receive(&state, 15, key, 0x94, 7, voice_error, 3) == 0 && !app.voice.turn);
    CHECK(receive(&state, 15, key, 0x94, 8, voice_start, 3) == 0 && app.voice.turn);
    tuya_ble_prov_close(&state);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame) && !app.voice.turn);
    iot_client_deinit(app.app.client);
    return 0;
}

static int example_app_stops_recording(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    recording_app_t app = {.voice.available = true};
    uint8_t key[16], command[512], reply[512];
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    CHECK(report_app_init(&app.app, &state, AI_EARPHONES_SCHEMA) == 0);
    state.cfg.dp_write = recording_write;
    state.cfg.dp_ctx = &app;
    state.cfg.voice_control = ble_only_voice_control;
    state.cfg.voice_ctx = &app.voice;
    CHECK(ble_only_voice_poll(&app.voice, &state, true, NULL));

    /* Replay the panel's start, keepalive and stop without disconnecting. */
    const uint8_t start[] = {63, 3, 0, 3, '0', '1', '1'};
    const uint8_t keepalive[] = {63, 3, 0, 1, '4'};
    const uint8_t stop[] = {63, 3, 0, 1, '3'};
    const uint8_t resume[] = {63, 3, 0, 3, '2', '1', '1'};
    CHECK(receive(&state, 15, key, 0x27, 3, command, dp_command(command, start, sizeof(start))) == 0);
    ble_only_audio_frame_t frame = {.turn = app.voice.turn, .len = 40};
    CHECK(frame.turn && ble_only_voice_poll(&app.voice, &state, true, &frame));
    CHECK(record_status(&peer, 1, key, "0110") == 0);
    CHECK(receive(&state, 15, key, 0x27, 4, command, dp_command(command, keepalive, sizeof(keepalive))) == 0);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame));
    CHECK(record_status(&peer, 4, key, "4000") == 0);
    CHECK(response(&peer, 5, key, 15, 0x91, 0, reply, &len) == 0 && reply[2] == 1);
    clear_packets(&peer);

    CHECK(receive(&state, 15, key, 0x27, 5, command, dp_command(command, stop, sizeof(stop))) == 0);
    CHECK(!app.voice.turn && !app.voice.paused);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame));
    CHECK(record_status(&peer, 1, key, "3000") == 0 && peer.complete == 2);
    CHECK(receive(&state, 15, key, 0x27, 6, command, dp_command(command, resume, sizeof(resume))) == 0);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame) && !app.voice.turn);
    CHECK(record_status(&peer, 3, key, "2111") == 0 && peer.complete == 4);

    /* The same connection can start another turn, with no old audio. */
    CHECK(receive(&state, 15, key, 0x27, 7, command, dp_command(command, start, sizeof(start))) == 0);
    CHECK(app.voice.turn && app.voice.turn != frame.turn);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame) && peer.complete == 5);
    frame.turn = app.voice.turn;
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame));
    CHECK(response(&peer, 6, key, 15, 0x91, 0, reply, &len) == 0 && reply[2] == 0);
    clear_packets(&peer);

    /* Stop while a complete audio frame is waiting for GATT capacity. */
    peer.busy = 1;
    CHECK(!ble_only_voice_poll(&app.voice, &state, true, &frame));
    CHECK(receive(&state, 15, key, 0x27, 8, command, dp_command(command, stop, sizeof(stop))) == 0);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame) && !app.voice.turn);
    peer.busy = 0;
    CHECK(tuya_ble_prov_tx_ready(&state) == 0 && peer.complete == 2);
    CHECK(response(&peer, 0, key, 15, 0x27, 8, reply, &len) == 0 && len == 6 && !reply[5]);
    CHECK(record_status(&peer, 1, key, "3000") == 0);

    const uint8_t voice_start[] = {0, 0, TUYA_BLE_VOICE_OP_START_RECORD};
    const uint8_t voice_stop[] = {0, 0, TUYA_BLE_VOICE_OP_STOP_RECORD};
    CHECK(receive(&state, 15, key, 0x94, 9, voice_start, 3) == 0 && app.voice.turn);
    frame.turn = app.voice.turn;
    CHECK(receive(&state, 15, key, 0x94, 10, voice_stop, 3) == 0 && !app.voice.turn);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame) && peer.complete == 4);
    clear_packets(&peer);

    /* Stop during encoder startup must not leave a successful start pending. */
    CHECK(receive(&state, 15, key, 0x27, 11, command, dp_command(command, start, sizeof(start))) == 0);
    frame.turn = app.voice.turn;
    CHECK(receive(&state, 15, key, 0x27, 12, command, dp_command(command, stop, sizeof(stop))) == 0);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &frame) && !app.voice.turn);
    CHECK(record_status(&peer, 2, key, "0111") == 0);
    CHECK(record_status(&peer, 3, key, "3000") == 0 && peer.complete == 4);
    iot_client_deinit(app.app.client);
    return 0;
}

static int example_recording_validation(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    recording_app_t app = {.voice.available = true};
    uint8_t key[16];
    CHECK(handshake(&state, &peer, key) == 0);
    CHECK(report_app_init(&app.app, &state, AI_EARPHONES_SCHEMA) == 0);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, NULL));
    uint8_t batch[] = {7, 1, 0, 1, 1, 63, 3, 0, 3, '0', 'x', '1', 5, 2, 0, 4, 0, 0, 0, 101};
    CHECK(recording_write(batch, 12, &app) != 0 && !app.voice.turn);
    batch[10] = '0';
    CHECK(recording_write(batch, sizeof(batch), &app) != 0 && !app.voice.turn);
    iot_dp_value_t got;
    CHECK(iot_dp_get(app.app.client, 7, &got) == OPRT_OK && !got.value.boolean);
    batch[sizeof(batch) - 1] = 50;
    CHECK(recording_write(batch, sizeof(batch), &app) == 0 && app.voice.turn && app.changed);
    CHECK(iot_dp_get(app.app.client, 7, &got) == OPRT_OK && got.value.boolean);
    CHECK(iot_dp_get(app.app.client, 5, &got) == OPRT_OK && got.value.integer == 50);
    CHECK(iot_dp_get(app.app.client, 63, &got) == OPRT_OK && !got.value.string[0]);
    ble_only_audio_frame_t failed = {.turn = app.voice.turn};
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &failed) && !app.voice.turn);
    CHECK(record_status(&peer, 0, key, "0011") == 0);
    const uint8_t stereo[] = {63, 3, 0, 3, '0', '2', '1'};
    CHECK(recording_write(stereo, sizeof(stereo), &app) == 0 && !app.voice.turn);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, NULL));
    CHECK(record_status(&peer, 1, key, "0211") == 0);
    const uint8_t notify[] = {63, 3, 0, 4, '5', '1', '1', '0'};
    CHECK(recording_write(notify, sizeof(notify), &app) == 0);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, NULL) && peer.complete == 2);

    const uint8_t start[] = {63, 3, 0, 3, '0', '0', '1'};
    const uint8_t status[] = {63, 3, 0, 1, '4'};
    const uint8_t pause[] = {63, 3, 0, 1, '1'};
    app.voice.available = false;
    CHECK(recording_write(start, sizeof(start), &app) == 0 && !app.voice.turn);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, NULL));
    CHECK(record_status(&peer, 2, key, "0011") == 0);

    /* Pause must interrupt a pending start even with a blocked result queue. */
    app.voice.available = true;
    CHECK(recording_write(start, sizeof(start), &app) == 0 && app.voice.turn);
    for (unsigned i = 0; i < BLE_RECORD_REPLIES - 1; ++i)
        CHECK(recording_write(status, sizeof(status), &app) == 0);
    CHECK(recording_write(status, sizeof(status), &app) != 0);
    CHECK(recording_write(pause, sizeof(pause), &app) == 0 && !app.voice.turn);
    CHECK(app.voice.reply_count == BLE_RECORD_REPLIES);
    CHECK(!memcmp(app.voice.replies[BLE_RECORD_REPLIES - 2], "0011", 4));
    CHECK(!memcmp(app.voice.replies[BLE_RECORD_REPLIES - 1], "1000", 4));
    const uint8_t stop[] = {63, 3, 0, 1, '3'};
    CHECK(recording_write(stop, sizeof(stop), &app) == 0 && !app.voice.paused);
    CHECK(!memcmp(app.voice.replies[BLE_RECORD_REPLIES - 1], "3000", 4));

    const uint8_t dual_ear[] = {63, 3, 0, 3, '0', '1', '2'};
    CHECK(recording_write(dual_ear, sizeof(dual_ear), &app) == OPRT_INVALID_PARAMETER);
    CHECK(!app.voice.turn);

    /* Phone and earphone translation uses type 3. */
    clear_packets(&peer);
    app.voice.reply_count = 0;
    const uint8_t phone_bud_start[] = {63, 3, 0, 3, '0', '1', '3'};
    const uint8_t phone_bud_pause[] = {63, 3, 0, 3, '1', '1', '3'};
    const uint8_t phone_bud_resume[] = {63, 3, 0, 3, '2', '1', '3'};
    const uint8_t phone_bud_stop[] = {63, 3, 0, 3, '3', '1', '3'};
    CHECK(recording_write(phone_bud_start, sizeof(phone_bud_start), &app) == OPRT_OK && app.voice.turn);
    ble_only_audio_frame_t tframe = {.turn = app.voice.turn, .len = 40};
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &tframe));
    CHECK(record_status(&peer, 0, key, "0130") == 0);
    CHECK(recording_write(phone_bud_pause, sizeof(phone_bud_pause), &app) == OPRT_OK && !app.voice.turn);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, NULL));
    CHECK(record_status(&peer, 2, key, "1130") == 0);
    CHECK(recording_write(phone_bud_resume, sizeof(phone_bud_resume), &app) == OPRT_OK && app.voice.turn);
    tframe.turn = app.voice.turn;
    CHECK(ble_only_voice_poll(&app.voice, &state, true, &tframe));
    CHECK(record_status(&peer, 3, key, "2130") == 0);
    CHECK(recording_write(phone_bud_stop, sizeof(phone_bud_stop), &app) == OPRT_OK && !app.voice.turn);
    CHECK(ble_only_voice_poll(&app.voice, &state, true, NULL));
    CHECK(record_status(&peer, 5, key, "3130") == 0);
    iot_client_deinit(app.app.client);
    return 0;
}

static int curtain_write(const uint8_t *tlv, size_t len, void *ctx)
{
    report_app_t *app = ctx;
    return ble_only_reports_apply_write(&app->reports, app->client, tlv, len);
}

static int curtain_panel_roundtrip(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], reply[512], command[512];
    size_t len;
    report_app_t app = {0};
    CHECK(handshake(&state, &peer, key) == 0);
    CHECK(report_app_init(&app, &state, CURTAIN_SCHEMA) == 0);
    state.cfg.dp_write = curtain_write;
    iot_dp_value_t dp;
    CHECK(iot_dp_get(app.client, 12, &dp) == OPRT_OK &&
          dp.type == IOT_DP_TYPE_BITMAP && dp.value.bitmap == 0);

    const uint8_t batch[] = {
        1, 4, 0, 1, 0, 2, 2, 0, 4, 0, 0, 0, 75, 101, 1, 0, 1, 1,
        102, 0, 0, 3, 0, 255, 128, 103, 4, 0, 1, 1,
    };
    CHECK(receive(&state, 15, key, 0x27, 3, command, dp_command(command, batch, sizeof(batch))) == 0);
    ble_only_reports_poll(&app.reports, app.client, &state);
    CHECK(response(&peer, 0, key, 15, 0x27, 3, reply, &len) == 0 && len == 6 && !reply[5]);
    CHECK(response(&peer, 1, key, 15, 0x8006, 0, reply, &len) == 0 && len == 7 + sizeof(batch));
    CHECK(!reply[5] && !memcmp(reply + 7, batch, sizeof(batch)));
    clear_packets(&peer);

    /* A target change must never manufacture a measured position or a fault. */
    const uint8_t ids[] = {2, 3, 7, 12};
    CHECK(receive(&state, 15, key, 3, 4, ids, sizeof(ids)) == 0);
    ble_only_reports_poll(&app.reports, app.client, &state);
    CHECK(response(&peer, 1, key, 15, 0x8006, 0, reply, &len) == 0 && len == 15);
    CHECK(reply[5] == 1 && !memcmp(reply + 7, batch + 5, 8));
    clear_packets(&peer);
    const uint8_t invalid[][13] = {
        {1, 4, 0, 1, 2, 2, 2, 0, 4, 0, 0, 0, 101},
        {1, 4, 0, 1, 2, 3, 2, 0, 4, 0, 0, 0, 25},
        {1, 4, 0, 1, 2, 12, 5, 0, 4, 0, 0, 0, 1},
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i)
        CHECK(curtain_write(invalid[i], sizeof(invalid[i]), &app) != OPRT_OK);
    CHECK(iot_dp_get(app.client, 1, &dp) == OPRT_OK && dp.value.enum_index == 0);
    CHECK(iot_dp_get(app.client, 2, &dp) == OPRT_OK && dp.value.integer == 75);
    CHECK(ble_only_reports_set_status(&app.reports, app.client, 2, 40) != OPRT_OK);
    CHECK(ble_only_reports_set_status(&app.reports, app.client, 3, 63) == OPRT_OK);
    CHECK(ble_only_reports_set_status(&app.reports, app.client, 7, 0) == OPRT_OK);
    CHECK(ble_only_reports_set_status(&app.reports, app.client, 12, 5) == OPRT_OK);
    CHECK(iot_dp_get(app.client, 12, &dp) == OPRT_OK &&
          dp.type == IOT_DP_TYPE_BITMAP && dp.value.bitmap == 5);
    CHECK(ble_only_reports_set_status(&app.reports, app.client, 12, 8) == OPRT_DP_VALUE_OUT_OF_RANGE);
    CHECK(ble_only_reports_set_status(&app.reports, app.client, 10, 30) == OPRT_OK);
    CHECK(ble_only_reports_set_status(&app.reports, app.client, 110, 2) == OPRT_OK);
    CHECK(ble_only_reports_set_status(&app.reports, app.client, 111, 900) == OPRT_OK);
    ble_only_reports_poll(&app.reports, app.client, &state);
    CHECK(response(&peer, 0, key, 15, 0x8006, 0, reply, &len) == 0 && !reply[5]);
    clear_packets(&peer);
    CHECK(receive(&state, 15, key, 3, 5, NULL, 0) == 0);
    ble_only_reports_poll(&app.reports, app.client, &state);
    CHECK(response(&peer, 1, key, 15, 0x8006, 0, reply, &len) == 0 && reply[5] == 1);
    CHECK(len > 7 && tuya_ble_dp_validate(reply + 7, len - 7) == 0);
    const uint8_t all[] = {1, 2, 3, 7, 10, 12, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111, 112, 120};
    size_t n = 0;
    tuya_ble_dp_tlv_t item;
    for (size_t pos = 0; tuya_ble_dp_next(reply + 7, len - 7, &pos, &item) == 1;) {
        CHECK(n < sizeof(all) && item.id == all[n]);
        ++n;
        if (item.id == 3) CHECK(item.scalar.value == 63);
        if (item.id == 12) CHECK(item.type == TUYA_BLE_DP_TYPE_BITMAP && item.len == 1 && item.raw[0] == 5);
    }
    CHECK(n == sizeof(all));
    iot_client_deinit(app.client);
    return 0;
}

static int example_applies_typed_dp_writes(void)
{
    /* Keep exercising a two-byte enum index with a complete label table. */
    char schema[2048] =
        "[{\"id\":1,\"type\":\"raw\"},{\"id\":2,\"type\":\"bool\"},"
        "{\"id\":3,\"property\":{\"type\":\"value\",\"min\":-42,\"max\":0}},"
        "{\"id\":4,\"type\":\"string\"},{\"id\":5,\"type\":\"enum\",\"property\":{\"range\":[";
    size_t used = strlen(schema);
    for (int i = 0; i <= 258; ++i) {
        used += snprintf(schema + used, sizeof(schema) - used, "%s\"%d\"", i ? "," : "", i);
        CHECK(used < sizeof(schema));
    }
    snprintf(schema + used, sizeof(schema) - used,
             "]}},{\"id\":6,\"type\":\"bool\",\"mode\":\"ro\"},"
             "{\"id\":7,\"type\":\"obj\",\"mode\":\"rw\",\"property\":{\"type\":\"bitmap\",\"maxlen\":32}},"
             "{\"id\":8,\"type\":\"obj\",\"mode\":\"rw\",\"property\":{\"type\":\"bitmap\",\"maxlen\":3}}]");
    iot_client_config_t cfg = {.schema = schema, .devid = "typed-dp-test"};
    memcpy(cfg.local_key, local_key, sizeof(local_key));
    memcpy(cfg.secret_key, secret_key, sizeof(secret_key));
    iot_client_t *client = iot_client_init_local(&cfg);
    CHECK(client != NULL);

    ble_only_reports_t reports = {0};
    uint8_t tlv[] = {
        1, TUYA_BLE_DP_TYPE_RAW,    0, 3, 0, 1, 255,
        2, TUYA_BLE_DP_TYPE_BOOL,   0, 1, 1,
        3, TUYA_BLE_DP_TYPE_VALUE,  0, 4, 255, 255, 255, 214,
        4, TUYA_BLE_DP_TYPE_STRING, 0, 4, 'h', 'i', 0xc3, 0xa9,
        5, TUYA_BLE_DP_TYPE_ENUM,   0, 2, 1, 2,
        7, TUYA_BLE_DP_TYPE_BITMAP, 0, 4, 0x80, 0x00, 0x00, 0x01,
        8, TUYA_BLE_DP_TYPE_BITMAP, 0, 1, 0x05,
    };
    CHECK(ble_only_reports_apply_write(&reports, client, tlv, sizeof(tlv)) == OPRT_OK);
    memset(tlv, 0, sizeof(tlv));
    iot_dp_value_t got;
    CHECK(iot_dp_get(client, 1, &got) == OPRT_OK && got.type == IOT_DP_TYPE_RAW &&
          got.value.raw.len == 3 && !memcmp(got.value.raw.data, "\x00\x01\xff", 3));
    CHECK(iot_dp_get(client, 2, &got) == OPRT_OK && got.type == IOT_DP_TYPE_BOOL && got.value.boolean);
    CHECK(iot_dp_get(client, 3, &got) == OPRT_OK && got.type == IOT_DP_TYPE_VALUE && got.value.integer == -42);
    CHECK(iot_dp_get(client, 4, &got) == OPRT_OK && got.type == IOT_DP_TYPE_STRING &&
          !strcmp(got.value.string, "hi\xc3\xa9"));
    CHECK(iot_dp_get(client, 5, &got) == OPRT_OK && got.type == IOT_DP_TYPE_ENUM && got.value.enum_index == 258);
    CHECK(iot_dp_get(client, 7, &got) == OPRT_OK && got.type == IOT_DP_TYPE_BITMAP &&
          got.value.bitmap == 0x80000001u);
    CHECK(iot_dp_get(client, 8, &got) == OPRT_OK && got.type == IOT_DP_TYPE_BITMAP &&
          got.value.bitmap == 5u);

    /* Verify 1-, 2-, and 4-byte BLE TLV bitmap encoding. */
    uint8_t encoded[16];
    const iot_dp_value_t bm1 = {.type = IOT_DP_TYPE_BITMAP, .value.bitmap = 0x05u};
    const iot_dp_value_t bm2 = {.type = IOT_DP_TYPE_BITMAP, .value.bitmap = 0x0102u};
    const iot_dp_value_t bm4 = {.type = IOT_DP_TYPE_BITMAP, .value.bitmap = 0x80000001u};
    const uint8_t exp1[] = {8, TUYA_BLE_DP_TYPE_BITMAP, 0, 1, 0x05};
    const uint8_t exp2[] = {7, TUYA_BLE_DP_TYPE_BITMAP, 0, 2, 0x01, 0x02};
    const uint8_t exp4[] = {7, TUYA_BLE_DP_TYPE_BITMAP, 0, 4, 0x80, 0x00, 0x00, 0x01};
    CHECK(ble_only_encode_dp(8, &bm1, encoded, sizeof(encoded)) == sizeof(exp1) &&
          !memcmp(encoded, exp1, sizeof(exp1)));
    CHECK(ble_only_encode_dp(7, &bm2, encoded, sizeof(encoded)) == sizeof(exp2) &&
          !memcmp(encoded, exp2, sizeof(exp2)));
    CHECK(ble_only_encode_dp(7, &bm4, encoded, sizeof(encoded)) == sizeof(exp4) &&
          !memcmp(encoded, exp4, sizeof(exp4)));

    ble_only_reports_clear(&reports);
    const uint8_t out_of_range[] = {2, 1, 0, 1, 0, 3, 2, 0, 4, 255, 255, 255, 213};
    const uint8_t enum_overflow[] = {2, 1, 0, 1, 0, 5, 4, 0, 4, 0x80, 0, 0, 0};
    const uint8_t bitmap_overflow[] = {2, 1, 0, 1, 0, 8, TUYA_BLE_DP_TYPE_BITMAP, 0, 1, 0x08};
    const uint8_t read_only[] = {2, 1, 0, 1, 0, 6, 1, 0, 1, 1};
    CHECK(ble_only_reports_apply_write(&reports, client, out_of_range, sizeof(out_of_range)) ==
          OPRT_DP_VALUE_OUT_OF_RANGE);
    CHECK(ble_only_reports_apply_write(&reports, client, enum_overflow, sizeof(enum_overflow)) ==
          OPRT_DP_VALUE_OUT_OF_RANGE);
    CHECK(ble_only_reports_apply_write(&reports, client, bitmap_overflow, sizeof(bitmap_overflow)) ==
          OPRT_DP_VALUE_OUT_OF_RANGE);
    CHECK(ble_only_reports_apply_write(&reports, client, read_only, sizeof(read_only)) == OPRT_NOT_SUPPORTED);
    CHECK(iot_dp_get(client, 2, &got) == OPRT_OK && got.value.boolean);
    const ble_only_reports_t empty = {0};
    CHECK(!memcmp(reports.writes, empty.writes, sizeof(reports.writes)));

    const uint8_t empty_values[] = {1, TUYA_BLE_DP_TYPE_RAW, 0, 0, 4, TUYA_BLE_DP_TYPE_STRING, 0, 0};
    CHECK(ble_only_reports_apply_write(&reports, client, empty_values, sizeof(empty_values)) == OPRT_OK);
    CHECK(iot_dp_get(client, 1, &got) == OPRT_OK && got.value.raw.len == 0);
    CHECK(iot_dp_get(client, 4, &got) == OPRT_OK && !strcmp(got.value.string, ""));
    iot_client_deinit(client);
    return 0;
}

static int example_dp_operation_logs(void)
{
#if AGENTIC_KIT_LOG_LEVEL >= 3
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16];
    report_app_t app = {0};
    CHECK(handshake(&state, &peer, key) == 0);
    CHECK(report_app_init(&app, &state, CURTAIN_SCHEMA) == 0);
    const uint8_t batch[] = {
        1, 4, 0, 1, 1, 2, 2, 0, 4, 0, 0, 0, 75, 101, 1, 0, 1, 1,
        102, 0, 0, 3, 0, 255, 128,
    };
    const uint8_t ids[] = {2, 3};
    char logs[8192];
    CHECK(curtain_write(batch, sizeof(batch), &app) == OPRT_OK);
    CHECK(ble_only_reports_set_status(&app.reports, app.client, 12, 5) == OPRT_OK);
    test_log_capture_begin(logs, sizeof(logs));
    ble_only_log_write(batch, sizeof(batch), OPRT_OK);
    int rc = app_query(ids, sizeof(ids), &app);
    ble_only_reports_poll(&app.reports, app.client, &state);
    ble_only_reports_poll(&app.reports, app.client, &state);
    test_log_capture_end();
    iot_client_deinit(app.client);
    CHECK(rc == 0);
    CHECK(strstr(logs, "DP write accepted id=1 type=ENUM len=1 value=1"));
    CHECK(strstr(logs, "DP write accepted id=101 type=BOOL len=1 value=true"));
    CHECK(strstr(logs, "DP write accepted id=102 type=RAW len=3 value=00FF80"));
    CHECK(strstr(logs, "DP query id=2") && strstr(logs, "DP query skipped id=3"));
    CHECK(strstr(logs, "DP query reply queued id=2 type=VALUE len=4 value=75"));
    CHECK(strstr(logs, "DP report queued id=12 type=BITMAP len=1 value=0x05"));
    const char *report = strstr(logs, "DP report queued id=2 ");
    CHECK(report && !strstr(report + 1, "DP report queued id=2 "));

    uint8_t text[4 + 34] = {63, 3, 0, 34, '3', '\n', '"', '\\'};
    memset(text + 8, 'x', 27);
    memcpy(text + 35, "\xe2\x82\xac", 3);
    const uint8_t negative[] = {2, 2, 0, 4, 255, 255, 255, 214};
    test_log_capture_begin(logs, sizeof(logs));
    ble_only_log_write(text, sizeof(text), OPRT_INVALID_PARAMETER);
    ble_only_log_write(negative, sizeof(negative), OPRT_DP_VALUE_OUT_OF_RANGE);
    test_log_capture_end();
    CHECK(strstr(logs, "DP write rejected id=63 type=STRING len=34 value=\"3\\x0A\\\"\\\\"));
    CHECK(strstr(logs, "xxx...\"") && !strstr(logs, "\xe2"));
    CHECK(strstr(logs, "DP write rejected id=2 type=VALUE len=4 value=-42"));
    CHECK(strstr(logs, "out of range") && !strstr(logs, "write accepted"));
#endif
    return 0;
}

static int example_reports_retry_and_drop_on_reconnect(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    report_app_t app = {0};
    uint8_t key[16], reply[1024];
    const uint8_t ids[] = {1, 2};
    const uint8_t expected[] = {1, TUYA_BLE_DP_TYPE_BOOL, 0, 1, 1};
    const iot_dp_value_t value = {.type = IOT_DP_TYPE_BOOL, .value.boolean = true};
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    CHECK(report_app_init(&app, &state, schema_json) == 0);
    CHECK(iot_dp_set(app.client, 1, &value) == OPRT_OK);

    /* A mixed known/unknown query cannot enqueue a partial reply. */
    CHECK(receive(&state, 15, key, 3, 3, ids, sizeof(ids)) == 0);
    ble_only_reports_poll(&app.reports, app.client, &state);
    CHECK(peer.complete == 1);
    CHECK(response(&peer, 0, key, 15, 3, 3, reply, &len) == 0 && len == 1 && reply[0] == 1);
    clear_packets(&peer);

    peer.busy = 1;
    for (unsigned i = 1; i < TUYA_BLE_TX_QUEUE_DEPTH; i++)
        CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) == 0);
    CHECK(receive(&state, 15, key, 3, 4, ids, 1) == 0 && state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH);
    ble_only_reports_poll(&app.reports, app.client, &state);
    CHECK(!peer.complete);
    peer.busy = 0;
    CHECK(tuya_ble_prov_tx_ready(&state) == 0 && peer.complete == TUYA_BLE_TX_QUEUE_DEPTH);
    CHECK(response(&peer, peer.complete - 1, key, 15, 3, 4, reply, &len) == 0 && len == 1 && reply[0] == 0);
    clear_packets(&peer);
    peer.busy = 1;
    ble_only_reports_poll(&app.reports, app.client, &state);
    ble_only_reports_poll(&app.reports, app.client, &state);
    CHECK(state.tx_count == 1); /* Accepted while busy. The SDK owns the retry. */
    peer.busy = 0;
    CHECK(tuya_ble_prov_tx_ready(&state) == 0 && peer.complete == 1);
    CHECK(response(&peer, 0, key, 15, 0x8006, 0, reply, &len) == 0 && len == 7 + sizeof(expected));
    CHECK(reply[5] == 1 && reply[6] == TUYA_BLE_DP_REPORT_PANEL_ONLY);
    CHECK(!memcmp(reply + 7, expected, sizeof(expected)));
    clear_packets(&peer);

    peer.busy = 1;
    for (unsigned i = 1; i < TUYA_BLE_TX_QUEUE_DEPTH; i++)
        CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) == 0);
    CHECK(receive(&state, 15, key, 3, 5, ids, 1) == 0 && state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH);
    ble_only_reports_poll(&app.reports, app.client, &state);
    tuya_ble_prov_close(&state);
    peer.busy = 0;
    CHECK(pair_bound(&state, &peer, key) == 0);
    ble_only_reports_poll(&app.reports, app.client, &state);
    CHECK(!peer.complete && !state.tx_count);
    CHECK(receive(&state, 15, key, 3, 3, ids, 1) == 0);
    ble_only_reports_poll(&app.reports, app.client, &state);
    CHECK(peer.complete == 2 && response(&peer, 1, key, 15, 0x8006, 0, reply, &len) == 0);
    CHECK(len == 7 + sizeof(expected) && !memcmp(reply + 7, expected, sizeof(expected)));
    iot_client_deinit(app.client);
    return 0;
}

static int example_reports_batch_query_all(void)
{
    static const char raw_schema[] =
        "[{\"id\":8,\"type\":\"raw\"},{\"id\":9,\"type\":\"raw\"},{\"id\":255,\"type\":\"raw\"}]";
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    report_app_t app = {0};
    uint8_t key[16], reply[1024], bytes[1000];
    const uint8_t ids[] = {8, 9, 255};
    const size_t batch_counts[] = {2, 1};
    iot_dp_value_t value = {.type = IOT_DP_TYPE_RAW, .value.raw = {.data = bytes, .len = 400}};
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    CHECK(report_app_init(&app, &state, raw_schema) == 0);
    for (size_t i = 0; i < sizeof(ids); i++) {
        memset(bytes, ids[i], value.value.raw.len);
        CHECK(iot_dp_set(app.client, ids[i], &value) == OPRT_OK);
    }
    CHECK(receive(&state, 15, key, 3, 3, NULL, 0) == 0);
    CHECK(response(&peer, 0, key, 15, 3, 3, reply, &len) == 0 && len == 1 && reply[0] == 0);
    size_t reported = 0;
    for (unsigned batch = 0; batch < sizeof(batch_counts) / sizeof(batch_counts[0]); batch++) {
        ble_only_reports_poll(&app.reports, app.client, &state);
        CHECK(peer.complete == batch + 2 &&
              response(&peer, batch + 1, key, 15, 0x8006, 0, reply, &len) == 0);
        size_t tlv_size = 4 + value.value.raw.len;
        CHECK(len == 7 + batch_counts[batch] * tlv_size);
        CHECK(reply[5] == 1 && reply[6] == TUYA_BLE_DP_REPORT_PANEL_ONLY);
        for (size_t j = 0; j < batch_counts[batch]; j++) {
            const uint8_t *tlv = reply + 7 + j * tlv_size;
            uint8_t id = ids[reported++];
            CHECK(tlv[0] == id && tlv[1] == TUYA_BLE_DP_TYPE_RAW);
            CHECK((((size_t)tlv[2] << 8) | tlv[3]) == value.value.raw.len);
            memset(bytes, id, value.value.raw.len);
            CHECK(!memcmp(tlv + 4, bytes, value.value.raw.len));
        }
    }
    ble_only_reports_poll(&app.reports, app.client, &state);
    CHECK(peer.complete == 3);

    value.value.raw.len = sizeof(bytes);
    memset(bytes, 0, sizeof(bytes));
    CHECK(iot_dp_set(app.client, ids[2], &value) == OPRT_OK);
    CHECK(receive(&state, 15, key, 3, 4, ids, sizeof(ids)) == 0);
    ble_only_reports_poll(&app.reports, app.client, &state);
    CHECK(peer.complete == 4);
    CHECK(response(&peer, 3, key, 15, 3, 4, reply, &len) == 0 && len == 1 && reply[0] == 1);
    iot_client_deinit(app.client);
    return 0;
}

/* A complete JSON payload exercises the formerly accepted 0x001B path. */
static const char activation_payload[] =
    "{\"devID\":\"dev1234567890abcdefq\",\"secKey\":\"secret_key_12345\","
    "\"localKey\":\"local_key_123456\"}";

/* 0x0060 BT device-info query: answered in the authenticated session with
 * status, CTKD-off ability, bond and connected state, and the device name. */
static int read_bt_info(tuya_ble_bt_info_t *info, void *ctx)
{
    (void)ctx;
    *info = (tuya_ble_bt_info_t){.mac = {1, 2, 3, 4, 5, 6}, .ctkd = true,
                                .connection_state = 1, .name_len = 4, .name = "test"};
    return 0;
}

static int bt_dev_info_reports_state(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key15[16], data[512];
    size_t len;
    static const uint8_t query[] = {0};
    CHECK(setup(&state, &peer, 1) == 0);
    CHECK(handshake(&state, &peer, key15) == 0);
    CHECK(receive(&state, 15, key15, 0x60, 3, query, sizeof(query)) == 0);
    CHECK(peer.complete == 1);
    CHECK(response(&peer, 0, key15, 15, 0x60, 3, data, &len) == 0);
    CHECK(len == 11 && data[0] == 1);
    state.cfg.bt_info = read_bt_info;
    CHECK(receive(&state, 15, key15, 0x60, 4, query, sizeof(query)) == 0);
    CHECK(peer.complete == 2);
    CHECK(response(&peer, 1, key15, 15, 0x60, 4, data, &len) == 0);
    const uint8_t mac[] = {1, 2, 3, 4, 5, 6};
    CHECK(len == 11 + 4 && data[0] == 0 && memcmp(data + 1, mac, sizeof(mac)) == 0);
    CHECK(data[7] == 1 && data[8] == 0 && data[9] == 1);
    CHECK(data[10] == 4 && memcmp(data + 11, "test", 4) == 0);
    return 0;
}

/* Unbind (0x0005) and device reset (0x0006) ACK 0x00, drop the bound form,
 * notify the app and restore the unbound advertisement, after which the
 * unbound handshake completes again on the same state. */
static int unbind_restores_unbound_form(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key15[16], key11v[16], key12[16], data[512], material[22], request[] = {0, 244};
    size_t len;
    CHECK(handshake(&state, &peer, key15) == 0);
    state.cfg.unbound = NULL;
    CHECK(receive(&state, 15, key15, 5, 3, NULL, 0) == 0);
    CHECK(peer.complete == 1);
    CHECK(response(&peer, 0, key15, 15, 5, 3, data, &len) == 0);
    CHECK(len == 1 && data[0] == 1);
    CHECK(state.cfg.local_key && !peer.unbound_called);
    state.cfg.unbound = unbound_notification;
    peer.entropy_fail = 1;
    CHECK(receive(&state, 15, key15, 5, 4, NULL, 0) == 0);
    CHECK(state.cfg.local_key && !state.unbind_pending && !peer.unbound_called && peer.complete == 1);
    peer.entropy_fail = 0;
    peer.busy = 1;
    CHECK(receive(&state, 15, key15, 5, 5, NULL, 0) == 0);
    CHECK(state.cfg.local_key && state.unbind_pending && !peer.unbound_called && peer.complete == 1);
    peer.busy = 0;
    CHECK(tuya_ble_prov_tx_ready(&state) == 0 && peer.complete == 2);
    CHECK(response(&peer, 1, key15, 15, 5, 5, data, &len) == 0 && len == 1 && data[0] == 0);
    CHECK(peer.unbound_called == 1);
    CHECK(state.cfg.local_key == NULL && state.cfg.secret_key == NULL);
    CHECK(!state.handshake_ready && !state.paired && !state.authenticated);
    CHECK(!(state.rsp_data[7] & 128) && memcmp(state.adv_data + 15, product, 16) == 0);
    /* The unbound handshake takes over on the same state. */
    clear_packets(&peer);
    CHECK(key11(key11v) == 0);
    CHECK(receive(&state, 11, key11v, 0, 6, request, sizeof(request)) == 0);
    CHECK(state.handshake_ready && peer.complete == 1);
    CHECK(response(&peer, 0, key11v, 11, 0, 6, data, &len) == 0 && data[5] == 0);
    memcpy(material, key11v, 16); memcpy(material + 16, data + 6, 6);
    CHECK(mbedtls_md5(material, sizeof(material), key12) == 0);
    CHECK(receive(&state, 12, key12, 1, 7, identity, 16) == 0);
    CHECK(state.authenticated && state.paired);
    /* Device reset acknowledges identically. */
    CHECK(handshake(&state, &peer, key15) == 0);
    CHECK(receive(&state, 15, key15, 6, 6, NULL, 0) == 0);
    CHECK(peer.complete == 1);
    CHECK(response(&peer, 0, key15, 15, 6, 6, data, &len) == 0);
    CHECK(len == 1 && data[0] == 0 && peer.unbound_called == 1);
    return 0;
}

static int unbind_durable_prepare(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key15[16], data[16];
    size_t len;
    CHECK(handshake(&state, &peer, key15) == 0);
    state.cfg.prepare_unbind = prepare_unbind;
    peer.prepare_unbind_rc = -1;
    CHECK(receive(&state, 15, key15, 5, 3, NULL, 0) == 0);
    CHECK(response(&peer, 0, key15, 15, 5, 3, data, &len) == 0 && len == 1 && data[0] == 1);
    CHECK(peer.prepare_unbind_called == 1 && !peer.unbound_called && state.cfg.local_key);

    peer.prepare_unbind_rc = 0;
    peer.busy = 1;
    CHECK(receive(&state, 15, key15, 5, 4, NULL, 0) == 0);
    CHECK(peer.prepare_unbind_called == 2 && peer.complete == 1 && state.unbind_pending);
    CHECK(state.cfg.local_key && !peer.unbound_called);
    tuya_ble_prov_close(&state);
    CHECK(peer.unbound_called == 1 && !state.cfg.local_key && !state.unbind_pending);

    CHECK(handshake(&state, &peer, key15) == 0);
    state.cfg.prepare_unbind = prepare_unbind;
    peer.entropy_fail = 1;  /* The durable marker is installed, but no ACK can be sent. */
    CHECK(receive(&state, 15, key15, 6, 3, NULL, 0) == 0);
    CHECK(peer.prepare_unbind_called == 1 && peer.unbound_called == 1 && !state.cfg.local_key);
    CHECK(!state.unbind_pending && !peer.complete);
    return 0;
}

/* The App's only "disconnect right after device info" gate (error 115)
 * fires when the V2 secret flags disagree between the advertisement and the
 * device-info response. Both artefacts must always carry the same pair, and
 * the 3-byte device capability must encode the configured bits (zero config
 * keeps the legacy bit-8 default). */
static int device_info_capability_and_v2_flags(void)
{
    const uint32_t caps[2] = {0, TUYA_BLE_DEV_CAP_TRANSPORT_DP | TUYA_BLE_DEV_CAP_BLE_MESH_CTRL};
    for (unsigned c = 0; c < 2; c++) {
        tuya_ble_prov_state_t state;
        control_peer_t peer;
        uint8_t key11v[16], reply[512], request[] = {0, 244};
        size_t len;
        CHECK(setup(&state, &peer, 0) == 0);
        state.cfg.dev_capability = caps[c];
        tuya_ble_prov_close(&state); /* Rebuild advertising under the new cfg. */
        CHECK(key11(key11v) == 0);
        CHECK(receive(&state, 11, key11v, 0, 1, request, sizeof(request)) == 0);
        CHECK(response(&peer, 0, key11v, 11, 0, 1, reply, &len) == 0 && len > 87);
        /* Protocol version 4.8 (BCD) gates the App's extension tail. */
        CHECK(reply[2] == 0x04 && reply[3] == 0x08);
        /* Flag2 bits 1/2 mirror Frame Control bits 2/3 exactly. */
        uint8_t flag2 = reply[54];
        uint8_t fc_lo = state.adv_data[12];
        CHECK((flag2 & 0x02) == ((fc_lo & 0x04) ? 0x02 : 0));
        CHECK((flag2 & 0x04) == ((fc_lo & 0x08) ? 0x04 : 0));
        CHECK((flag2 & 0x02) && (flag2 & 0x04));
        /* Bit 5 marks the Hey Tuya capability (PV >= 4.8); setup() wires a
         * voice_control callback, so it is on. */
        CHECK(flag2 & 0x20);
        /* Capability field: legacy default or the configured bits, BE24. */
        if (caps[c] == 0) {
            CHECK(reply[85] == 0 && reply[86] == 1 && reply[87] == 0);
        } else {
            CHECK(reply[85] == 0x28 && reply[86] == 0 && reply[87] == 0);
        }
    }
    /* Without a voice_control callback the Hey Tuya bit stays off: the
     * response keeps its legacy bytes. */
    {
        tuya_ble_prov_state_t state;
        control_peer_t peer;
        uint8_t key11v[16], reply[512], request[] = {0, 244};
        size_t len;
        CHECK(setup(&state, &peer, 0) == 0);
        state.cfg.voice_control = NULL;
        tuya_ble_prov_close(&state);
        CHECK(key11(key11v) == 0);
        CHECK(receive(&state, 11, key11v, 0, 1, request, sizeof(request)) == 0);
        CHECK(response(&peer, 0, key11v, 11, 0, 1, reply, &len) == 0 && len > 87);
        CHECK(reply[54] == 0x06);
    }
    return 0;
}

/* A v4.4 single-mode Pairing payload is 82 bytes without a beacon key
 * and 98 bytes with one. */
static int single_mode_device_info(tuya_ble_prov_state_t *state, control_peer_t *peer,
                                   uint8_t key12[16])
{
    uint8_t first[16], reply[512], material[22], request[] = {0, 244};
    size_t len;
    CHECK(setup(state, peer, 0) == 0);
    state->cfg.comm_ability = TUYA_BLE_COMM_ABILITY_BLE;
    tuya_ble_prov_close(state);
    CHECK(key11(first) == 0);
    CHECK(receive(state, 11, first, 0, 1, request, sizeof(request)) == 0);
    CHECK(response(peer, 0, first, 11, 0, 1, reply, &len) == 0 && reply[5] == 0);
    memcpy(material, first, 16); memcpy(material + 16, reply + 6, 6);
    CHECK(mbedtls_md5(material, sizeof(material), key12) == 0);
    clear_packets(peer);
    return 0;
}

static int make_pair_binding(uint8_t data[98], unsigned beacon_len)
{
    uint8_t material[64], digest[16];
    memset(data, 0, 98);
    memcpy(data, identity, 16);
    memcpy(data + 16, "legacy", 6);
    memcpy(data + 22, "dev1234567890abcdef012", 22);
    data[44] = beacon_len;
    memset(data + 45, 0xa5, beacon_len);
    data[45 + beacon_len] = 0; /* App source. */
    memcpy(data + 46 + beacon_len, local_key, 16);
    memcpy(data + 62 + beacon_len, secret_key, 16);
    memcpy(material, local_key, 16); memcpy(material + 16, secret_key, 16);
    memcpy(material + 32, auth, 32);
    CHECK(mbedtls_md5(material, sizeof(material), digest) == 0);
    memcpy(data + 78 + beacon_len, digest, 4);
    return 0;
}

/* v4.8 apps append an AppFlagLength byte after verify[4] (always, even as
 * 0), AppFlagLength bytes of AppFlag when nonzero, and for mesh products a
 * node_id/net_key tail. All three accepted shapes must bind; the recorded
 * App channel claim and the JSON extras must reflect what was sent. */
static int single_mode_pair_accepts_v48_tail(void)
{
    /* shape 0: [0x00] flag-length only; 1: flag bit0; 2: flag + mesh tail. */
    for (unsigned shape = 0; shape < 3; shape++) {
        tuya_ble_prov_state_t state;
        control_peer_t peer;
        uint8_t key12[16], binding[128], reply[512];
        size_t len, n = 82;
        CHECK(single_mode_device_info(&state, &peer, key12) == 0);
        CHECK(make_pair_binding(binding, 0) == 0);
        binding[n++] = shape ? 2 : 0; /* AppFlagLength */
        if (shape) {
            binding[n++] = 0x00; /* AppFlag BE16, bit0 set. */
            binding[n++] = 0x01;
        }
        if (shape == 2) {
            binding[n++] = 2;   /* node_id_len */
            binding[n++] = 0x01;
            binding[n++] = 0x02;
            binding[n++] = 16;  /* ble_net_key_len */
            for (unsigned i = 0; i < 16; i++) binding[n++] = (uint8_t)(0xB0 + i);
        }
        CHECK(receive(&state, 12, key12, 1, 2, binding, n) == 0);
        CHECK(peer.activations == 1 && peer.complete == 1);
        CHECK(state.cfg.local_key == state.bound_local_key);
        CHECK(state.app_dp_transport == (shape != 0));
        CHECK(strstr(peer.activation_json, "\"appFlag\":") != NULL);
        if (shape == 2) {
            CHECK(strstr(peer.activation_json, "\"nodeId\":\"0102\"") != NULL);
            CHECK(strstr(peer.activation_json, "\"bleNetKey\":\"b0b1b2b3") != NULL);
        } else {
            CHECK(strstr(peer.activation_json, "nodeId") == NULL);
            CHECK(strstr(peer.activation_json, "bleNetKey") == NULL);
        }
        CHECK(response(&peer, 0, key12, 12, 1, 2, reply, &len) == 0);
        CHECK(len == 1 && reply[0] == 0);
    }
    return 0;
}

/* Malformed v4.8 tails never reach the activation callback: oversized
 * AppFlagLength, a truncated AppFlag, a mesh tail that leaves trailing
 * bytes, and an over-long node_id each fail the ACK and leave the device
 * unbound so the App can retry. */
static int single_mode_pair_rejects_malformed_v48_tail(void)
{
    /* shape 0: AppFlagLength=3; 1: AppFlagLength=2 with one byte; 2: mesh
     * tail plus one trailing byte; 3: node_id_len=9. */
    for (unsigned shape = 0; shape < 4; shape++) {
        tuya_ble_prov_state_t state;
        control_peer_t peer;
        uint8_t key12[16], binding[128], reply[512];
        size_t len, n = 82;
        CHECK(single_mode_device_info(&state, &peer, key12) == 0);
        CHECK(make_pair_binding(binding, 0) == 0);
        binding[n++] = 2;
        binding[n++] = 0x00;
        binding[n++] = 0x01;
        if (shape == 0) {
            binding[82] = 3;
        } else if (shape == 1) {
            n = 83; /* AppFlag promised (2) but cut to zero bytes. */
            binding[82] = 2;
        } else {
            binding[n++] = 2;
            binding[n++] = 0x01;
            binding[n++] = 0x02;
            binding[n++] = 16;
            for (unsigned i = 0; i < 16; i++) binding[n++] = 0xB0;
            if (shape == 2) binding[n++] = 0xAA; /* trailing byte */
            else binding[85] = 9;                /* node_id_len too long */
        }
        CHECK(receive(&state, 12, key12, 1, 2, binding, n) == 0);
        CHECK(peer.activations == 0 && peer.complete == 1);
        CHECK(state.cfg.local_key == NULL && !state.app_dp_transport);
        CHECK(response(&peer, 0, key12, 12, 1, 2, reply, &len) == 0);
        CHECK(len == 1 && reply[0] == 1);
    }
    return 0;
}

/* Unbind must wipe binding/session state (including app_dp_transport,
 * dp_report_sn, session key material, pending WiFi scan, and creds) and
 * advance connection_generation, even before close() runs. A rejected v4.8
 * binding must also leave app_dp_transport untouched. */
static int unbind_clears_binding_and_session_state(void)
{
    static const uint8_t zero16[16] = {0};
    static const uint8_t dp_tlv[] = {1, TUYA_BLE_DP_TYPE_BOOL, 0, 1, 1};
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key12[16], key15[16], binding[98], material[38], reply[512];
    size_t len, n = 82;

    /* Rejected activation_info callback must not leave app_dp_transport set. */
    CHECK(single_mode_device_info(&state, &peer, key12) == 0);
    CHECK(make_pair_binding(binding, 0) == 0);
    binding[n++] = 2;
    binding[n++] = 0x00;
    binding[n++] = 0x01;
    peer.activation_rc = -1;
    CHECK(receive(&state, 12, key12, 1, 2, binding, n) == 0);
    CHECK(peer.activations == 1 && state.cfg.local_key == NULL && !state.app_dp_transport);

    /* Accepted v4.8 binding with AppFlag bit 0 sets app_dp_transport and allows KEY_15. */
    CHECK(single_mode_device_info(&state, &peer, key12) == 0);
    peer.activation_rc = 0;
    CHECK(receive(&state, 12, key12, 1, 2, binding, n) == 0);
    CHECK(state.cfg.local_key == state.bound_local_key && state.app_dp_transport);
    CHECK(tuya_ble_dp_report(&state, dp_tlv, sizeof(dp_tlv), false) == 0);
    CHECK(state.dp_report_sn == 1);

    /* Seed stale provisioning/scan state and capture generation/token fences. */
    memcpy(state.creds.ssid, "ap", 3);
    memcpy(state.creds.password, "pw", 3);
    memcpy(state.creds.token, "tok", 4);
    state.wifi_scan_pending = true;
    state.wifi_scan_count = 5;
    uint32_t old_gen = state.connection_generation;
    uint32_t old_scan_token = state.wifi_scan_token;

    /* Derive KEY_15 for the active bound session and send App Unbind (0x0005). */
    memcpy(material, local_key, 16);
    memcpy(material + 16, secret_key, 16);
    memcpy(material + 32, state.pair_rand, TUYA_BLE_PAIR_RAND_LEN);
    CHECK(mbedtls_md5(material, sizeof(material), key15) == 0);
    clear_packets(&peer);
    CHECK(receive(&state, 15, key15, 5, 3, NULL, 0) == 0);
    CHECK(peer.complete == 1 && peer.unbound_called == 1);
    CHECK(response(&peer, 0, key15, 15, 5, 3, reply, &len) == 0 && len == 1 && reply[0] == 0);

    CHECK(state.cfg.local_key == NULL && state.cfg.secret_key == NULL);
    CHECK(memcmp(state.bound_local_key, zero16, 16) == 0 && state.bound_local_key[16] == 0);
    CHECK(memcmp(state.bound_secret_key, zero16, 16) == 0 && state.bound_secret_key[16] == 0);
    CHECK(memcmp(state.pair_rand, zero16, TUYA_BLE_PAIR_RAND_LEN) == 0);
    CHECK(memcmp(state.server_rand, zero16, 16) == 0);
    CHECK(memcmp(state.key_11, zero16, 16) == 0);
    CHECK(state.creds.ssid[0] == '\0' && state.creds.password[0] == '\0' && state.creds.token[0] == '\0');
    CHECK(!state.handshake_ready && !state.handshake_bound && !state.paired && !state.authenticated);
    CHECK(!state.credentials_pending && !state.unbind_pending);
    CHECK(!state.app_dp_transport);
    CHECK(state.dp_report_sn == 0);
    CHECK(!state.wifi_scan_pending && state.wifi_scan_count == 0);
    CHECK(state.wifi_scan_token != 0 && state.wifi_scan_token != old_scan_token);
    CHECK(state.connection_generation == old_gen + 1);
    return 0;
}


static int single_mode_binding_without_dp_callbacks(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], binding[98], command[512], reply[512];
    const uint8_t data[] = {0, 1, 2};
    size_t len;
    CHECK(single_mode_device_info(&state, &peer, key) == 0);
    state.cfg.dp_write = NULL;
    state.cfg.dp_query = NULL;
    CHECK(make_pair_binding(binding, 0) == 0);
    binding[82] = 0; /* v4.8 AppFlagLength */
    CHECK(receive(&state, 12, key, 1, 2, binding, 83) == 0);
    CHECK(response(&peer, 0, key, 12, 1, 2, reply, &len) == 0 && len == 1 && reply[0] == 0);
    CHECK(peer.activations == 1 && tuya_ble_prov_is_bound_session_ready(&state));

    tuya_ble_prov_close(&state);
    clear_packets(&peer);
    CHECK(pair_bound(&state, &peer, key) == 0 && peer.activations == 1);
    CHECK(receive(&state, 15, key, 3, 3, NULL, 0) == 0);
    CHECK(response(&peer, 0, key, 15, 3, 3, reply, &len) == 0 && len == 1 && reply[0] == 1);
    size_t n = dp_command(command, all_types, sizeof(all_types));
    CHECK(receive(&state, 15, key, 0x27, 4, command, n) == 0);
    CHECK(response(&peer, 1, key, 15, 0x27, 4, reply, &len) == 0 && len == 6 && reply[5] == 1);
    CHECK(!peer.queries && !peer.writes);
    CHECK(receive(&state, 15, key, 0x1d, 5, data, sizeof(data)) == 0);
    CHECK(peer.passthrough_events == 1 && peer.passthrough_len == sizeof(data));
    CHECK(tuya_ble_send_passthrough(&state, data, sizeof(data)) == 0);
    CHECK(response(&peer, 2, key, 15, 0x1d, 0, reply, &len) == 0);
    CHECK(len == sizeof(data) && !memcmp(reply, data, len));
    /* Without DP callbacks an explicit report on the bound session still
     * succeeds and advances the report SN. */
    clear_packets(&peer);
    CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) == 0 &&
          state.dp_report_sn == 1 && peer.complete == 1);
    CHECK(tuya_ble_dp_report_with_time(&state, all_types, sizeof(all_types), 1700000000, true) == 0 &&
          state.dp_report_sn == 2 && peer.complete == 2);
    return 0;
}

/* Hey Tuya voice control (0x0094): App->device opcodes (including the
 * HEARTBEAT keep-alive) reach the callback
 * with their [Version][Type][Opcode] header; a device-originated opcode
 * inbound is consumed silently; each valid frame is ACKed at the frame
 * level with one byte, and the device's own requests ride the session key. */
static int voice_control_roundtrip(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key12[16], data[512];
    size_t len;
    CHECK(unbound_handshake(&state, &peer, key12) == 0);

    uint8_t start[3] = {0, TUYA_BLE_VOICE_TYPE_CONTROL, TUYA_BLE_VOICE_OP_START_RECORD};
    CHECK(receive(&state, 12, key12, 0x94, 3, start, sizeof(start)) == 0);
    CHECK(peer.voice_events == 1 && peer.voice_op == TUYA_BLE_VOICE_OP_START_RECORD);
    CHECK(peer.voice_ver == 0 && peer.voice_type == TUYA_BLE_VOICE_TYPE_CONTROL);
    CHECK(peer.complete == 1);
    CHECK(response(&peer, 0, key12, 12, 0x94, 3, data, &len) == 0);
    CHECK(len == 1 && data[0] == 0);

    /* STOP_RECORD and ERROR_NOTIFY. */
    uint8_t stop[3] = {0, 0, TUYA_BLE_VOICE_OP_STOP_RECORD};
    CHECK(receive(&state, 12, key12, 0x94, 4, stop, sizeof(stop)) == 0);
    CHECK(peer.voice_events == 2 && peer.voice_op == TUYA_BLE_VOICE_OP_STOP_RECORD);
    uint8_t err[3] = {0, 0, TUYA_BLE_VOICE_OP_ERROR_NOTIFY};
    CHECK(receive(&state, 12, key12, 0x94, 5, err, sizeof(err)) == 0);
    CHECK(peer.voice_events == 3 && peer.voice_op == TUYA_BLE_VOICE_OP_ERROR_NOTIFY);

    /* A device-originated opcode inbound: consumed, logged, never delivered. */
    uint8_t echo[3] = {0, 0, TUYA_BLE_VOICE_OP_REQUEST_START};
    CHECK(receive(&state, 12, key12, 0x94, 6, echo, sizeof(echo)) == 0);
    CHECK(peer.voice_events == 3 && peer.complete == 4);
    CHECK(response(&peer, 3, key12, 12, 0x94, 6, data, &len) == 0 && len == 1);

    /* The device's own request rides the session key with the 3-byte body;
     * its ack_sn references the last inbound frame (sn=6 above). */
    clear_packets(&peer);
    CHECK(tuya_ble_send_voice_control(&state, TUYA_BLE_VOICE_OP_REQUEST_START) == 0);
    CHECK(peer.complete == 1);
    CHECK(response(&peer, 0, key12, 12, 0x94, 6, data, &len) == 0);
    CHECK(len == 3 && data[0] == 0 && data[1] == 0 && data[2] == TUYA_BLE_VOICE_OP_REQUEST_START);
    /* App-originated opcodes are refused by the send API. */
    CHECK(tuya_ble_send_voice_control(&state, TUYA_BLE_VOICE_OP_START_RECORD) == -1);
    CHECK(peer.complete == 1);

    /* Malformed (short) payload: no callback, no ACK. */
    clear_packets(&peer);
    uint8_t short_frame[2] = {0, 0};
    CHECK(receive(&state, 12, key12, 0x94, 7, short_frame, sizeof(short_frame)) == 0);
    CHECK(peer.voice_events == 3 && peer.complete == 0);

    /* HEARTBEAT (0x05): delivered like any App->device opcode and ACKed. */
    uint8_t hb[3] = {0, 0, TUYA_BLE_VOICE_OP_HEARTBEAT};
    CHECK(receive(&state, 12, key12, 0x94, 8, hb, sizeof(hb)) == 0);
    CHECK(peer.voice_events == 4 && peer.voice_op == TUYA_BLE_VOICE_OP_HEARTBEAT);
    CHECK(response(&peer, 0, key12, 12, 0x94, 8, data, &len) == 0 && len == 1);
    /* Error reason 3 shares the control-class START_RECORD value. */
    uint8_t error[3] = {0, TUYA_BLE_VOICE_TYPE_ERROR, 3};
    CHECK(receive(&state, 12, key12, 0x94, 9, error, sizeof(error)) == 0);
    CHECK(peer.voice_events == 5 && peer.voice_type == TUYA_BLE_VOICE_TYPE_ERROR && peer.voice_op == 3);
    CHECK(response(&peer, 1, key12, 12, 0x94, 9, data, &len) == 0 && len == 1);
    return 0;
}

/* Before Pairing the voice gate drops 0x0094 without a response. */
static int voice_control_is_gated(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key11v[16], key12[16] = {0};
    CHECK(setup(&state, &peer, 0) == 0);
    CHECK(key11(key11v) == 0);
    uint8_t frame[3] = {0, 0, TUYA_BLE_VOICE_OP_START_RECORD};
    CHECK(receive(&state, 11, key11v, 0x94, 1, frame, sizeof(frame)) == 0);
    CHECK(peer.voice_events == 0 && peer.complete == 0);
    CHECK(receive(&state, 12, key12, 0x94, 2, frame, sizeof(frame)) == 0);
    CHECK(peer.voice_events == 0 && peer.complete == 0);
    return 0;
}

static int single_mode_pair_binds_and_reconnects(void)
{
    for (unsigned beacon_len = 0; beacon_len <= 16; beacon_len += 16) {
        tuya_ble_prov_state_t state;
        control_peer_t peer;
        uint8_t key12[16], key15[16], first[16], binding[98], reply[512];
        uint8_t wire[512], frame[512], material[38], request[] = {0, 244}, command[512];
        size_t len, binding_len = 82 + beacon_len;
        CHECK(single_mode_device_info(&state, &peer, key12) == 0);
        CHECK(make_pair_binding(binding, beacon_len) == 0);
        size_t n = make_packet(wire, 12, key12, 1, 2, binding, binding_len);
        /* Match the phone trace: 96-byte Frame plus a full CBC padding block. */
        CHECK(crypt(0, key12, wire + 1, wire + 17, n - 17, frame) == 0);
        memset(frame + n - 17, 16, 16);
        CHECK(crypt(1, key12, wire + 1, frame, n - 1, wire + 17) == 0);
        peer.busy = beacon_len != 0;
        CHECK(deliver(&state, wire, n + 16) == 0);
        CHECK(peer.activations == 1);
        CHECK(!strcmp(peer.activation_dev_id, "dev1234567890abcdef012"));
        CHECK(!strcmp(peer.activation_local, local_key) && !strcmp(peer.activation_secret, secret_key));
        CHECK(state.cfg.local_key == state.bound_local_key && (state.rsp_data[7] & 128));
        if (peer.busy) {
            CHECK(peer.complete == 0 && state.tx_count == 1);
            peer.busy = 0;
            CHECK(tuya_ble_prov_tx_ready(&state) == 0);
        }
        CHECK(peer.complete == 1); /* No WiFi network-status frame on single-mode BLE. */
        CHECK(response(&peer, 0, key12, 12, 1, 2, reply, &len) == 0 && len == 1 && reply[0] == 0);
        tuya_ble_prov_close(&state);
        CHECK((state.rsp_data[7] & 128) && !strcmp(state.cfg.local_key, local_key));
        clear_packets(&peer);
        CHECK(key14(first) == 0);
        CHECK(receive(&state, 14, first, 0, 1, request, sizeof(request)) == 0);
        CHECK(response(&peer, 0, first, 14, 0, 1, reply, &len) == 0 && reply[5] == 1);
        memcpy(material, local_key, 16); memcpy(material + 16, secret_key, 16);
        memcpy(material + 32, reply + 6, 6);
        CHECK(mbedtls_md5(material, sizeof(material), key15) == 0);
        if (beacon_len) {
            /* Bound reauthentication must never replace saved credentials
             * using fields carried in the new pair request. */
            binding[46 + beacon_len] ^= 1;
            CHECK(receive(&state, 15, key15, 1, 2, binding, binding_len) == 0);
        } else {
            CHECK(receive(&state, 15, key15, 1, 2, identity, 16) == 0);
        }
        CHECK(!strcmp(state.cfg.local_key, local_key));
        CHECK(response(&peer, 1, key15, 15, 1, 2, reply, &len) == 0 && reply[0] == 2);
        CHECK(peer.complete == 2 && peer.activations == 1);
        clear_packets(&peer);
        n = dp_command(command, all_types, sizeof(all_types));
        CHECK(receive(&state, 15, key15, 0x27, 3, command, n) == 0);
        CHECK(peer.writes == 1);
        CHECK(response(&peer, 0, key15, 15, 0x27, 3, reply, &len) == 0 && reply[5] == 0);
        CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) == 0);
    }
    return 0;
}

static int single_mode_pair_accepts_padded_virtual_id(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key12[16], binding[98], reply[512];
    size_t len;
    CHECK(single_mode_device_info(&state, &peer, key12) == 0);
    CHECK(make_pair_binding(binding, 0) == 0);
    /* Real App trace: a 16-byte virtual ID in the fixed 22-byte field,
     * followed by six zero-padding bytes. */
    memset(binding + 22, 0, 22);
    memcpy(binding + 22, identity, 16);
    CHECK(receive(&state, 12, key12, 1, 2, binding, 82) == 0);
    CHECK(peer.activations == 1 && !strcmp(peer.activation_dev_id, identity));
    CHECK(response(&peer, 0, key12, 12, 1, 2, reply, &len) == 0 && reply[0] == 0);
    CHECK(state.cfg.local_key == state.bound_local_key && (state.rsp_data[7] & 128));
    return 0;
}

static int single_mode_pair_allows_immediate_bound_control(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key12[16], key15[16], binding[98], material[38], command[512], reply[512];
    size_t len;
    CHECK(single_mode_device_info(&state, &peer, key12) == 0);
    CHECK(make_pair_binding(binding, 0) == 0);
    memset(binding + 22, 0, 22);
    memcpy(binding + 22, identity, 16);
    CHECK(receive(&state, 12, key12, 1, 2, binding, 82) == 0);
    CHECK(peer.activations == 1);
    CHECK(response(&peer, 0, key12, 12, 1, 2, reply, &len) == 0 && reply[0] == 0);
    memcpy(material, local_key, 16);
    memcpy(material + 16, secret_key, 16);
    memcpy(material + 32, state.pair_rand, 6);
    CHECK(mbedtls_md5(material, sizeof(material), key15) == 0);
    /* The real App keeps the original GATT connection and sends KEY_15
     * directly after the first pair ACK, without a KEY_14 device-info exchange. */
    CHECK(receive(&state, 15, key15, 3, 3, NULL, 0) == 0);
    CHECK(peer.queries == 1 && peer.complete == 2);
    CHECK(response(&peer, 1, key15, 15, 3, 3, reply, &len) == 0 && reply[0] == 0);
    size_t n = dp_command(command, all_types, sizeof(all_types));
    CHECK(receive(&state, 15, key15, 0x27, 4, command, n) == 0);
    CHECK(peer.writes == 1 && peer.complete == 3);
    CHECK(tuya_ble_dp_report(&state, all_types, sizeof(all_types), false) == 0);
    return 0;
}

static int bound_session_ignores_activation_delivery(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key15[16];
    CHECK(handshake(&state, &peer, key15) == 0);
    CHECK(receive(&state, 15, key15, 0x001B, 3,
                  activation_payload, strlen(activation_payload)) == 0);
    CHECK(!peer.activations && !peer.complete && state.last_rx_sn == 2);
    CHECK(state.handshake_bound && state.authenticated && state.paired);
    CHECK(strcmp(state.cfg.local_key, local_key) == 0);
    CHECK(strcmp(state.cfg.secret_key, secret_key) == 0);
    CHECK(receive(&state, 15, key15, 3, 3, NULL, 0) == 0);
    CHECK(peer.queries == 1 && peer.complete == 1);
    return 0;
}

/* AI voice frames: the App routes 0x0091 to its AI audio delegate; 0x0031
 * selects Alexa. Audio is an unsolicited notification with ACK_SN=0.
 * The API formats [Version][Sn][Type][Flag][Len][audio]
 * and rides the bound session; the response-skipping bit is honoured and a
 * per-frame reply from the App is accepted without a callback. */
static int live_voice_preserves_partial_packet(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], reply[512];
    const uint8_t frame[40] = {0x12, 0x34};
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    peer.busy_after = 1;
    CHECK(tuya_ble_try_send_voice_frame(&state, 8, 2, frame, sizeof(frame), false) == 0);
    CHECK(state.tx_count == 1 && state.tx_offset && peer.used && !peer.complete);
    uint32_t sn = state.sn;
    CHECK(tuya_ble_try_send_voice_frame(&state, 9, 2, frame, sizeof(frame), false) == TUYA_BLE_SEND_BUSY);
    CHECK(state.sn == sn && state.tx_count == 1);
    const uint8_t stop[] = {0, 0, TUYA_BLE_VOICE_OP_STOP_RECORD};
    CHECK(receive(&state, 15, key, 0x94, 3, stop, sizeof(stop)) == 0);
    peer.busy_after = 0;
    CHECK(tuya_ble_prov_tx_ready(&state) == 0 && peer.complete == 2);
    CHECK(response(&peer, 0, key, 15, 0x91, 0, reply, &len) == 0 && len == 47 && reply[2] == 8);
    CHECK(!memcmp(reply + 7, frame, sizeof(frame)));
    CHECK(response(&peer, 1, key, 15, 0x94, 3, reply, &len) == 0 && len == 1 && !reply[0]);
    return 0;
}

static int voice_frame_sends_and_replies(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key12[16], key15[16], binding[98], material[38], data[512];
    size_t len;
    static const uint8_t audio[] = {0xDE, 0xAD, 0xBE, 0xEF};
    CHECK(single_mode_device_info(&state, &peer, key12) == 0);
    CHECK(make_pair_binding(binding, 0) == 0);
    CHECK(receive(&state, 12, key12, 1, 2, binding, 82) == 0);
    CHECK(response(&peer, 0, key12, 12, 1, 2, data, &len) == 0);
    memcpy(material, local_key, 16);
    memcpy(material + 16, secret_key, 16);
    memcpy(material + 32, state.pair_rand, 6);
    CHECK(mbedtls_md5(material, sizeof(material), key15) == 0);
    /* The pair binding keeps the connection in the bound form: a KEY_15
     * query completes the live session handshake before frames may flow. */
    CHECK(receive(&state, 15, key15, 3, 3, NULL, 0) == 0);
    clear_packets(&peer);
    CHECK(tuya_ble_send_voice_frame(&state, 7, TUYA_BLE_VOICE_FORMAT_OPUS,
                                    audio, sizeof(audio), false) == 0);
    CHECK(peer.complete == 1);
    CHECK(response(&peer, 0, key15, 15, 0x91, 0, data, &len) == 0);
    CHECK(len == 7 + sizeof(audio));
    CHECK(data[0] == 0 && data[1] == 0 && data[2] == 7);
    CHECK(data[3] == 0x80 && data[4] == TUYA_BLE_VOICE_FORMAT_OPUS);
    CHECK(data[5] == 0 && data[6] == sizeof(audio));
    CHECK(memcmp(data + 7, audio, sizeof(audio)) == 0);
    /* Per-frame reply from the App parses and does not disturb the session. */
    uint8_t reply[6] = {0, 0, 7, 0x80, TUYA_BLE_VOICE_FORMAT_OPUS, 0};
    CHECK(receive(&state, 15, key15, 0x91, 4, reply, sizeof(reply)) == 0);
    /* 16 kbps Opus has its own App format code (2), distinct from 32 kbps
     * (1). Resume must keep the caller's audio sequence unchanged. */
    clear_packets(&peer);
    CHECK(tuya_ble_send_voice_frame(&state, 8, 2, audio, sizeof(audio), true) == 0);
    CHECK(response(&peer, 0, key15, 15, 0x91, 0, data, &len) == 0);
    CHECK(data[2] == 8 && data[3] == 0 && data[4] == 2);
    CHECK(memcmp(data + 7, audio, sizeof(audio)) == 0);
    /* Backpressure: a full TX queue returns TUYA_BLE_SEND_BUSY without
     * advancing the Frame SN, and retries succeed once the queue drains. */
    clear_packets(&peer);
    peer.busy = 1;
    for (unsigned i = 0; i < TUYA_BLE_TX_QUEUE_DEPTH; i++) {
        CHECK(tuya_ble_send_voice_frame(&state, (uint16_t)(9 + i),
                                        TUYA_BLE_VOICE_FORMAT_OPUS,
                                        audio, sizeof(audio), false) == 0);
    }
    CHECK(!peer.complete && state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH);
    uint32_t send_sn = state.sn;
    CHECK(tuya_ble_send_voice_frame(&state, 99, TUYA_BLE_VOICE_FORMAT_OPUS,
                                    audio, sizeof(audio), false) == TUYA_BLE_SEND_BUSY);
    CHECK(state.sn == send_sn && state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH);
    peer.busy = 0;
    CHECK(tuya_ble_prov_tx_ready(&state) == 0);
    CHECK(peer.complete == TUYA_BLE_TX_QUEUE_DEPTH && !state.tx_count);
    clear_packets(&peer);
    CHECK(tuya_ble_send_voice_frame(&state, 99, TUYA_BLE_VOICE_FORMAT_OPUS,
                                    audio, sizeof(audio), false) == 0);
    CHECK(response(&peer, 0, key15, 15, 0x91, 0, data, &len) == 0);
    CHECK(data[1] == 0 && data[2] == 99);
    return 0;
}

static int single_mode_pair_rejects_bad_binding(void)
{
    for (unsigned bad = 0; bad < 10; bad++) {
        tuya_ble_prov_state_t state;
        control_peer_t peer;
        uint8_t key12[16], binding[98], reply[512];
        size_t len, binding_len = 82;
        CHECK(single_mode_device_info(&state, &peer, key12) == 0);
        CHECK(make_pair_binding(binding, 0) == 0);
        switch (bad) {
        case 0: binding[81] ^= 1; break; /* Invalid cloud proof. */
        case 1: binding_len--; break;
        case 2: binding[44] = 1; break; /* Invalid beacon length. */
        case 3: binding[46] = 0; break;
        case 4: binding[62] = 0; break;
        case 5: binding[22] = 0; break;
        case 6: state.cfg.activation_info = NULL; break;
        case 7: peer.activation_rc = 7; break;
        case 8: binding[0] ^= 1; break;
        case 9: binding[38] = 0; break; /* Nonzero garbage after a padded ID. */
        }
        CHECK(receive(&state, 12, key12, 1, 2, binding, binding_len) == 0);
        CHECK(peer.activations == (bad == 7 ? 1u : 0u) && peer.complete == 1);
        CHECK(response(&peer, 0, key12, 12, 1, 2, reply, &len) == 0 && len == 1 && reply[0] == 1);
        CHECK(!state.cfg.local_key && !(state.rsp_data[7] & 128) && !state.authenticated);
    }
    return 0;
}

static int single_mode_ble_id_pair_stays_unbound(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key12[16], reply[512];
    size_t len;
    CHECK(single_mode_device_info(&state, &peer, key12) == 0);
    CHECK(receive(&state, 12, key12, 1, 2, identity, 16) == 0);
    CHECK(state.authenticated && !state.cfg.local_key && peer.complete == 1 && !peer.activations);
    CHECK(response(&peer, 0, key12, 12, 1, 2, reply, &len) == 0 && reply[0] == 0);
    CHECK(receive(&state, 12, key12, 0x001B, 3,
                  activation_payload, strlen(activation_payload)) == 0);
    CHECK(!peer.activations && peer.complete == 1 && state.last_rx_sn == 2);
    CHECK(!state.cfg.local_key && !state.cfg.secret_key && !(state.rsp_data[7] & 128));
    return 0;
}

static int wifi_pair_does_not_install_ble_binding(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t first[16], key12[16], reply[512], material[22], binding[98], request[] = {0, 244};
    size_t len;
    CHECK(setup(&state, &peer, 0) == 0 && key11(first) == 0);
    CHECK(receive(&state, 11, first, 0, 1, request, sizeof(request)) == 0);
    CHECK(response(&peer, 0, first, 11, 0, 1, reply, &len) == 0);
    memcpy(material, first, 16); memcpy(material + 16, reply + 6, 6);
    CHECK(mbedtls_md5(material, sizeof(material), key12) == 0);
    CHECK(make_pair_binding(binding, 0) == 0);
    clear_packets(&peer);
    CHECK(receive(&state, 12, key12, 1, 2, binding, 82) == 0);
    CHECK(state.authenticated && !state.cfg.local_key && !peer.activations && peer.complete == 2);
    return 0;
}

/* 0x001D is opaque in either paired form. The maximum binary payload uses
 * low-MTU Trsmitr in both directions and receives no automatic reply. */
static int passthrough_roundtrip(void)
{
    for (unsigned bound = 0; bound < 2; bound++) {
        tuya_ble_prov_state_t state;
        control_peer_t peer;
        uint8_t key[16], data[258], reply[512];
        size_t len;
        CHECK(TUYA_BLE_PASSTHROUGH_MAX_LEN == sizeof(data));
        for (size_t i = 0; i < sizeof(data); i++) data[i] = (uint8_t)i;
        CHECK((bound ? handshake(&state, &peer, key)
                     : unbound_handshake(&state, &peer, key)) == 0);
        uint8_t mode = bound ? 15 : 12;
        CHECK(receive(&state, mode, key, 0x1d, 3, data, sizeof(data)) == 0);
        CHECK(peer.passthrough_events == 1 && peer.passthrough_len == sizeof(data));
        CHECK(!memcmp(peer.passthrough_data, data, sizeof(data)));
        CHECK(!peer.complete && !peer.writes && !peer.queries && !credentials_called);
        CHECK(receive(&state, mode, key, 0x1d, 3, data, sizeof(data)) == 0);
        CHECK(peer.passthrough_events == 1 && !peer.complete); /* Replay. */
        CHECK(tuya_ble_send_passthrough(&state, data, sizeof(data)) == 0);
        CHECK(peer.complete == 1 && peer.notifications > 10);
        CHECK(response(&peer, 0, key, mode, 0x1d, 0, reply, &len) == 0);
        CHECK(len == sizeof(data) && !memcmp(reply, data, len));
    }
    return 0;
}

static int passthrough_is_gated_and_bounded(void)
{
    for (unsigned bound = 0; bound < 2; bound++) {
        tuya_ble_prov_state_t state;
        control_peer_t peer;
        uint8_t first[16], key[16], material[38], reply[512];
        uint8_t data[259] = {0, 0xff, 0x80}, request[] = {0, 244};
        size_t len;
        uint8_t mode = bound ? 15 : 12;
        uint8_t initial_mode = bound ? 14 : 11;
        CHECK(setup(&state, &peer, bound) == 0);
        CHECK(tuya_ble_send_passthrough(&state, data, 1) < 0);
        CHECK((bound ? key14(first) : key11(first)) == 0);
        CHECK(receive(&state, initial_mode, first, 0x1d, 1, data, 1) == 0);
        CHECK(!peer.passthrough_events && !peer.complete && !state.last_rx_sn);
        CHECK(receive(&state, initial_mode, first, 0, 1, request, sizeof(request)) == 0);
        CHECK(response(&peer, 0, first, initial_mode, 0, 1, reply, &len) == 0);
        size_t prefix = bound ? 32 : 16;
        if (bound) {
            memcpy(material, local_key, 16);
            memcpy(material + 16, secret_key, 16);
        } else {
            memcpy(material, first, 16);
        }
        memcpy(material + prefix, reply + 6, 6);
        CHECK(mbedtls_md5(material, prefix + 6, key) == 0);
        clear_packets(&peer);
        tuya_ble_prov_set_paired(&state, true);
        CHECK(receive(&state, mode, key, 0x1d, 2, data, 1) == 0);
        CHECK(tuya_ble_send_passthrough(&state, data, 1) < 0);
        CHECK(!peer.passthrough_events && !peer.complete && state.last_rx_sn == 1);
        CHECK(receive(&state, mode, key, 1, 2, identity, 16) == 0);
        CHECK(state.authenticated && state.paired);
        clear_packets(&peer);
        CHECK(receive(&state, initial_mode, first, 0x1d, 3, data, 1) == 0);
        CHECK(receive(&state, 0, NULL, 0x1d, 3, data, 1) == 0);
        CHECK(!peer.passthrough_events && !peer.complete && state.last_rx_sn == 2);
        CHECK(receive(&state, mode, key, 0x1d, 3, data, sizeof(data)) == 0);
        CHECK(receive(&state, mode, key, 0x1d, 4, NULL, 0) == 0);
        CHECK(!peer.passthrough_events && !peer.complete);
        uint32_t send_sn = state.sn;
        CHECK(tuya_ble_send_passthrough(NULL, data, 1) < 0);
        CHECK(tuya_ble_send_passthrough(&state, NULL, 1) < 0);
        CHECK(tuya_ble_send_passthrough(&state, data, 0) < 0);
        CHECK(tuya_ble_send_passthrough(&state, data, sizeof(data)) < 0);
        CHECK(tuya_ble_send_passthrough(&state, data, UINT16_MAX) < 0);
        CHECK(state.sn == send_sn && !state.tx_count && !peer.complete);
        state.cfg.passthrough = NULL;
        CHECK(receive(&state, mode, key, 0x1d, 5, data, 1) == 0);
        CHECK(!peer.passthrough_events && !peer.complete);
        CHECK(tuya_ble_send_passthrough(&state, data, 1) == 0); /* TX-only port. */
        CHECK(response(&peer, 0, key, mode, 0x1d, 0, reply, &len) == 0);
        CHECK(len == 1 && reply[0] == data[0]);
        state.cfg.passthrough = passthrough_reply;
        tuya_ble_prov_close(&state);
        clear_packets(&peer);
        CHECK(state.cfg.passthrough == passthrough_reply);
        CHECK(tuya_ble_send_passthrough(&state, data, 1) < 0);
        CHECK(receive(&state, mode, key, 0x1d, 6, data, 1) == 0);
        CHECK(!peer.passthrough_events && !peer.complete);
    }
    return 0;
}

static int passthrough_backpressure_copies_payloads(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], data[258], reply[512];
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    peer.busy = 1;
    for (unsigned i = 0; i < TUYA_BLE_TX_QUEUE_DEPTH; i++) {
        memset(data, 0x30 + i, sizeof(data));
        CHECK(tuya_ble_send_passthrough(&state, data, sizeof(data)) == 0);
        memset(data, 0, sizeof(data)); /* The queue must own its copy. */
    }
    CHECK(!peer.complete && state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH);
    uint32_t send_sn = state.sn;
    CHECK(tuya_ble_send_passthrough(&state, data, sizeof(data)) == TUYA_BLE_SEND_BUSY);
    CHECK(state.sn == send_sn && state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH);
    peer.busy = 0;
    CHECK(tuya_ble_prov_tx_ready(&state) == 0);
    CHECK(peer.complete == TUYA_BLE_TX_QUEUE_DEPTH && !state.tx_count);
    for (unsigned i = 0; i < TUYA_BLE_TX_QUEUE_DEPTH; i++) {
        CHECK(response(&peer, i, key, 15, 0x1d, 0, reply, &len) == 0);
        CHECK(len == sizeof(data));
        for (size_t j = 0; j < len; j++) CHECK(reply[j] == 0x30 + i);
    }
    clear_packets(&peer);
    CHECK(tuya_ble_send_passthrough(&state, data, sizeof(data)) == 0);
    CHECK(response(&peer, 0, key, 15, 0x1d, 0, reply, &len) == 0);
    CHECK(len == sizeof(data) && !memcmp(reply, data, len));
    clear_packets(&peer);
    peer.entropy_fail = 1;
    CHECK(tuya_ble_send_passthrough(&state, data, 1) < 0);
    CHECK(!state.tx_count && !peer.complete);
    peer.entropy_fail = 0;
    state.sn = UINT32_MAX;
    CHECK(tuya_ble_send_passthrough(&state, data, 1) < 0);
    CHECK(!state.tx_count && !peer.complete);
    return 0;
}

/* 0x0023 general data passthrough is opaque in either paired form, stays
 * separate from 0x001D, and receives no automatic reply. */
static int general_passthrough_roundtrip(void)
{
    for (unsigned bound = 0; bound < 2; bound++) {
        tuya_ble_prov_state_t state;
        control_peer_t peer;
        uint8_t key[16], data[258], reply[512];
        size_t len;
        CHECK(TUYA_BLE_PASSTHROUGH_MAX_LEN == sizeof(data));
        for (size_t i = 0; i < sizeof(data); i++) data[i] = (uint8_t)(255 - i);
        CHECK((bound ? handshake(&state, &peer, key)
                     : unbound_handshake(&state, &peer, key)) == 0);
        uint8_t mode = bound ? 15 : 12;
        CHECK(receive(&state, mode, key, 0x23, 3, data, sizeof(data)) == 0);
        CHECK(peer.general_passthrough_events == 1 && peer.general_passthrough_len == sizeof(data));
        CHECK(!memcmp(peer.general_passthrough_data, data, sizeof(data)));
        CHECK(!peer.passthrough_events && !peer.complete && !peer.writes && !peer.queries &&
              !credentials_called);
        CHECK(receive(&state, mode, key, 0x23, 3, data, sizeof(data)) == 0);
        CHECK(peer.general_passthrough_events == 1 && !peer.complete); /* Replay. */
        CHECK(tuya_ble_send_general_passthrough(&state, data, sizeof(data)) == 0);
        CHECK(peer.complete == 1 && peer.notifications > 10);
        CHECK(response(&peer, 0, key, mode, 0x23, 0, reply, &len) == 0);
        CHECK(len == sizeof(data) && !memcmp(reply, data, len));
        clear_packets(&peer);
        /* 0x001D and 0x0023 remain independent on the same session. */
        CHECK(receive(&state, mode, key, 0x1d, 4, data, 4) == 0);
        CHECK(peer.passthrough_events == 1 && peer.passthrough_len == 4 &&
              peer.general_passthrough_events == 1);
    }
    return 0;
}

static int general_passthrough_is_gated_and_bounded(void)
{
    for (unsigned bound = 0; bound < 2; bound++) {
        tuya_ble_prov_state_t state;
        control_peer_t peer;
        uint8_t first[16], key[16], material[38], reply[512];
        uint8_t data[259] = {0, 0xff, 0x80}, request[] = {0, 244};
        size_t len;
        uint8_t mode = bound ? 15 : 12;
        uint8_t initial_mode = bound ? 14 : 11;
        CHECK(setup(&state, &peer, bound) == 0);
        CHECK(tuya_ble_send_general_passthrough(&state, data, 1) < 0);
        CHECK((bound ? key14(first) : key11(first)) == 0);
        CHECK(receive(&state, initial_mode, first, 0x23, 1, data, 1) == 0);
        CHECK(!peer.general_passthrough_events && !peer.complete && !state.last_rx_sn);
        CHECK(receive(&state, initial_mode, first, 0, 1, request, sizeof(request)) == 0);
        CHECK(response(&peer, 0, first, initial_mode, 0, 1, reply, &len) == 0);
        size_t prefix = bound ? 32 : 16;
        if (bound) {
            memcpy(material, local_key, 16);
            memcpy(material + 16, secret_key, 16);
        } else {
            memcpy(material, first, 16);
        }
        memcpy(material + prefix, reply + 6, 6);
        CHECK(mbedtls_md5(material, prefix + 6, key) == 0);
        clear_packets(&peer);
        tuya_ble_prov_set_paired(&state, true);
        CHECK(receive(&state, mode, key, 0x23, 2, data, 1) == 0);
        CHECK(tuya_ble_send_general_passthrough(&state, data, 1) < 0);
        CHECK(!peer.general_passthrough_events && !peer.complete && state.last_rx_sn == 1);
        CHECK(receive(&state, mode, key, 1, 2, identity, 16) == 0);
        CHECK(state.authenticated && state.paired);
        clear_packets(&peer);
        CHECK(receive(&state, initial_mode, first, 0x23, 3, data, 1) == 0);
        CHECK(receive(&state, 0, NULL, 0x23, 3, data, 1) == 0);
        CHECK(!peer.general_passthrough_events && !peer.complete && state.last_rx_sn == 2);
        CHECK(receive(&state, mode, key, 0x23, 3, data, sizeof(data)) == 0);
        CHECK(receive(&state, mode, key, 0x23, 4, NULL, 0) == 0);
        CHECK(!peer.general_passthrough_events && !peer.complete);
        uint32_t send_sn = state.sn;
        CHECK(tuya_ble_send_general_passthrough(NULL, data, 1) < 0);
        CHECK(tuya_ble_send_general_passthrough(&state, NULL, 1) < 0);
        CHECK(tuya_ble_send_general_passthrough(&state, data, 0) < 0);
        CHECK(tuya_ble_send_general_passthrough(&state, data, sizeof(data)) < 0);
        CHECK(tuya_ble_send_general_passthrough(&state, data, UINT16_MAX) < 0);
        CHECK(state.sn == send_sn && !state.tx_count && !peer.complete);
        state.cfg.general_passthrough = NULL;
        CHECK(receive(&state, mode, key, 0x23, 5, data, 1) == 0);
        CHECK(!peer.general_passthrough_events && !peer.complete);
        CHECK(tuya_ble_send_general_passthrough(&state, data, 1) == 0); /* TX-only port. */
        CHECK(response(&peer, 0, key, mode, 0x23, 0, reply, &len) == 0);
        CHECK(len == 1 && reply[0] == data[0]);
        state.cfg.general_passthrough = general_passthrough_reply;
        tuya_ble_prov_close(&state);
        clear_packets(&peer);
        CHECK(state.cfg.general_passthrough == general_passthrough_reply);
        CHECK(tuya_ble_send_general_passthrough(&state, data, 1) < 0);
        CHECK(receive(&state, mode, key, 0x23, 6, data, 1) == 0);
        CHECK(!peer.general_passthrough_events && !peer.complete);
    }
    return 0;
}

static int general_passthrough_backpressure_copies_payloads(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key[16], data[258], reply[512];
    size_t len;
    CHECK(handshake(&state, &peer, key) == 0);
    peer.busy = 1;
    for (unsigned i = 0; i < TUYA_BLE_TX_QUEUE_DEPTH; i++) {
        memset(data, 0x40 + i, sizeof(data));
        CHECK(tuya_ble_send_general_passthrough(&state, data, sizeof(data)) == 0);
        memset(data, 0, sizeof(data)); /* The queue must own its copy. */
    }
    CHECK(!peer.complete && state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH);
    uint32_t send_sn = state.sn;
    CHECK(tuya_ble_send_general_passthrough(&state, data, sizeof(data)) == TUYA_BLE_SEND_BUSY);
    CHECK(state.sn == send_sn && state.tx_count == TUYA_BLE_TX_QUEUE_DEPTH);
    peer.busy = 0;
    CHECK(tuya_ble_prov_tx_ready(&state) == 0);
    CHECK(peer.complete == TUYA_BLE_TX_QUEUE_DEPTH && !state.tx_count);
    for (unsigned i = 0; i < TUYA_BLE_TX_QUEUE_DEPTH; i++) {
        CHECK(response(&peer, i, key, 15, 0x23, 0, reply, &len) == 0);
        CHECK(len == sizeof(data));
        for (size_t j = 0; j < len; j++) CHECK(reply[j] == 0x40 + i);
    }
    clear_packets(&peer);
    peer.entropy_fail = 1;
    CHECK(tuya_ble_send_general_passthrough(&state, data, 1) < 0);
    CHECK(!state.tx_count && !peer.complete);
    peer.entropy_fail = 0;
    state.sn = UINT32_MAX;
    CHECK(tuya_ble_send_general_passthrough(&state, data, 1) < 0);
    CHECK(!state.tx_count && !peer.complete);
    return 0;
}

static int bind_api_validation(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    CHECK(setup(&state, &peer, 0) == 0);
    CHECK(tuya_ble_prov_bind(NULL, local_key, secret_key) == -1);
    CHECK(tuya_ble_prov_bind(&state, NULL, secret_key) == -1);
    CHECK(tuya_ble_prov_bind(&state, local_key, NULL) == -1);
    CHECK(tuya_ble_prov_bind(&state, "short", secret_key) == -1);
    CHECK(tuya_ble_prov_bind(&state, local_key, "0123456789abcdef0") == -1);
    CHECK(state.cfg.local_key == NULL && !(state.rsp_data[7] & 128));
    CHECK(tuya_ble_prov_bind(&state, local_key, secret_key) == 0);
    CHECK(tuya_ble_prov_bind(&state, local_key, secret_key) == -1);
    CHECK(tuya_ble_prov_unbind(NULL) == -1);
    CHECK(tuya_ble_prov_unbind(&state) == 0);
    CHECK(state.cfg.local_key == NULL && peer.unbound_called == 1);
    CHECK(memcmp(state.adv_data + 15, product, 16) == 0);
    return 0;
}

static int bound_session_ready_helper(void)
{
    tuya_ble_prov_state_t state;
    control_peer_t peer;
    uint8_t key15[16];
    CHECK(!tuya_ble_prov_is_bound_session_ready(NULL));
    CHECK(setup(&state, &peer, 0) == 0);
    CHECK(!tuya_ble_prov_is_bound_session_ready(&state));
    CHECK(setup(&state, &peer, 1) == 0);
    CHECK(!tuya_ble_prov_is_bound_session_ready(&state));
    CHECK(handshake(&state, &peer, key15) == 0);
    CHECK(tuya_ble_prov_is_bound_session_ready(&state));
    state.unbind_pending = true;
    CHECK(!tuya_ble_prov_is_bound_session_ready(&state));
    state.unbind_pending = false;
    tuya_ble_prov_close(&state);
    CHECK(!tuya_ble_prov_is_bound_session_ready(&state));
    return 0;
}

static int dp_next_decodes_and_rejects_malformed(void)
{
    static const uint8_t batch[] = {
        1, TUYA_BLE_DP_TYPE_BOOL,   0, 1, 1,
        2, TUYA_BLE_DP_TYPE_VALUE,  0, 4, 0x80, 0x00, 0x00, 0x00, /* INT32_MIN */
        3, TUYA_BLE_DP_TYPE_STRING, 0, 2, 'o', 'k',
        4, TUYA_BLE_DP_TYPE_ENUM,   0, 2, 0x01, 0x02,
        5, TUYA_BLE_DP_TYPE_RAW,    0, 2, 0xDE, 0xAD,
        6, TUYA_BLE_DP_TYPE_BITMAP, 0, 4, 0x00, 0x01, 0x02, 0x03,
    };
    size_t offset = 0;
    tuya_ble_dp_tlv_t item;
    CHECK(tuya_ble_dp_next(batch, sizeof(batch), &offset, &item) == 1);
    CHECK(item.id == 1 && item.type == TUYA_BLE_DP_TYPE_BOOL && item.scalar.boolean);
    CHECK(tuya_ble_dp_next(batch, sizeof(batch), &offset, &item) == 1);
    CHECK(item.id == 2 && item.type == TUYA_BLE_DP_TYPE_VALUE && item.scalar.value == INT32_MIN);
    CHECK(tuya_ble_dp_next(batch, sizeof(batch), &offset, &item) == 1);
    CHECK(item.id == 3 && item.type == TUYA_BLE_DP_TYPE_STRING && item.len == 2 && memcmp(item.raw, "ok", 2) == 0);
    CHECK(tuya_ble_dp_next(batch, sizeof(batch), &offset, &item) == 1);
    CHECK(item.id == 4 && item.type == TUYA_BLE_DP_TYPE_ENUM && item.scalar.u32 == 0x0102u);
    CHECK(tuya_ble_dp_next(batch, sizeof(batch), &offset, &item) == 1);
    CHECK(item.id == 5 && item.type == TUYA_BLE_DP_TYPE_RAW && item.len == 2 && item.raw[0] == 0xDE && item.raw[1] == 0xAD);
    CHECK(tuya_ble_dp_next(batch, sizeof(batch), &offset, &item) == 1);
    CHECK(item.id == 6 && item.type == TUYA_BLE_DP_TYPE_BITMAP && item.scalar.u32 == 0x00010203u);
    CHECK(tuya_ble_dp_next(batch, sizeof(batch), &offset, &item) == 0 && offset == sizeof(batch));

    size_t bad_off = sizeof(batch) + 1;
    CHECK(tuya_ble_dp_next(NULL, 1, &offset, &item) == -1);
    CHECK(tuya_ble_dp_next(batch, sizeof(batch), &bad_off, &item) == -1);
    static const uint8_t zero_id[] = {0, TUYA_BLE_DP_TYPE_BOOL, 0, 1, 1};
    static const uint8_t bad_bool[] = {1, TUYA_BLE_DP_TYPE_BOOL, 0, 1, 2};
    static const uint8_t bad_val[] = {1, TUYA_BLE_DP_TYPE_VALUE, 0, 2, 0, 1};
    static const uint8_t bad_enum[] = {1, TUYA_BLE_DP_TYPE_ENUM, 0, 3, 0, 0, 1};
    static const uint8_t trunc_hdr[] = {1, TUYA_BLE_DP_TYPE_BOOL, 0};
    offset = 0; CHECK(tuya_ble_dp_next(zero_id, sizeof(zero_id), &offset, &item) == -1);
    offset = 0; CHECK(tuya_ble_dp_next(bad_bool, sizeof(bad_bool), &offset, &item) == -1);
    offset = 0; CHECK(tuya_ble_dp_next(bad_val, sizeof(bad_val), &offset, &item) == -1);
    offset = 0; CHECK(tuya_ble_dp_next(bad_enum, sizeof(bad_enum), &offset, &item) == -1);
    offset = 0; CHECK(tuya_ble_dp_next(trunc_hdr, sizeof(trunc_hdr), &offset, &item) == -1);
    return 0;
}

typedef struct {
    unsigned frames, resets;
    int rc;
    uint16_t last_sn, last_len;
    uint8_t last_format;
    uint8_t last_data[BLE_PLAY_MAX_BYTES];
} play_capture_t;

static int capture_play(uint16_t sn, uint8_t format, const uint8_t *audio,
                        uint16_t len, void *ctx)
{
    play_capture_t *cap = ctx;
    if (cap->rc) return cap->rc;
    cap->frames++;
    cap->last_sn = sn;
    cap->last_format = format;
    cap->last_len = len;
    memcpy(cap->last_data, audio, len);
    return 0;
}

static void capture_play_reset(void *ctx)
{
    play_capture_t *cap = ctx;
    cap->resets++;
}

static int voice_downlink_receives_and_replies(void)
{
    tuya_ble_prov_state_t unbound, state;
    control_peer_t ub_peer, peer;
    uint8_t key12[16], first[16], key15[16], data[512];
    size_t len;

    uint8_t frame_80[7 + 80] = {0, 0x01, 0x2C, 0x80, TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS, 0, 80};
    for (size_t i = 0; i < 80; ++i) frame_80[7 + i] = (uint8_t)(0xA0 + i);

    /* 1. Unbound and pre-pair sessions reject 0x0093 before dispatch. */
    CHECK(unbound_handshake(&unbound, &ub_peer, key12) == 0);
    CHECK(receive(&unbound, 12, key12, 0x0093, 3, frame_80, sizeof(frame_80)) == 0);
    CHECK(!ub_peer.complete && unbound.last_rx_sn == 2);

    CHECK(setup(&state, &peer, 1) == 0 && key14(first) == 0);
    CHECK(receive(&state, 14, first, 0x0093, 1, frame_80, sizeof(frame_80)) == 0);
    CHECK(!peer.complete && state.last_rx_sn == 0);

    CHECK(handshake(&state, &peer, key15) == 0);
    CHECK(receive(&state, 14, first, 0x0093, 3, frame_80, sizeof(frame_80)) == 0);
    CHECK(receive(&state, 0, NULL, 0x0093, 3, frame_80, sizeof(frame_80)) == 0);
    CHECK(!peer.complete && state.last_rx_sn == 2);

    /* 2. Unhooked 0x0093: Type bit7=1 stays quiet, Type bit7=0 replies Status=1. */
    CHECK(receive(&state, 15, key15, 0x0093, 3, frame_80, sizeof(frame_80)) == 0);
    CHECK(!peer.complete && state.last_rx_sn == 3);
    frame_80[3] = 0x00;
    CHECK(receive(&state, 15, key15, 0x0093, 4, frame_80, sizeof(frame_80)) == 0);
    CHECK(response(&peer, 0, key15, 15, 0x0093, 4, data, &len) == 0);
    CHECK(len == 6 && data[0] == 0 && data[1] == 0x01 && data[2] == 0x2C &&
          data[3] == 0x00 && data[4] == TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS && data[5] == 1);
    clear_packets(&peer);

    /* 3. Malformed headers/lengths produce neither callbacks nor replies. */
    play_capture_t cap = {0};
    ble_only_voice_t voice = {
        .play_available = true,
        .on_play = capture_play,
        .on_play_reset = capture_play_reset,
        .play_ctx = &cap,
    };
    state.cfg.voice_data = ble_only_voice_data;
    state.cfg.voice_data_ctx = &voice;
    CHECK(ble_only_voice_poll(&voice, &state, true, NULL));
    CHECK(cap.resets == 1);

    const uint8_t short_hdr[6] = {0, 0, 1, 0, 1, 0};
    const uint8_t bad_ver[8] = {1, 0, 1, 0, 1, 0, 1, 0x55};
    const uint8_t zero_len[7] = {0, 0, 1, 0, 1, 0, 0};
    const uint8_t mismatch_len[9] = {0, 0, 1, 0, 1, 0, 1, 0x55, 0x66};
    CHECK(receive(&state, 15, key15, 0x0093, 5, short_hdr, sizeof(short_hdr)) == 0);
    CHECK(receive(&state, 15, key15, 0x0093, 6, bad_ver, sizeof(bad_ver)) == 0);
    CHECK(receive(&state, 15, key15, 0x0093, 7, zero_len, sizeof(zero_len)) == 0);
    CHECK(receive(&state, 15, key15, 0x0093, 8, mismatch_len, sizeof(mismatch_len)) == 0);
    CHECK(!cap.frames && !peer.complete);

    /* 4. Valid format=0 (160B packed), 32 kbps (Type=0x80, no reply) and
     *    16 kbps (Type=0x00, Status=0). */
    uint8_t frame_160[7 + 160] = {0, 0x01, 0xF7, 0x80, TUYA_BLE_VOICE_FORMAT_OPUS_DEFAULT, 0, 160};
    memset(frame_160 + 7, 0x48, 160);
    CHECK(receive(&state, 15, key15, 0x0093, 9, frame_160, sizeof(frame_160)) == 0);
    CHECK(cap.frames == 1 && !peer.complete && cap.last_sn == 503 &&
          cap.last_format == TUYA_BLE_VOICE_FORMAT_OPUS_DEFAULT && cap.last_len == 160);

    frame_80[3] = 0x80;
    CHECK(receive(&state, 15, key15, 0x0093, 10, frame_80, sizeof(frame_80)) == 0);
    CHECK(cap.frames == 2 && !peer.complete && cap.last_sn == 300 &&
          cap.last_format == TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS &&
          cap.last_len == 80 && memcmp(cap.last_data, frame_80 + 7, 80) == 0);

    uint8_t frame_40[7 + 40] = {0, 0x00, 0x0A, 0x00, TUYA_BLE_VOICE_FORMAT_OPUS_16KBPS, 0, 40};
    memset(frame_40 + 7, 0x5A, 40);
    CHECK(receive(&state, 15, key15, 0x0093, 11, frame_40, sizeof(frame_40)) == 0);
    CHECK(cap.frames == 3 && cap.last_sn == 10 &&
          cap.last_format == TUYA_BLE_VOICE_FORMAT_OPUS_16KBPS && cap.last_len == 40);
    CHECK(response(&peer, 0, key15, 15, 0x0093, 11, data, &len) == 0);
    CHECK(len == 6 && data[1] == 0x00 && data[2] == 0x0A && data[5] == 0);
    clear_packets(&peer);

    /* 5. Application rejection (unsupported format or full queue) replies Status=1. */
    frame_40[4] = 0x03;
    CHECK(receive(&state, 15, key15, 0x0093, 12, frame_40, sizeof(frame_40)) == 0);
    CHECK(cap.frames == 3 && response(&peer, 0, key15, 15, 0x0093, 12, data, &len) == 0 &&
          len == 6 && data[5] == 1);
    clear_packets(&peer);

    frame_40[4] = TUYA_BLE_VOICE_FORMAT_OPUS_16KBPS;
    cap.rc = -1;
    CHECK(receive(&state, 15, key15, 0x0093, 13, frame_40, sizeof(frame_40)) == 0);
    CHECK(cap.frames == 3 && response(&peer, 0, key15, 15, 0x0093, 13, data, &len) == 0 &&
          len == 6 && data[5] == 1);
    clear_packets(&peer);

    /* 6. Unsubscribe or session close flushes queued playback once. */
    CHECK(ble_only_voice_poll(&voice, &state, false, NULL) && cap.resets == 2);
    CHECK(ble_only_voice_poll(&voice, &state, false, NULL) && cap.resets == 2);
    CHECK(ble_only_voice_poll(&voice, &state, true, NULL) && cap.resets == 2);
    tuya_ble_prov_close(&state);
    CHECK(ble_only_voice_poll(&voice, &state, true, NULL) && cap.resets == 3);
    return 0;
}

int test_control(void)
{
    unsigned passed = 0;
#define RUN(fn) do { CHECK(fn() == 0); passed++; } while (0)
    RUN(bound_advertisement);
    RUN(bound_control_and_query);
    RUN(codec_all_types);
    RUN(invalid_batches_are_atomic);
    RUN(unauthorized_modes_and_credentials);
    RUN(explicit_reports_and_acks);
    RUN(callback_failure_and_backpressure);
    RUN(close_and_device_info_require_fresh_pairing);
    RUN(credential_configuration);
    RUN(bound_entropy_failure);
    RUN(report_capacity_and_size_boundaries);
    RUN(example_applies_typed_dp_writes);
#if AGENTIC_KIT_LOG_LEVEL >= 3
    RUN(example_dp_operation_logs);
#else
    printf("SKIP example_dp_operation_logs (AGENTIC_KIT_LOG_LEVEL < 3)\n");
#endif
    RUN(example_reports_retry_and_drop_on_reconnect);
    RUN(example_reports_batch_query_all);
    RUN(bound_session_ignores_activation_delivery);
    RUN(bt_dev_info_reports_state);
    RUN(example_recording_roundtrip);
    RUN(example_app_stops_recording);
    RUN(example_recording_validation);
    RUN(voice_downlink_receives_and_replies);
    RUN(curtain_panel_roundtrip);
    RUN(voice_frame_sends_and_replies);
    RUN(live_voice_preserves_partial_packet);
    RUN(device_info_capability_and_v2_flags);
    RUN(voice_control_roundtrip);
    RUN(voice_control_is_gated);
    RUN(single_mode_binding_without_dp_callbacks);
    RUN(single_mode_pair_accepts_v48_tail);
    RUN(single_mode_pair_rejects_malformed_v48_tail);
    RUN(single_mode_pair_binds_and_reconnects);
    RUN(single_mode_pair_accepts_padded_virtual_id);
    RUN(single_mode_pair_allows_immediate_bound_control);
    RUN(single_mode_pair_rejects_bad_binding);
    RUN(single_mode_ble_id_pair_stays_unbound);
    RUN(wifi_pair_does_not_install_ble_binding);
    RUN(unbind_restores_unbound_form);
    RUN(unbind_clears_binding_and_session_state);
    RUN(unbind_durable_prepare);
    RUN(bind_api_validation);
    RUN(bound_session_ready_helper);
    RUN(dp_next_decodes_and_rejects_malformed);
    RUN(passthrough_roundtrip);
    RUN(passthrough_is_gated_and_bounded);
    RUN(passthrough_backpressure_copies_payloads);
    RUN(general_passthrough_roundtrip);
    RUN(general_passthrough_is_gated_and_bounded);
    RUN(general_passthrough_backpressure_copies_payloads);
#undef RUN
    printf("PASS %u BLE bound-control wire scenarios\n", passed);
    return 0;
}
