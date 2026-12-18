/**
 * @file ble_only_demo.c
 * @brief BLE-only Activation and Bound control with App-assisted binding, in one process.
 *
 * Flow (see ble_only_demo.h for the big picture):
 *  1. Cloud leg (token mode): activate the device on the cloud with its own
 *     uuid/authkey -- the cloud Activation a real App triggers -- and harvest
 *     devid / local_key / secret_key.
 *  2. BLE leg, "App" side driving the device state machine over loopback:
 *     unbound device-info handshake (KEY_11) -> extended Pairing (KEY_12)
 *     -> ACK 0x00 -> reconnect in the bound form (KEY_14/KEY_15)
 *     -> DP write and query with panel reports.
 *  3. The device-side callback persists the verified Pairing credentials
 *     in ble-only-device-state.json.
 */

#include "ble_only_demo.h"
#include "ble_only_product.h"
#include "ble_only_reports.h"
#include "iot_dp.h"
#include "iot_client.h"
#include "tuya_ble_dp.h"
#include "tuya_ble_prov.h"

#include "mbedtls/aes.h"
#include "mbedtls/md5.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TAG "ble_only"

/* Host entropy for the legacy void HAL (the checked random_fn above is what
 * the state actually uses; this satisfies the link and stays demo-grade). */
void tuya_ble_hal_random(uint8_t *buf, size_t len)
{
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        size_t got = fread(buf, 1, len, f);
        fclose(f);
        if (got == len) return;
    }
    for (size_t i = 0; i < len; i++) buf[i] = (uint8_t)rand();
}

#define FAIL(...) do { fprintf(stderr, "[%s] ", TAG); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); return -1; } while (0)
#define STEP(...) do { printf("[%s] ", TAG); printf(__VA_ARGS__); printf("\n"); } while (0)

/* -- In-process loopback peer: the "App" side of the BLE link -------------- */

#define PACKET_CAP 8

