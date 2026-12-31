#ifndef TUYA_BLE_PROV_H
#define TUYA_BLE_PROV_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Protocol geometry and port-API sizing, not build knobs -- tuya-ble's only
 * compile-time knob today is the per-module log ceiling
 * AGENTIC_KIT_TUYA_BLE_LOG_LEVEL (include/tuya_ble_config_defaults.h). The
 * lengths and encryption-mode bytes below are
 * fixed by the Tuya BLE pairing / big-data protocol. TUYA_BLE_RX_BUF_SIZE /
 * TUYA_BLE_TX_BUF_SIZE / TUYA_BLE_TX_QUEUE_DEPTH additionally size the public
 * tuya_ble_prov_state_t that ports embed and size their own buffers against,
 * making them part of the port API surface: changing one changes a struct
 * layout ports must recompile and re-size against, not something a build-time
 * override can do. Further knobs land beside it in that file, named
 * AGENTIC_KIT_TUYA_BLE_*, anchored to
 * the common/log.h override pickup like every other defaults file. */
#define TUYA_BLE_SSID_MAX_LEN       64
#define TUYA_BLE_PASSWORD_MAX_LEN   64
#define TUYA_BLE_TOKEN_MAX_LEN      16
#define TUYA_BLE_NAME_MAX_LEN       5
#define TUYA_BLE_ADV_DATA_LEN       31
#define TUYA_BLE_RSP_DATA_LEN       31
#define TUYA_BLE_ID_LEN             16
#define TUYA_BLE_PAIR_RAND_LEN      6
#define TUYA_BLE_RX_BUF_SIZE        512
#define TUYA_BLE_TX_BUF_SIZE        1024
#define TUYA_BLE_PASSTHROUGH_MAX_LEN 258

/* send_fn copies bytes before returning: 0 accepted, 1 busy (retry unchanged),
 * any other result is a permanent failure. Call all APIs on one BLE owner context;
 * callbacks must not reenter the state. No SDK worker or sleeps are used. */
#define TUYA_BLE_SEND_BUSY 1
#define TUYA_BLE_TX_QUEUE_DEPTH 4

/* Encryption-mode byte of a Packet (big-data uplinks name the mode for
 * tuya_ble_prov_send_frame). */
#define TUYA_BLE_ENCRYPTION_MODE_NONE   0x00
#define TUYA_BLE_ENCRYPTION_MODE_KEY_11 0x0B
#define TUYA_BLE_ENCRYPTION_MODE_KEY_12 0x0C
#define TUYA_BLE_ENCRYPTION_MODE_KEY_14 0x0E
#define TUYA_BLE_ENCRYPTION_MODE_KEY_15 0x0F

/* Radio capability advertised in the scan response and device-info response.
 * Advertise only bands the port can actually scan and join: claiming 5 GHz on
 * a 2.4-GHz-only radio makes the app offer networks the device cannot use.
 * TUYA_BLE_COMM_ABILITY_BLE alone (no band bits) makes the app classify the
 * device as single-mode BLE (ThingSmartBLETypeBLESecurity): pairing binds over
 * BLE and the app never sends WiFi credentials. */
#define TUYA_BLE_COMM_ABILITY_BLE     0x0001
#define TUYA_BLE_COMM_ABILITY_2_4_GHZ 0x0004
#define TUYA_BLE_COMM_ABILITY_5_GHZ   0x0008

/* Device-capability bits carried in the 0x0000 response (3-byte big-endian
 * field, App-side ThingSmartBLECapability numbering). Advertise a bit only
 * when the port implements the behaviour: TUYA_BLE_DEV_CAP_TRANSPORT_DP
 * (bit 19) makes the App claim the transparent DP channel via AppFlag bit 0
 * of the pair request and route DP through 0x801E/0x801F instead of
 * 0x0003/0x0027; TUYA_BLE_DEV_CAP_BLE_MESH_CTRL (bit 21) makes it append
 * node_id and ble_net_key to the pair request. Bit 8 is the legacy default
 * that a zero dev_capability falls back to. */
#define TUYA_BLE_DEV_CAP_TRANSPORT_DP  (1UL << 19)
#define TUYA_BLE_DEV_CAP_BLE_MESH_CTRL (1UL << 21)
#define TUYA_BLE_DEV_CAP_LEGACY        (1UL << 8)

/* Optional checked CSPRNG: return the number of bytes filled, or negative on failure. */
typedef int (*tuya_ble_random_t)(uint8_t *buf, size_t len, void *ctx);

