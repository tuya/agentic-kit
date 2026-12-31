#ifndef TUYA_BLE_INTERNAL_H
#define TUYA_BLE_INTERNAL_H
#include "tuya_ble_prov.h"
#include "tuya_ble_bigdata.h"
#include "log.h"

/* tuya-ble's build-time knobs live in include/tuya_ble_config_defaults.h
 * (AGENTIC_KIT_TUYA_BLE_*; currently one -- the per-module log ceiling
 * below). That file includes common/log.h first, since log.h is where
 * integrator overrides are picked up. */

#include <stdio.h>

#include "tuya_ble_config_defaults.h"

/* BLE Frame command IDs (big-data 0x801E/0x801F live in tuya_ble_bigdata.h). */
#define TUYA_BLE_CMD_DEV_INFO             0x0000
#define TUYA_BLE_CMD_PAIR                 0x0001
#define TUYA_BLE_CMD_DP_QUERY             0x0003
#define TUYA_BLE_CMD_UNBIND               0x0005
#define TUYA_BLE_CMD_DEVICE_RESET         0x0006
#define TUYA_BLE_CMD_DATA_PASSTHROUGH     0x001D
#define TUYA_BLE_CMD_NET_STAT             0x001E
#define TUYA_BLE_CMD_DIRECT_CREDS         0x0021
#define TUYA_BLE_CMD_GENERAL_PASSTHROUGH  0x0023
#define TUYA_BLE_CMD_DP_WRITE             0x0027
#define TUYA_BLE_CMD_BT_DEV_INFO          0x0060
#define TUYA_BLE_CMD_VOICE_DATA           0x0091
#define TUYA_BLE_CMD_VOICE_PLAY           0x0093
#define TUYA_BLE_CMD_VOICE_CTRL           0x0094
#define TUYA_BLE_CMD_DP_REPORT            0x8006
#define TUYA_BLE_CMD_DP_REPORT_TIME       0x8007
#define TUYA_BLE_CMD_TRANSPARENT_DOWNLINK 0x801B
#define TUYA_BLE_CMD_TRANSPARENT_UPLINK   0x801C

/* Shared SDK-internal binding of the HAL log macros onto the global log
 * facade: every module diagnostic carries the "[ble] " prefix. The
 * ceiling is min(AGENTIC_KIT_LOG_LEVEL, AGENTIC_KIT_TUYA_BLE_LOG_LEVEL):
 * the SDK-wide gate applies once in log.h, and the module knob (default =
 * that) only lowers this module further -- never raises. */
#undef TUYA_BLE_HAL_LOGD
#undef TUYA_BLE_HAL_LOGI
#undef TUYA_BLE_HAL_LOGW
#undef TUYA_BLE_HAL_LOGE
#undef TUYA_BLE_HAL_HEXDUMP
#if AGENTIC_KIT_TUYA_BLE_LOG_LEVEL >= 4
#define TUYA_BLE_HAL_LOGD(fmt, ...) log_tag_debug("ble", fmt, ##__VA_ARGS__)
#else
#define TUYA_BLE_HAL_LOGD(fmt, ...) ((void)0)
#endif
#if AGENTIC_KIT_TUYA_BLE_LOG_LEVEL >= 3
#define TUYA_BLE_HAL_LOGI(fmt, ...) log_tag_info("ble",  fmt, ##__VA_ARGS__)
#else
#define TUYA_BLE_HAL_LOGI(fmt, ...) ((void)0)
#endif
#if AGENTIC_KIT_TUYA_BLE_LOG_LEVEL >= 2
#define TUYA_BLE_HAL_LOGW(fmt, ...) log_tag_warn("ble",  fmt, ##__VA_ARGS__)
#else
#define TUYA_BLE_HAL_LOGW(fmt, ...) ((void)0)
#endif
#if AGENTIC_KIT_TUYA_BLE_LOG_LEVEL >= 1
#define TUYA_BLE_HAL_LOGE(fmt, ...) log_tag_error("ble", fmt, ##__VA_ARGS__)
#else
#define TUYA_BLE_HAL_LOGE(fmt, ...) ((void)0)
#endif
/* HEXDUMP formats every byte before dispatching; below the ceiling
 * the whole body and its arguments are compiled out. */
#if AGENTIC_KIT_TUYA_BLE_LOG_LEVEL >= 4
#define TUYA_BLE_HAL_HEXDUMP(buf, len)                                         \
    do {                                                                       \
        const uint8_t *p_ = (const uint8_t *)(buf);                            \
        size_t n_ = (len);                                                      \
        char hex_[193];                                                         \
        size_t o_ = 0;                                                          \
        for (size_t i_ = 0; i_ < n_ && o_ + 3 < sizeof(hex_); i_++) {           \
            o_ += (size_t)snprintf(hex_ + o_, sizeof(hex_) - o_, "%02X ",       \
                                   p_[i_]);                                     \
        }                                                                      \
        if (o_) hex_[o_ - 1] = '\0';                                            \
        log_tag_debug("ble", "HEX(%u): %s", (unsigned)n_, hex_);                \
    } while (0)
#else
#define TUYA_BLE_HAL_HEXDUMP(...) ((void)0)
#endif

/* Scan tokens are nonzero and never reused across invalidations: bump and
 * skip the zero wrap. */
static inline uint32_t tuya_ble_next_scan_token(uint32_t token)
{
    token++;
    return token ? token : 1;
}

/* Finish pending credential delivery or unbinding once the TX queue drains. */
void tuya_ble_prov_flush_pending(tuya_ble_prov_state_t *state);

/* Called only after bounded Trsmitr reassembly, on the BLE owner context. */
void tuya_ble_recv(tuya_ble_prov_state_t *state, const uint8_t *packet, uint16_t packet_len);
int tuya_ble_dp_on_frame(tuya_ble_prov_state_t *state, uint16_t cmd,
                         const uint8_t *data, uint16_t len);
/* Unsolicited/query-result DP reports have Frame ACK_SN zero (TuyaOpen). */
int tuya_ble_prov_send_report_frame(tuya_ble_prov_state_t *state, uint16_t cmd,
                                   const uint8_t *data, uint16_t len);
#endif