typedef struct {
    uint8_t packets[PACKET_CAP][1024];
    size_t lengths[PACKET_CAP];
    size_t used, total;
    unsigned complete, next, entropy;
    /* Device-side captures. */
    iot_client_t *local_client;
    ble_only_reports_t reports;
    unsigned activations;
} demo_peer_t;

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}
static uint32_t get32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint16_t checksum(const uint8_t *p, size_t len)
{
    uint16_t v = 0xffff;
    while (len--) {
        v ^= *p++;
        for (unsigned j = 0; j < 8; j++) v = (v & 1) ? (v >> 1) ^ 0xa001 : v >> 1;
    }
    return v;
}
static size_t varint(uint8_t *p, uint32_t v)
{
    size_t n = 0;
    do { p[n++] = (v & 127) | (v > 127 ? 128 : 0); v >>= 7; } while (v);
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

/* The "GATT write" sink: Trsmitr segments in, whole encrypted Packets out. */
static int capture(const uint8_t *p, uint16_t n, void *ctx)
{
    demo_peer_t *peer = ctx;
    size_t offset = 0;
    uint32_t part;
    if (peer->complete >= PACKET_CAP || read_varint(p, n, &offset, &part)) return -1;
    if (!part) {
        uint32_t total;
        if (peer->used || read_varint(p, n, &offset, &total) || offset >= n) return -1;
        if ((p[offset++] >> 4) != 4 || total > sizeof(peer->packets[0])) return -1;
        peer->total = total;
        peer->next = 0;
    }
    if (part != peer->next++ || offset >= n || peer->used + n - offset > peer->total) return -1;
    memcpy(peer->packets[peer->complete] + peer->used, p + offset, n - offset);
    peer->used += n - offset;
    if (peer->used == peer->total) {
        peer->lengths[peer->complete++] = peer->used;
        peer->used = 0;
    }
    return 0;
}

static int random_bytes(uint8_t *p, size_t len, void *ctx)
{
    demo_peer_t *peer = ctx;
    for (size_t i = 0; i < len; i++) p[i] = (uint8_t)(peer->entropy + i);
    peer->entropy += 17;
    return (int)len;
}

static int activation_capture(const tuya_ble_activation_info_t *info, void *ctx)
{
    demo_peer_t *peer = ctx;
    iot_client_config_t cfg = {.schema = BLE_ONLY_PRODUCT_SCHEMA};
    snprintf(cfg.devid, sizeof(cfg.devid), "%s", info->dev_id);
    snprintf(cfg.local_key, sizeof(cfg.local_key), "%s", info->local_key);
    snprintf(cfg.secret_key, sizeof(cfg.secret_key), "%s", info->secret_key);
    peer->local_client = iot_client_init_local(&cfg);
    if (!peer->local_client) FAIL("could not install local Activation state");

    FILE *f = fopen("ble-only-device-state.json", "w");
    if (!f) FAIL("could not open ble-only-device-state.json");
    int written = fprintf(f, "%s\n", info->json);
    if (fclose(f) != 0 || written < 0) FAIL("could not save Pairing credentials");
    peer->activations++;
    printf("[device] Saved Pairing credentials for %s in ble-only-device-state.json\n",
           info->dev_id);
    return 0;
}

static int write_dps(const uint8_t *tlv, size_t len, void *ctx)
{
    demo_peer_t *peer = ctx;
    return ble_only_reports_apply_write(&peer->reports, peer->local_client, tlv, len) == OPRT_OK ? 0 : -1;
}

static int query_dps(const uint8_t *ids, size_t count, void *ctx)
{
    demo_peer_t *peer = ctx;
    return ble_only_reports_queue_query(&peer->reports, peer->local_client, ids, count);
}

/* AES-CBC; the IV the "phone" uses is also the key_11 input. */
static const uint8_t phone_iv[16] = {19,18,17,16,15,14,13,12,11,10,9,8,7,6,5,4};

static int crypt(int encrypt, const uint8_t key[16], const uint8_t iv[16],
                 const uint8_t *in, size_t len, uint8_t *out)
{
    mbedtls_aes_context aes;
    uint8_t copy[16];
    memcpy(copy, iv, sizeof(copy));
    mbedtls_aes_init(&aes);
    int rc = mbedtls_aes_setkey_enc(&aes, key, 128);
    if (rc == 0 && !encrypt) rc = mbedtls_aes_setkey_dec(&aes, key, 128);
    if (rc == 0) rc = mbedtls_aes_crypt_cbc(&aes, encrypt ? MBEDTLS_AES_ENCRYPT : MBEDTLS_AES_DECRYPT,
                                            len, copy, in, out);
    mbedtls_aes_free(&aes);
    return rc;
}

/* Frame: [sn 4][ack 4][cmd 2][len 2][data][crc16 2]; Packet: [mode][IV][CT]. */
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

static int receive(tuya_ble_prov_state_t *state, uint8_t mode, const uint8_t key[16],
                   uint16_t command, uint32_t sn, const void *data, size_t len)
{
    uint8_t packet[512];
    size_t n = make_packet(packet, mode, key, command, sn, data, len);
    if (!n) FAIL("packet build failed (cmd=0x%04X)", command);
    /* Trsmitr framing: [subpkg varint][(first) total varint + version byte]
     * [chunk], one GATT-sized write per segment. */
    size_t sent = 0;
    for (uint32_t part = 0; sent < n; part++) {
        uint8_t segment[20];
        size_t offset = varint(segment, part);
        if (!part) {
            offset += varint(segment + offset, (uint32_t)n);
            segment[offset++] = 0x40; /* version 4 << 4 | seq 0 */
        }
        size_t count = n - sent;
        if (count > sizeof(segment) - offset) count = sizeof(segment) - offset;
        memcpy(segment + offset, packet + sent, count);
        if (tuya_ble_prov_on_data(state, segment, (uint16_t)(offset + count)) != 0)
            FAIL("segment %u rejected (cmd=0x%04X)", part, command);
        sent += count;
    }
    return 0;
}

static int response(demo_peer_t *peer, unsigned index, const uint8_t key[16],
                    uint8_t mode, uint16_t command, uint32_t ack, uint8_t *data, size_t *len)
{
    uint8_t frame[1024];
    if (index >= peer->complete || peer->lengths[index] < 33) FAIL("no response %u", index);
    const uint8_t *packet = peer->packets[index];
    size_t n = peer->lengths[index] - 17;
    if (packet[0] != mode || n % 16) FAIL("response %u not mode %u", index, mode);
    if (crypt(0, key, packet + 1, packet + 17, n, frame)) FAIL("decrypt failed");
    if (get32(frame + 4) != ack || ((unsigned)frame[8] << 8 | frame[9]) != command)
        FAIL("response %u header mismatch", index);
    size_t size = (size_t)frame[10] << 8 | frame[11];
    if (checksum(frame, size + 12) != ((unsigned)frame[size + 12] << 8 | frame[size + 13]))
        FAIL("response %u CRC mismatch", index);
    if (data) memcpy(data, frame + 12, size);
    if (len) *len = size;
    return 0;
}

static void clear_packets(demo_peer_t *peer)
{
    peer->complete = 0;
    peer->used = 0;
}

/* -- The BLE leg ------------------------------------------------------------ */

static const uint8_t dev_info_req[] = {0, 244}; /* PacketMaxSize we offer. */

/* KEY_11 = MD5(auth_key || BLE ID || phone IV). */
static int key11_of(const tuya_ble_prov_state_t *state, uint8_t key[16])
{
    uint8_t material[64];
    memcpy(material, state->cfg.auth_key, 32);
    memcpy(material + 32, state->ble_id, 16);
    memcpy(material + 48, phone_iv, 16);
    return mbedtls_md5(material, sizeof(material), key);
}

static int pair_and_bind(tuya_ble_prov_state_t *state, demo_peer_t *peer,
                         const char *dev_id, const char *local_key, const char *secret_key)
{
    uint8_t first[16], key12[16], data[512], material[22];
    size_t len;
    if (key11_of(state, first) != 0) FAIL("key11 derivation failed");
    if (receive(state, 11, first, 0, 1, dev_info_req, sizeof(dev_info_req)) != 0)
        FAIL("device-info request rejected");
    if (response(peer, 0, first, 11, 0, 1, data, &len) != 0) FAIL("no device-info response");
    if (len < 54 || ((unsigned)data[52] << 8 | data[53]) != TUYA_BLE_COMM_ABILITY_BLE)
        FAIL("device-info did not advertise BLE-only capability");
    printf("[app] device-info: protocol %u.%u, bound=%u\n", data[2], data[3], data[5]);
    memcpy(material, first, 16);
    memcpy(material + 16, data + 6, 6); /* pair_rand */
    if (mbedtls_md5(material, sizeof(material), key12) != 0) FAIL("key12 derivation failed");

    /* v4.8 Pairing with no beacon key, AppFlag or mesh fields. */
    uint8_t binding[83] = {0};
    size_t dev_id_len = strlen(dev_id);
    if (!dev_id_len || dev_id_len > 22 || strlen(local_key) != 16 || strlen(secret_key) != 16)
        FAIL("invalid Activation credentials for extended Pairing");
    memcpy(binding, state->ble_id, 16);
    memcpy(binding + 16, local_key, 6); /* Legacy login key. */
    memcpy(binding + 22, dev_id, dev_id_len);
    memcpy(binding + 46, local_key, 16);
    memcpy(binding + 62, secret_key, 16);
    uint8_t proof_input[64], proof[16];
    memcpy(proof_input, binding + 46, 32);
    memcpy(proof_input + 32, state->cfg.auth_key, 32);
    if (mbedtls_md5(proof_input, sizeof(proof_input), proof) != 0) FAIL("Pairing proof failed");
    memcpy(binding + 78, proof, 4);

    if (receive(state, 12, key12, 1, 2, binding, sizeof(binding)) != 0)
        FAIL("extended Pairing request rejected");
    if (response(peer, 1, key12, 12, 1, 2, data, &len) != 0 || len != 1 || data[0] != 0)
        FAIL("pair failed (result=%u)", len == 1 ? data[0] : 255u);
    if (peer->complete != 2) FAIL("BLE-only pairing sent an extra packet");
    if (peer->activations != 1 || state->cfg.local_key != state->bound_local_key)
        FAIL("device did not install the Pairing credentials");
    STEP("extended Pairing installed the bound form (KEY_12 ACK)");
    clear_packets(peer);
    return 0;
}

static int bound_control_round(tuya_ble_prov_state_t *state, demo_peer_t *peer,
                               const char *local_key, const char *secret_key)
{
    uint8_t key14[16], key15[16], data[512], material[38];
    size_t len;
    memcpy(material, local_key, 16);
    memcpy(material + 16, secret_key, 16);
    /* Bound device-info: KEY_14 = MD5(localKey || secKey). */
    if (mbedtls_md5(material, 32, key14) != 0) FAIL("key14 derivation failed");
    if (receive(state, 14, key14, 0, 1, dev_info_req, sizeof(dev_info_req)) != 0)
        FAIL("bound device-info rejected");
    ble_only_reports_poll(&peer->reports, peer->local_client, state);
    if (response(peer, 0, key14, 14, 0, 1, data, &len) != 0) FAIL("no bound device-info response");
    /* KEY_15 = MD5(localKey || secKey || pair_rand). */
    memcpy(material + 32, data + 6, 6);
    if (mbedtls_md5(material, sizeof(material), key15) != 0) FAIL("key15 derivation failed");
    if (receive(state, 15, key15, 1, 2, state->ble_id, 16) != 0) FAIL("bound pair rejected");
    ble_only_reports_poll(&peer->reports, peer->local_client, state);
    if (response(peer, 1, key15, 15, 1, 2, data, &len) != 0 || len != 1 || data[0] != 2)
        FAIL("bound pair failed (result=%u)", len == 1 ? data[0] : 255u);
    STEP("bound pairing complete (result=2, KEY_15 session)");
    clear_packets(peer);
    /* Write the product's boolean switch using a 5-byte prefix and DP TLV. */
    const uint8_t tlv[] = {BLE_ONLY_SWITCH_DPID, TUYA_BLE_DP_TYPE_BOOL, 0, 1, 1};
    uint8_t command[16];
    memcpy(command, (uint8_t[]){0, 0x12, 0x34, 0x56, 0x78}, 5);
    memcpy(command + 5, tlv, sizeof(tlv));
    if (receive(state, 15, key15, 0x27, 3, command, sizeof(tlv) + 5) != 0)
        FAIL("DP write rejected");
    ble_only_reports_poll(&peer->reports, peer->local_client, state);
    if (response(peer, 0, key15, 15, 0x27, 3, data, &len) != 0 || len != 6 || data[5] != 0)
        FAIL("DP write ACK missing");
    iot_dp_value_t value;
    if (iot_dp_get(peer->local_client, BLE_ONLY_SWITCH_DPID, &value) != OPRT_OK ||
        value.type != IOT_DP_TYPE_BOOL || !value.value.boolean)
        FAIL("DP write did not reach the shared schema registry");
    STEP("DP write dp%d=true committed and ACKed (0x0027, KEY_15)", BLE_ONLY_SWITCH_DPID);
    if (response(peer, 1, key15, 15, 0x8006, 0, data, &len) != 0 || len != sizeof(tlv) + 7 ||
        data[5] != 0 || data[6] != TUYA_BLE_DP_REPORT_PANEL_ONLY || memcmp(data + 7, tlv, sizeof(tlv)))
        FAIL("DP write panel report mismatch");
    STEP("DP write panel report verified (0x8006)");

    clear_packets(peer);
    const uint8_t query[] = {BLE_ONLY_SWITCH_DPID};
    if (receive(state, 15, key15, 0x0003, 4, query, sizeof(query)) != 0)
        FAIL("DP query rejected");
    ble_only_reports_poll(&peer->reports, peer->local_client, state);
    if (response(peer, 0, key15, 15, 0x0003, 4, data, &len) != 0 || len != 1 || data[0] != 0 ||
        response(peer, 1, key15, 15, 0x8006, 0, data, &len) != 0 || len != sizeof(tlv) + 7 ||
        data[5] != 1 || data[6] != TUYA_BLE_DP_REPORT_PANEL_ONLY || memcmp(data + 7, tlv, sizeof(tlv)))
        FAIL("DP query ACK or panel report mismatch");
    STEP("DP query ACK and panel response verified (0x0003, 0x8006)");

    /* Each batch tries to change DP 7 plus an invalid second DP. */
    static const struct {
        uint8_t tlv[8];
        size_t length;
    } rejected[] = {
        {{1, TUYA_BLE_DP_TYPE_ENUM, 0, 1, 3}, 5},             /* Enum outside range. */
        {{2, TUYA_BLE_DP_TYPE_VALUE, 0, 4, 0, 0, 0, 50}, 8}, /* Read-only battery. */
        {{1, TUYA_BLE_DP_TYPE_VALUE, 0, 4, 0, 0, 0, 1}, 8},  /* Wrong wire type. */
    };
    uint8_t batch[sizeof(tlv) + 5 + sizeof(rejected[0].tlv)];
    memcpy(batch, command, 5 + sizeof(tlv));
    batch[9] = 0;
    for (size_t i = 0; i < sizeof(rejected) / sizeof(rejected[0]); i++) {
        uint32_t sn = 5 + (uint32_t)i;
        clear_packets(peer);
        memcpy(batch + 5 + sizeof(tlv), rejected[i].tlv, rejected[i].length);
        if (receive(state, 15, key15, 0x27, sn, batch, 5 + sizeof(tlv) + rejected[i].length) != 0)
            FAIL("invalid DP batch %zu did not reach the application", i);
        ble_only_reports_poll(&peer->reports, peer->local_client, state);
        if (peer->complete != 1 || response(peer, 0, key15, 15, 0x27, sn, data, &len) != 0 ||
            len != 6 || data[5] != 1 ||
            iot_dp_get(peer->local_client, BLE_ONLY_SWITCH_DPID, &value) != OPRT_OK || !value.value.boolean)
            FAIL("invalid DP batch %zu was not rejected atomically", i);
    }
    STEP("DP batches with bad range, read-only writes or wrong wire type were rejected");
    return 0;
}

/* -- Entry point ------------------------------------------------------------ */

int demo_ble_only_run(const char *token,
                      const char *uuid, const char *authkey,
                      const char *product_key)
{
    char devid[64] = "dev1234567890abcdefq";
    char local_key[17] = "local_key_123456";
    char secret_key[17] = "secret_key_12345";

    if (iot_init_default() != OPRT_OK) FAIL("iot_init_default failed");

    if (token) {
        STEP("cloud leg: activating on the cloud (App-assisted, uuid=%s)", uuid);
        iot_on_boarding_config_t cfg = {
            .timeout_ms = 10000, .env = PROD, .mqtt_disable_tls = false,
        };
        snprintf(cfg.uuid, sizeof(cfg.uuid), "%s", uuid);
        snprintf(cfg.authkey, sizeof(cfg.authkey), "%s", authkey);
        snprintf(cfg.product_key, sizeof(cfg.product_key), "%s", product_key);
        iot_client_t *client = iot_client_init_on_boarding_with_token(&cfg, token);
        if (!client) FAIL("cloud activation failed (token=%s)", token);
        snprintf(devid, sizeof(devid), "%s", client->devid);
        snprintf(local_key, sizeof(local_key), "%s", client->local_key);
        snprintf(secret_key, sizeof(secret_key), "%s", client->secret_key);
        STEP("cloud leg: devid=%s", devid);
        iot_client_deinit(client); /* The device never held this client. */
    } else {
        STEP("offline dry run: synthetic Activation credentials (pass a token for the cloud leg)");
    }

    tuya_ble_prov_state_t state;
    demo_peer_t peer;
    memset(&peer, 0, sizeof(peer));
    tuya_ble_prov_cfg_ext_t cfg = {
        .device_name = "ble-only-demo",
        .product_key = product_key,
        .uuid = uuid,
        .auth_key = authkey,
        .comm_ability = TUYA_BLE_COMM_ABILITY_BLE,
        .schema = BLE_ONLY_PRODUCT_SCHEMA,
        .send_fn = capture,
        .send_ctx = &peer,
        .random_fn = random_bytes,
        .random_ctx = &peer,
        .activation_info = activation_capture,
        .activation_ctx = &peer,
        .dp_write = write_dps,
        .dp_query = query_dps,
        .dp_ctx = &peer,
    };
    if (tuya_ble_prov_init(&state, &cfg) != 0) FAIL("device init failed");
    STEP("device advertising: adv=%u bytes, rsp=%u bytes", state.adv_len, state.rsp_len);

    int rc = pair_and_bind(&state, &peer, devid, local_key, secret_key);
    if (rc == 0) {
        tuya_ble_prov_close(&state);
        rc = bound_control_round(&state, &peer, local_key, secret_key);
    }
    iot_client_deinit(peer.local_client);
    if (rc != 0) return rc;

    STEP("BLE-only Activation complete: Bound control works with no WiFi radio");
    return 0;
}