typedef int (*tuya_ble_hal_send_t)(const uint8_t *buf, uint16_t len, void *ctx);

/* WiFi-list scan request hook (big-data channel 0x801E sub 0x0003; see
 * tuya_ble_bigdata.h). Called on the BLE owner context when the app queries
 * the surrounding WiFi list. Must not block and must not call back into the
 * state: copy cnt/ccode/token, start the port's scan asynchronously, and
 * deliver the result later from the BLE owner context via
 * tuya_ble_bigdata_wifi_list_complete(). Return 0 only if the scan started;
 * any other value makes the SDK answer the app with an empty list. */
typedef int (*tuya_ble_wifi_scan_request_fn)(uint16_t cnt, const char *ccode,
                                             uint32_t token, void *ctx);

void tuya_ble_hal_random(uint8_t *buf, size_t len);

#ifndef TUYA_BLE_HAL_LOGD
#define TUYA_BLE_HAL_LOGD(fmt, ...) ((void)0)
#endif

#ifndef TUYA_BLE_HAL_LOGI
#define TUYA_BLE_HAL_LOGI(fmt, ...) ((void)0)
#endif

#ifndef TUYA_BLE_HAL_LOGW
#define TUYA_BLE_HAL_LOGW(fmt, ...) ((void)0)
#endif

#ifndef TUYA_BLE_HAL_LOGE
#define TUYA_BLE_HAL_LOGE(fmt, ...) ((void)0)
#endif

#ifndef TUYA_BLE_HAL_HEXDUMP
#define TUYA_BLE_HAL_HEXDUMP(buf, len) ((void)0)
#endif

typedef struct {
    char ssid[TUYA_BLE_SSID_MAX_LEN + 1];
    char password[TUYA_BLE_PASSWORD_MAX_LEN + 1];
    char token[TUYA_BLE_TOKEN_MAX_LEN + 1];
} tuya_ble_wifi_creds_t;

typedef void (*tuya_ble_prov_cb_t)(const tuya_ble_wifi_creds_t *creds);

/* Hey Tuya voice-mode opcodes for cmd 0x0094 (App source names them
 * ThingSmartAssistantVoiceOpcode; values verified against TuyaSmartBLEKit,
 * HEARTBEAT against the protocol doc's 0x0094 opcode table). */
#define TUYA_BLE_VOICE_OP_REQUEST_START 0x01 /* device -> App */
#define TUYA_BLE_VOICE_OP_REQUEST_STOP  0x02 /* device -> App */
#define TUYA_BLE_VOICE_OP_START_RECORD  0x03 /* App -> device */
#define TUYA_BLE_VOICE_OP_STOP_RECORD   0x04 /* App -> device */
#define TUYA_BLE_VOICE_OP_HEARTBEAT     0x05 /* App -> device */
#define TUYA_BLE_VOICE_OP_ERROR_NOTIFY  0xE0 /* App -> device */
#define TUYA_BLE_VOICE_TYPE_CONTROL   0x00
#define TUYA_BLE_VOICE_TYPE_ERROR     0x01

#define TUYA_BLE_BT_NAME_MAX_LEN 32

/* Classic Bluetooth state for the 0x0060 response, supplied by the port. */
typedef struct {
    uint8_t mac[6];
    bool ctkd;
    bool paired;
    uint8_t connection_state; /* 0 disconnected, 1 connecting, 2 connected */
    uint8_t name_len;
    char name[TUYA_BLE_BT_NAME_MAX_LEN]; /* UTF-8 bytes, no terminator required */
} tuya_ble_bt_info_t;

/* App audio format codes (ThingAudioAudioFormat). Downlink 0x0093 also uses
 * format 0 for packed 16 kHz mono CBR Opus frames. These are different from
 * the record_control DP's 0-based Opus profile codes. */
#define TUYA_BLE_VOICE_FORMAT_OPUS_DEFAULT 0
#define TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS  1
#define TUYA_BLE_VOICE_FORMAT_OPUS_16KBPS  2
#define TUYA_BLE_VOICE_FORMAT_OPUS TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS

/* Activation credentials and synthesized JSON from an extended single-mode
 * Pairing request (0x0001). All pointers are borrowed during the callback. */
typedef struct {
    const char *dev_id;     /* "devID", borrowed */
    const char *local_key;  /* "localKey", borrowed; 16 characters */
    const char *secret_key; /* "secKey", borrowed; 16 characters */
    const char *json;       /* synthesized Pairing JSON, borrowed */
} tuya_ble_activation_info_t;

typedef struct {
    const char *device_name;
    const char *product_key;
    const char *uuid;
    const char *auth_key;
    tuya_ble_prov_cb_t cb;
} tuya_ble_prov_cfg_t;

typedef struct {
    const char *device_name;
    const char *product_key;
    const char *uuid;
    const char *auth_key;
    tuya_ble_prov_cb_t cb;
    tuya_ble_hal_send_t send_fn;
    void *send_ctx;
    /* Optional checked entropy source. NULL retains the legacy full-fill HAL contract. */
    tuya_ble_random_t random_fn;
    void *random_ctx;
    /* Zero selects the safe 2.4-GHz default. The capability is descriptive;
     * it does not enable the psk3 device-info tail. */
    uint16_t comm_ability;
    /* Optional asynchronous nearby-WiFi scan provider. Supplying it advertises
     * WiFi-list support to the Tuya App (scan-response bit 5 plus device-info
     * CombosFlag bit 0), which makes the App issue 0x801E/subcommand 0x0003. */
    tuya_ble_wifi_scan_request_fn wifi_scan_request;
    void *wifi_scan_ctx;
    /* Device-capability bits for the 0x0000 response's 3-byte field
     * (TUYA_BLE_DEV_CAP_*). Zero keeps the legacy fixed byte (bit 8), which
     * is what a plain 4.4-era product advertised. Set explicit bits only for
     * behaviour the port really implements: bit 19 makes the App negotiate
     * the transparent DP channel (AppFlag bit 0 in the pair request), bit 21
     * makes it append node_id / ble_net_key there. */
    uint32_t dev_capability;
    /* Optional activated-device control. Supply BOTH borrowed, NUL-terminated
     * 16-byte credentials to advertise a bound device and use KEY_14/KEY_15.
     * NULL for both preserves provisioning. Stop the port before reinitializing
     * with changed Activation credentials; do not mutate borrowed strings live. */
    const char *local_key;
    const char *secret_key;
    /* Optional DP callbacks. Called on the BLE owner context with a validated,
     * borrowed TLV batch (tuya_ble_dp.h) or queried DPID list (empty means all).
     * Return 0 after copying/accepting work, otherwise the phone receives a
     * failure ACK. Callbacks must not reenter this state or call MQTT. Queue
     * work to the IoT owner and explicitly queue any reports back to the BLE
     * owner. Leaving either callback NULL keeps binding, reconnects and data
     * passthrough available; an incoming DP write or query then receives a
     * failure ACK. */
    int (*dp_write)(const uint8_t *tlv, size_t len, void *ctx);
    int (*dp_query)(const uint8_t *ids, size_t count, void *ctx);
    void *dp_ctx;
    /* Optional single-mode (BLE-only) binding persistence callback. Extended
     * v4.4 pair requests (0x0001, 82 bytes without a beacon key or 98 with one)
     * carry the virtual device ID and credential pair. The SDK verifies the
     * first four bytes of MD5(login_key || secret_key || auth_key), then calls
     * this hook on the BLE owner with parsed fields and synthesized JSON.
     * Copy any data needed after the callback. Return 0 to install the
     * credentials after the KEY_12 Pairing ACK is queued. Any other return
     * value produces a failure ACK and leaves the device unbound. */
    int (*activation_info)(const tuya_ble_activation_info_t *info, void *ctx);
    void *activation_ctx;
    /* Hey Tuya voice-mode control (cmd 0x0094, PV >= 4.8). The 3-byte payload
     * [Version][Type][Opcode] flows both directions in the established
     * session: the device requests a voice turn with
     * tuya_ble_send_voice_control() (REQUEST_START / REQUEST_STOP), and the
     * App answers with START_RECORD / STOP_RECORD, notifies failures with
     * Type=1 with error reasons 0..6 (legacy Type=0/ERROR_NOTIFY is also
     * accepted) and keeps the session warm with HEARTBEAT. Check type before
     * interpreting opcode. Called on the
     * BLE owner context for App-to-device opcodes; a device-originated
     * opcode arriving inbound is logged and
     * ignored. NULL keeps 0x0094 unanswered (dropped without an ACK, like
     * other unhooked optional commands). */
    void (*voice_control)(uint8_t opcode, uint8_t version, uint8_t type, void *ctx);
    void *voice_ctx;
    /* Optional AI voice downlink frame callback (cmd 0x0093).
     * Payload format mirrors 0x0091: [Version=0][Sn:2 BE][Type][Flag][Len:2 BE][audio].
     * Requires the authenticated bound KEY_15 session. @p audio is borrowed
     * only during this call; copy any retained bytes and do not block, reenter
     * this state or call MQTT. Return 0 when accepted, nonzero to reject.
     * When the sender clears Type bit 7 (response requested), the SDK sends
     * the 6-byte status reply [Version=0][Sn:2 BE][Type][Flag][Status] with
     * Status=0 on acceptance or 1 on rejection or missing callback; when Type
     * bit 7 is set, no per-frame reply is sent. */
    int (*voice_data)(uint16_t sn, uint8_t format, const uint8_t *audio,
                      uint16_t len, void *ctx);
    void *voice_data_ctx;
    /* Supplying this callback enables App Unbind (0x0005) and Device reset
     * (0x0006) requests for a bound device. The callback runs on the BLE owner
     * after the ACK has drained and the unbound advertisement is restored.
     * Clear persisted Activation credentials before reinitializing the port. */
    void (*unbound)(void *ctx);
    void *unbound_ctx;
    /* Optional Tuya data passthrough (cmd 0x001D). Receives 1..258 opaque
     * bytes after cryptographic Pairing in either session form. The buffer
     * is borrowed only during this call and is not NUL-terminated. Copy any
     * retained data. Called on the BLE owner context; must not block,
     * reenter this state or call MQTT. The SDK sends no automatic response;
     * queue application replies back to the BLE owner for explicit sending.
     * NULL drops incoming passthrough data. */
    void (*passthrough)(const uint8_t *data, size_t len, void *ctx);
    void *passthrough_ctx;
    /* Optional general data passthrough (cmd 0x0023, FRM_DATA_PASSTHROUGH_REQ).
     * Receives 1..TUYA_BLE_PASSTHROUGH_MAX_LEN opaque bytes after cryptographic
     * Pairing in either session form (KEY_12 unbound, KEY_15 bound). The buffer
     * is borrowed only during this call and is not NUL-terminated. Copy any
     * retained data. Called on the BLE owner context; must not block, reenter
     * this state or call MQTT. The SDK sends no automatic response; queue
     * application replies back to the BLE owner and call
     * tuya_ble_send_general_passthrough(). NULL drops incoming 0x0023 data. */
    void (*general_passthrough)(const uint8_t *data, size_t len, void *ctx);
    void *general_passthrough_ctx;
    /* Fill real Classic Bluetooth information on the BLE owner context and
     * return 0 on success. NULL or a nonzero return sends a failure status. */
    int (*bt_info)(tuya_ble_bt_info_t *info, void *ctx);
    void *bt_info_ctx;
    /* Optional durable preparation for App unbind/reset. Called with
     * unbound_ctx before the ACK, while the old session keys are valid.
     * Return 0 once recovery will finish removing the binding across a
     * restart. Any other return yields a failure ACK and keeps the session.
     * Once prepared, unbound runs after TX drains or the link is lost. */
    int (*prepare_unbind)(void *ctx);
} tuya_ble_prov_cfg_ext_t;

typedef struct {
    tuya_ble_prov_cfg_ext_t cfg;
    tuya_ble_wifi_creds_t creds;

    /* Activation credentials installed in-session: the module copies them here and points
     * cfg.local_key/secret_key at them, so they survive close()'s re-init.
     * Config-injected credentials never use them. */
    char bound_local_key[17];
    char bound_secret_key[17];

    /* NUL-terminated copy of the product identifier. Unbound advertising
     * uses its actual length. close() carries the copy across re-init. */
    char product_key_pad[17];

    uint8_t ble_id[TUYA_BLE_ID_LEN + 1];
    bool is_id_comp;
    uint8_t adv_data[TUYA_BLE_ADV_DATA_LEN];
    uint8_t adv_len;
    uint8_t rsp_data[TUYA_BLE_RSP_DATA_LEN];
    uint8_t rsp_len;

    uint32_t sn;
    uint32_t last_rx_sn;
    uint8_t pair_rand[TUYA_BLE_PAIR_RAND_LEN];
    uint8_t server_rand[16];
    uint8_t key_11[16];
    bool paired;
    bool handshake_ready;
    /* The device-info handshake completed in the BOUND form: only then may
     * KEY_15 Frames flow and DP callbacks fire. An in-session
     * tuya_ble_prov_bind() clears it until the app re-handshakes. */
    bool handshake_bound;
    bool authenticated;
    bool credentials_pending;
    uint32_t connection_generation;
    uint16_t gatt_payload;
    uint32_t rx_next_subpkg;
    uint64_t now_ms;
    uint64_t rx_started_ms;
    uint64_t tx_started_ms;
    uint8_t tx_queue[TUYA_BLE_TX_QUEUE_DEPTH][TUYA_BLE_TX_BUF_SIZE];
    uint16_t tx_queue_len[TUYA_BLE_TX_QUEUE_DEPTH];
    uint8_t tx_head;
    uint8_t tx_count;
    uint16_t tx_offset;
    uint32_t tx_subpkg;

    uint8_t trsmitr_seq;
    uint16_t peer_pkt_len;
    /* The pairing App claimed the transparent DP channel (v4.8 pair-request
     * AppFlag bit 0). Descriptive until the port routes DP accordingly; the
     * original channel (0x0003/0x0027) keeps working either way. Reset on
     * unbind and close/re-init with the rest of the session state. */
    bool app_dp_transport;
    uint8_t rx_buf[TUYA_BLE_RX_BUF_SIZE];
    uint16_t rx_len;
    uint32_t rx_total_len;
    uint8_t tx_frame[TUYA_BLE_TX_BUF_SIZE];
    uint8_t tx_enc_pkt[TUYA_BLE_TX_BUF_SIZE];
    uint8_t tx_trsmitr_buf[TUYA_BLE_TX_BUF_SIZE];
    uint8_t rx_frame[TUYA_BLE_TX_BUF_SIZE];
    uint32_t wifi_scan_token;
    uint16_t wifi_scan_count;
    bool wifi_scan_pending;
    uint32_t dp_report_sn;
    bool unbind_pending;
} tuya_ble_prov_state_t;

/* product_key (8..16 bytes, NUL-terminated) is copied and advertised at its
 * actual length in the unbound form. Other config strings are borrowed
 * and must outlive the state, including auth_key (32 bytes) and
 * uuid (16 bytes or 20 alphanumeric bytes).
 * Initialize the process PAL/cJSON hooks via iot_init() before delivering JSON.
 * State layout is not ABI-stable: recompile callers after upgrading this header. */
int tuya_ble_prov_init(tuya_ble_prov_state_t *state, const tuya_ble_prov_cfg_ext_t *cfg);
/* Legacy transport-only reset preserves paired; use close for GATT disconnect. */
void tuya_ble_prov_close(tuya_ble_prov_state_t *state);
/* Effective notification value budget, ATT MTU minus 3; default 20 bytes. */
int tuya_ble_prov_set_gatt_payload(tuya_ble_prov_state_t *state, uint16_t bytes);
int tuya_ble_prov_tx_ready(tuya_ble_prov_state_t *state);
/* Monotonic milliseconds; expires incomplete transport transfers after 10 s. */
int tuya_ble_prov_tick(tuya_ble_prov_state_t *state, uint64_t now_ms);
void tuya_ble_prov_reset_conn(tuya_ble_prov_state_t *state);
int tuya_ble_prov_on_data(tuya_ble_prov_state_t *state, const uint8_t *raw, uint16_t len);
void tuya_ble_prov_get_adv_data(const tuya_ble_prov_state_t *state,
                                 const uint8_t **adv_data, uint8_t *adv_len,
                                 const uint8_t **rsp_data, uint8_t *rsp_len);
void tuya_ble_prov_get_read_payload(const tuya_ble_prov_state_t *state,
                                     const uint8_t **adv_data, uint8_t *adv_len,
                                     const uint8_t **rsp_data, uint8_t *rsp_len);
/* Compatibility status setter; true never grants cryptographic authorization. */
void tuya_ble_prov_set_paired(tuya_ble_prov_state_t *state, bool paired);

/* True when the state is bound, cryptographically authenticated and paired
 * on the current bound-form handshake (KEY_15), and not pending unbind. */
bool tuya_ble_prov_is_bound_session_ready(const tuya_ble_prov_state_t *state);

/* Single-mode binding: copy the NUL-terminated 16-byte Activation
 * credentials into the state and switch it to the bound form in-session --
 * the advertisement becomes the bound form and only KEY_14/KEY_15 Frames
 * are admitted from now on. The copy is internal, so the arguments may be
 * transient slices; persisting them is the app's job, because a fresh
 * tuya_ble_prov_init() from your config knows nothing of them. The unbound
 * session's key material stays valid for its own ACK, but nothing
 * bound-form may flow until the app reconnects and re-handshakes (bound
 * device-info plus pair). Returns 0 after the switch, -1 for invalid
 * credentials or an already-bound state. */
int tuya_ble_prov_bind(tuya_ble_prov_state_t *state,
                       const char *local_key, const char *secret_key);

/* Drop the in-session Activation credentials and return to the unbound form
 * (unbound advertisement, KEY_11/KEY_12). Fires the unbound callback after
 * the advertisement is rebuilt. Send any protocol ACK before calling this:
 * the session mode changes underneath. Returns 0 after the switch, -1 for a
 * NULL state. */
int tuya_ble_prov_unbind(tuya_ble_prov_state_t *state);

/* Shared encrypted Frame sender for sibling BLE protocol modules. */
int tuya_ble_prov_send_frame(tuya_ble_prov_state_t *state, uint16_t cmd,
                             const uint8_t *data, uint16_t data_len,
                             uint8_t encrypt_mode);

/* Send 1..TUYA_BLE_PASSTHROUGH_MAX_LEN opaque bytes on cmd 0x001D.
 * Requires cryptographic Pairing in the current form: KEY_12 while unbound,
 * KEY_15 after a bound-form handshake. Call on the BLE owner context.
 * The SDK copies the payload into its bounded TX queue before returning;
 * the caller may reuse the buffer. Frame ACK_SN is zero. Returns 0 queued,
 * TUYA_BLE_SEND_BUSY when the queue is full (retry unchanged), or negative
 * for invalid input, an unauthorized session or a send failure. Queued does
 * not mean delivered. A receive callback is not required for sending. */
int tuya_ble_send_passthrough(tuya_ble_prov_state_t *state,
                              const uint8_t *data, uint16_t len);

/* Send 1..TUYA_BLE_PASSTHROUGH_MAX_LEN opaque bytes on cmd 0x0023
 * (general data passthrough, FRM_DATA_PASSTHROUGH_REQ). Same session,
 * ownership, queueing, ACK_SN=0, and backpressure contract as
 * tuya_ble_send_passthrough(). A receive callback is not required for sending. */
int tuya_ble_send_general_passthrough(tuya_ble_prov_state_t *state,
                                      const uint8_t *data, uint16_t len);

/* Send a Hey Tuya voice-mode request (cmd 0x0094) from the device to the
 * App — REQUEST_START to ask for a recording turn, REQUEST_STOP to end one.
 * The App answers with a fresh 0x0094 frame (START_RECORD / STOP_RECORD),
 * which arrives on the voice_control callback; there is no same-frame ACK.
 * Version/Type stay at their protocol defaults (0). Call on the BLE owner
 * context; requires a cryptographically paired session in either form (KEY_12
 * or KEY_15). Returns 0 once the frame is queued, TUYA_BLE_SEND_BUSY when the
 * bounded TX queue is full (retry unchanged), negative on failure. */
int tuya_ble_send_voice_control(tuya_ble_prov_state_t *state, uint8_t opcode);

/* Send one AI voice data frame (cmd 0x0091) after the App's START_RECORD:
 * [Version=0][Sn:2 BE][Type][Flag][Length:2 BE][audio]. @p sn is the
 * caller-owned sequence; @p format is a TUYA_BLE_VOICE_FORMAT_* code carried
 * in Flag bits 3-0; need_response=false sets Type bit7 so the App skips the
 * per-frame status reply. Requires the bound KEY_15 session; rides the same
 * bounded TX queue and backpressure as reports. The frame has ACK_SN=0:
 * audio is an independent uplink, not a reply to the most recent command.
 * Returns 0 queued,
 * TUYA_BLE_SEND_BUSY when the queue is full (retry unchanged), negative on
 * invalid input or no bound session. */
int tuya_ble_send_voice_frame(tuya_ble_prov_state_t *state, uint16_t sn,
                              uint8_t format, const uint8_t *audio,
                              uint16_t len, bool need_response);

/* For live audio that the application may cancel on stop. Same arguments as
 * tuya_ble_send_voice_frame(). Returns TUYA_BLE_SEND_BUSY without retaining
 * the frame if another Packet is pending or the first notification is busy.
 * Retry the same audio SN only while recording. Once the port accepts the
 * first fragment, the SDK owns the Packet and finishes any remaining fragments. */
int tuya_ble_try_send_voice_frame(tuya_ble_prov_state_t *state, uint16_t sn,
                                  uint8_t format, const uint8_t *audio,
                                  uint16_t len, bool need_response);

#ifdef __cplusplus
}
#endif

#endif /* TUYA_BLE_PROV_H */
