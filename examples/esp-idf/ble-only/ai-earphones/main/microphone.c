#include "microphone.h"

#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "esp_opus_dec.h"
#include "esp_opus_enc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#define TAG "ble_audio"
enum {
    RATE = 16000,
    SAMPLES = RATE / 50,
    I2S_CHANNELS = 2,
    MAX_DEC_SAMPLES = RATE * 120 / 1000,
    PLAY_QUEUE_DEPTH = 24,
    PLAY_IDLE_TIMEOUT_MS = 250,
    DEFAULT_VOLUME = 75,
    ADC_ADDR = 0x41,
    DAC_ADDR = 0x18,
    PA_EXPANDER_ADDR = 0x19,
    PA_EXPANDER_BIT = 1 << 1, /* PCA9557 IO1 drives NS4150B PA_EN on Lichuang S3. */
};

typedef struct {
    uint32_t turn;
    uint8_t format;
} capture_request_t;

typedef struct {
    uint32_t epoch;
    uint16_t sn;
    uint16_t len;
    uint8_t format;
    uint8_t data[BLE_PLAY_MAX_BYTES];
} play_frame_t;

static QueueHandle_t s_capture_requests, s_capture_frames, s_play_frames;
static SemaphoreHandle_t s_i2c_lock;
static esp_codec_dev_handle_t s_record_dev, s_play_dev;
static i2c_master_dev_handle_t s_pa_dev;
static atomic_uint s_play_epoch;

static void pca9557_set_pa(bool enable)
{
    if (!s_pa_dev) return;
    uint8_t reg = 0x01, out = 0;
    if (i2c_master_transmit_receive(s_pa_dev, &reg, 1, &out, 1, 100) != ESP_OK) return;
    uint8_t next = enable ? (uint8_t)(out | PA_EXPANDER_BIT) : (uint8_t)(out & ~PA_EXPANDER_BIT);
    uint8_t write_cmd[2] = {0x01, next};
    (void)i2c_master_transmit(s_pa_dev, write_cmd, sizeof(write_cmd), 100);
}

static void pca9557_init(i2c_master_bus_handle_t bus)
{
    if (i2c_master_probe(bus, PA_EXPANDER_ADDR, 100) != ESP_OK) return;
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = PA_EXPANDER_ADDR,
        .scl_speed_hz = 100000,
    };
    if (i2c_master_bus_add_device(bus, &cfg, &s_pa_dev) != ESP_OK) return;
    /* Clear polarity inversion and mute IO1 before switching IO1 to output. */
    uint8_t reg, val;
    reg = 0x02;
    if (i2c_master_transmit_receive(s_pa_dev, &reg, 1, &val, 1, 100) == ESP_OK) {
        uint8_t cmd[2] = {0x02, (uint8_t)(val & ~PA_EXPANDER_BIT)};
        (void)i2c_master_transmit(s_pa_dev, cmd, sizeof(cmd), 100);
    }
    pca9557_set_pa(false);
    reg = 0x03;
    if (i2c_master_transmit_receive(s_pa_dev, &reg, 1, &val, 1, 100) == ESP_OK) {
        uint8_t cmd[2] = {0x03, (uint8_t)(val & ~PA_EXPANDER_BIT)};
        (void)i2c_master_transmit(s_pa_dev, cmd, sizeof(cmd), 100);
    }
}

/* Lichuang ESP32-S3 shares I2S0 MCLK/BCLK/WS between ES7210 (MIC1 + AEC ref)
 * and ES8311 (speaker DAC). Both run in 2-channel 16-bit 16 kHz Philips I2S. */
static bool capture(capture_request_t request)
{
    static int16_t pcm[SAMPLES * I2S_CHANNELS];
    const int bitrate = request.format == TUYA_BLE_VOICE_FORMAT_OPUS_16KBPS ? 16000 : 32000;
    esp_opus_enc_config_t cfg = {
        .sample_rate = RATE, .channel = 1, .bits_per_sample = ESP_AUDIO_BIT16,
        .bitrate = bitrate, .frame_duration = ESP_OPUS_ENC_FRAME_DURATION_20_MS,
        .application_mode = ESP_OPUS_ENC_APPLICATION_VOIP, .complexity = 0,
        .enable_fec = false, .enable_dtx = false, .enable_vbr = false,
    };
    void *encoder = NULL;
    uint8_t *buffer = NULL;
    int input_size = 0, output_size = 0;
    bool healthy = false, opened = false;
    unsigned sent = 0, dropped = 0;
    if (esp_opus_enc_open(&cfg, sizeof(cfg), &encoder) != ESP_AUDIO_ERR_OK || !encoder ||
        esp_opus_enc_get_frame_size(encoder, &input_size, &output_size) != ESP_AUDIO_ERR_OK ||
        input_size != SAMPLES * (int)sizeof(int16_t) || output_size <= 0 ||
        !(buffer = malloc((size_t)output_size))) {
        ESP_LOGE(TAG, "Could not initialize Opus encoder at %d bps", bitrate);
        goto done;
    }
    if (uxQueueMessagesWaiting(s_capture_requests)) {
        healthy = true;
        goto done;
    }
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = RATE, .channel = I2S_CHANNELS, .bits_per_sample = 16,
    };
    xSemaphoreTake(s_i2c_lock, portMAX_DELAY);
    int open_rc = esp_codec_dev_open(s_record_dev, &fs);
    if (open_rc == ESP_CODEC_DEV_OK) (void)esp_codec_dev_set_in_gain(s_record_dev, 30.0f);
    xSemaphoreGive(s_i2c_lock);
    if (open_rc != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Could not start ES7210 capture (%d)", open_rc);
        goto done;
    }
    opened = true;
    ESP_LOGI(TAG, "Voice turn start: Opus mono %d Hz, %d bps, 20 ms", RATE, bitrate);
    while (!uxQueueMessagesWaiting(s_capture_requests)) {
        int rc = esp_codec_dev_read(s_record_dev, pcm, sizeof(pcm));
        if (uxQueueMessagesWaiting(s_capture_requests)) break;
        if (rc != ESP_CODEC_DEV_OK) {
            ESP_LOGE(TAG, "Microphone read failed (%d)", rc);
            goto done;
        }
        for (size_t i = 0; i < SAMPLES; ++i) pcm[i] = pcm[i * I2S_CHANNELS];
        esp_audio_enc_in_frame_t in = {.buffer = (uint8_t *)pcm, .len = (uint32_t)input_size};
        esp_audio_enc_out_frame_t out = {.buffer = buffer, .len = (uint32_t)output_size};
        if (esp_opus_enc_process(encoder, &in, &out) != ESP_AUDIO_ERR_OK ||
            out.encoded_bytes != (uint32_t)(bitrate / 400)) {
            ESP_LOGE(TAG, "Opus encode failed (%u bytes)", (unsigned)out.encoded_bytes);
            goto done;
        }
        if (uxQueueMessagesWaiting(s_capture_requests)) break;
        ble_only_audio_frame_t frame = {.turn = request.turn, .len = (uint8_t)out.encoded_bytes};
        memcpy(frame.data, buffer, frame.len);
        if (xQueueSend(s_capture_frames, &frame, 0) == pdTRUE) ++sent;
        else ++dropped;
    }
    healthy = true;
done:
    if (opened) {
        xSemaphoreTake(s_i2c_lock, portMAX_DELAY);
        if (esp_codec_dev_close(s_record_dev) != ESP_CODEC_DEV_OK)
            ESP_LOGE(TAG, "Could not close ES7210");
        xSemaphoreGive(s_i2c_lock);
    }
    free(buffer);
    if (encoder) esp_opus_enc_close(encoder);
    ESP_LOGI(TAG, "Voice turn end: queued=%u dropped=%u", sent, dropped);
    return healthy;
}

static void capture_task(void *arg)
{
    (void)arg;
    for (;;) {
        capture_request_t request;
        xQueueReceive(s_capture_requests, &request, portMAX_DELAY);
        if (request.turn && !capture(request)) {
            ble_only_audio_frame_t failed = {.turn = request.turn};
            /* Preserve a failure even if the BLE link is congested. */
            while (!uxQueueMessagesWaiting(s_capture_requests) &&
                   xQueueSend(s_capture_frames, &failed, pdMS_TO_TICKS(20)) != pdTRUE) {}
        }
    }
}

/* Tuya App 0x0093 packs multiple bare 20 ms CBR Opus frames into one packet
 * (e.g. 160 bytes = 4 x 40-byte 16 kbps frames). Bare Opus carries no in-band
 * frame length, so split uniform CBR batches before feeding the decoder. */
static uint16_t opus_chunk_len(const uint8_t *data, uint16_t len, uint8_t format)
{
    if (format == TUYA_BLE_VOICE_FORMAT_OPUS_16KBPS && len > 40 && (len % 40) == 0)
        return 40;
    if (format == TUYA_BLE_VOICE_FORMAT_OPUS_32KBPS && len > 80 && (len % 80) == 0)
        return 80;
    if (format == TUYA_BLE_VOICE_FORMAT_OPUS_DEFAULT && len > 40 && (len % 40) == 0) {
        bool match40 = true;
        for (uint16_t off = 40; off < len; off += 40) {
            if ((data[off] & 0xFC) != (data[0] & 0xFC)) {
                match40 = false;
                break;
            }
        }
        if (match40) return 40;
        if ((len % 80) == 0) {
            bool match80 = true;
            for (uint16_t off = 80; off < len; off += 80) {
                if ((data[off] & 0xFC) != (data[0] & 0xFC)) {
                    match80 = false;
                    break;
                }
            }
            if (match80) return 80;
        }
        return 40;
    }
    return len;
}

static void playback_task(void *arg)
{
    (void)arg;
    static int16_t mono[MAX_DEC_SAMPLES];
    static int16_t stereo[MAX_DEC_SAMPLES * I2S_CHANNELS];
    static const int16_t silence[SAMPLES * I2S_CHANNELS] = {0};

    esp_opus_dec_cfg_t dec_cfg = {
        .sample_rate = ESP_AUDIO_SAMPLE_RATE_16K,
        .channel = ESP_AUDIO_MONO,
        .frame_duration = ESP_OPUS_DEC_FRAME_DURATION_INVALID,
        .self_delimited = false,
    };
    void *decoder = NULL;
    if (esp_opus_dec_open(&dec_cfg, sizeof(dec_cfg), &decoder) != ESP_AUDIO_ERR_OK || !decoder) {
        ESP_LOGE(TAG, "Could not initialize Opus decoder");
        vTaskDelete(NULL);
        return;
    }

    for (;;) {
        play_frame_t item;
        xQueueReceive(s_play_frames, &item, portMAX_DELAY);
        if (item.epoch != atomic_load(&s_play_epoch)) continue;

        (void)esp_opus_dec_reset(decoder);
        xSemaphoreTake(s_i2c_lock, portMAX_DELAY);
        (void)esp_codec_dev_set_out_mute(s_play_dev, false);
        pca9557_set_pa(true);
        xSemaphoreGive(s_i2c_lock);

        unsigned played = 0;
        ESP_LOGI(TAG, "Voice playback start: Opus mono %d Hz -> ES8311", RATE);
        for (;;) {
            if (item.epoch == atomic_load(&s_play_epoch)) {
                uint16_t chunk = opus_chunk_len(item.data, item.len, item.format);
                if (played == 0) {
                    ESP_LOGI(TAG, "Voice RX 0x0093 first: sn=%u fmt=%u len=%u chunk=%u hdr=%02X %02X %02X %02X [40]=%02X [80]=%02X [120]=%02X",
                             item.sn, item.format, item.len, chunk,
                             item.data[0], item.len > 1 ? item.data[1] : 0,
                             item.len > 2 ? item.data[2] : 0, item.len > 3 ? item.data[3] : 0,
                             item.len > 40 ? item.data[40] : 0,
                             item.len > 80 ? item.data[80] : 0,
                             item.len > 120 ? item.data[120] : 0);
                }
                for (uint16_t off = 0; off < item.len; off = (uint16_t)(off + chunk)) {
                    uint16_t step = (uint16_t)(item.len - off);
                    if (step > chunk) step = chunk;
                    esp_audio_dec_in_raw_t raw = {.buffer = item.data + off, .len = step};
                    while (raw.len > 0) {
                        esp_audio_dec_out_frame_t out = {
                            .buffer = (uint8_t *)mono, .len = sizeof(mono),
                        };
                        esp_audio_dec_info_t info = {0};
                        esp_audio_err_t err = esp_opus_dec_decode(decoder, &raw, &out, &info);
                        if (err != ESP_AUDIO_ERR_OK || !raw.consumed || !out.decoded_size) {
                            ESP_LOGW(TAG, "Opus decode failed (sn=%u off=%u len=%u err=%d)",
                                     item.sn, off, step, err);
                            break;
                        }
                        size_t count = out.decoded_size / sizeof(int16_t);
                        for (size_t i = 0; i < count; ++i) {
                            stereo[i * 2] = mono[i];
                            stereo[i * 2 + 1] = mono[i];
                        }
                        if (esp_codec_dev_write(s_play_dev, stereo,
                                                (int)(count * I2S_CHANNELS * sizeof(int16_t))) !=
                            ESP_CODEC_DEV_OK) {
                            ESP_LOGW(TAG, "Speaker write failed (sn=%u)", item.sn);
                            break;
                        }
                        raw.buffer += raw.consumed;
                        raw.len -= raw.consumed;
                    }
                }
                if (played % 50 == 0) {
                    ESP_LOGI(TAG, "Voice RX 0x0093 sn=%u format=%u bytes=%u",
                             item.sn, item.format, item.len);
                }
                ++played;
            }
            if (xQueueReceive(s_play_frames, &item, pdMS_TO_TICKS(PLAY_IDLE_TIMEOUT_MS)) != pdTRUE)
                break;
            if (item.epoch != atomic_load(&s_play_epoch)) break;
        }

        (void)esp_codec_dev_write(s_play_dev, (void *)silence, sizeof(silence));
        xSemaphoreTake(s_i2c_lock, portMAX_DELAY);
        pca9557_set_pa(false);
        (void)esp_codec_dev_set_out_mute(s_play_dev, true);
        xSemaphoreGive(s_i2c_lock);
        ESP_LOGI(TAG, "Voice playback end: played=%u", played);
    }
}

static bool probe_addr(i2c_master_bus_handle_t bus, uint16_t addr)
{
    if (i2c_master_probe(bus, addr, 100) == ESP_OK) return true;
    (void)i2c_master_bus_reset(bus);
    return i2c_master_probe(bus, addr, 100) == ESP_OK;
}

ble_only_audio_caps_t microphone_init(void)
{
    ble_only_audio_caps_t caps = {0};
    i2c_master_bus_handle_t bus = NULL;
    i2s_chan_handle_t tx = NULL, rx = NULL;
    const audio_codec_data_if_t *data_if = NULL;
    const audio_codec_ctrl_if_t *adc_ctrl = NULL, *dac_ctrl = NULL;
    const audio_codec_if_t *adc_if = NULL, *dac_if = NULL;

    s_i2c_lock = xSemaphoreCreateMutex();
    if (!s_i2c_lock) goto fail;

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_1, .sda_io_num = GPIO_NUM_1, .scl_io_num = GPIO_NUM_2,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK) goto fail;

    bool has_adc = probe_addr(bus, ADC_ADDR);
    bool has_dac = probe_addr(bus, DAC_ADDR);
    if (!has_adc && !has_dac) goto fail;

    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.auto_clear = true;
    channel.dma_frame_num = SAMPLES;
    channel.dma_desc_num = 6;
    if (i2s_new_channel(&channel, has_dac ? &tx : NULL, has_adc ? &rx : NULL) != ESP_OK)
        goto fail;

    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
            I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = GPIO_NUM_38, .bclk = GPIO_NUM_14, .ws = GPIO_NUM_13,
            .dout = has_dac ? GPIO_NUM_45 : I2S_GPIO_UNUSED,
            .din = has_adc ? GPIO_NUM_12 : I2S_GPIO_UNUSED,
        },
    };
    if ((tx && i2s_channel_init_std_mode(tx, &std) != ESP_OK) ||
        (rx && i2s_channel_init_std_mode(rx, &std) != ESP_OK))
        goto fail;

    audio_codec_i2s_cfg_t i2s_cfg = {.port = I2S_NUM_0, .rx_handle = rx, .tx_handle = tx};
    data_if = audio_codec_new_i2s_data(&i2s_cfg);
    if (!data_if) goto fail;

    if (has_adc) {
        audio_codec_i2c_cfg_t i2c = {.port = I2C_NUM_1, .addr = ADC_ADDR << 1, .bus_handle = bus};
        adc_ctrl = audio_codec_new_i2c_ctrl(&i2c);
        es7210_codec_cfg_t codec = {
            .ctrl_if = adc_ctrl,
            .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2,
        };
        if (adc_ctrl) adc_if = es7210_codec_new(&codec);
        if (adc_if) {
            esp_codec_dev_cfg_t dev_cfg = {
                .dev_type = ESP_CODEC_DEV_TYPE_IN, .codec_if = adc_if, .data_if = data_if,
            };
            s_record_dev = esp_codec_dev_new(&dev_cfg);
        }
        if (s_record_dev) {
            (void)esp_codec_dev_set_in_gain(s_record_dev, 30.0f);
            s_capture_requests = xQueueCreate(1, sizeof(capture_request_t));
            s_capture_frames = xQueueCreate(8, sizeof(ble_only_audio_frame_t));
            /* The SILK encoder needs a large stack. Keep it off the NimBLE host. */
            if (s_capture_requests && s_capture_frames &&
                xTaskCreate(capture_task, "ble_mic", 24 * 1024, NULL, 5, NULL) == pdPASS) {
                caps.capture = true;
                ESP_LOGI(TAG, "ES7210 ready at 0x41, 16 kHz, waiting for App recording control");
            }
        }
    }

    if (has_dac) {
        pca9557_init(bus);
        audio_codec_i2c_cfg_t i2c = {.port = I2C_NUM_1, .addr = DAC_ADDR << 1, .bus_handle = bus};
        dac_ctrl = audio_codec_new_i2c_ctrl(&i2c);
        es8311_codec_cfg_t codec = {
            .ctrl_if = dac_ctrl,
            .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
            .pa_pin = -1,
            .use_mclk = true,
        };
        if (dac_ctrl) dac_if = es8311_codec_new(&codec);
        if (dac_if) {
            esp_codec_dev_cfg_t dev_cfg = {
                .dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = dac_if, .data_if = data_if,
            };
            s_play_dev = esp_codec_dev_new(&dev_cfg);
        }
        if (s_play_dev) {
            esp_codec_dev_sample_info_t play_fs = {
                .sample_rate = RATE, .channel = I2S_CHANNELS, .bits_per_sample = 16,
            };
            (void)esp_codec_dev_set_out_vol(s_play_dev, DEFAULT_VOLUME);
            /* Keep full-duplex I2S0 TX open at 16 kHz stereo so concurrent
             * 0x0093 playback while recording never reconfigures active TX. */
            if (esp_codec_dev_open(s_play_dev, &play_fs) == ESP_CODEC_DEV_OK) {
                (void)esp_codec_dev_set_out_mute(s_play_dev, true);
                s_play_frames = xQueueCreate(PLAY_QUEUE_DEPTH, sizeof(play_frame_t));
                if (s_play_frames &&
                    xTaskCreate(playback_task, "ble_spk", 20 * 1024, NULL, 5, NULL) == pdPASS) {
                    caps.playback = true;
                    ESP_LOGI(TAG, "ES8311 ready at 0x18 (PA=%s), 16 kHz, waiting for App 0x0093 audio",
                             s_pa_dev ? "PCA9557 IO1" : "external");
                }
            }
        }
    }

    if (caps.capture || caps.playback) return caps;

fail:
    if (s_play_frames) vQueueDelete(s_play_frames);
    if (s_capture_frames) vQueueDelete(s_capture_frames);
    if (s_capture_requests) vQueueDelete(s_capture_requests);
    if (s_play_dev) esp_codec_dev_delete(s_play_dev);
    if (s_record_dev) esp_codec_dev_delete(s_record_dev);
    if (dac_if) audio_codec_delete_codec_if(dac_if);
    if (adc_if) audio_codec_delete_codec_if(adc_if);
    if (dac_ctrl) audio_codec_delete_ctrl_if(dac_ctrl);
    if (adc_ctrl) audio_codec_delete_ctrl_if(adc_ctrl);
    if (data_if) audio_codec_delete_data_if(data_if);
    if (tx) i2s_del_channel(tx);
    if (rx) i2s_del_channel(rx);
    if (s_pa_dev) i2c_master_bus_rm_device(s_pa_dev);
    if (bus) i2c_del_master_bus(bus);
    if (s_i2c_lock) vSemaphoreDelete(s_i2c_lock);
    s_play_frames = s_capture_frames = s_capture_requests = NULL;
    s_play_dev = s_record_dev = NULL;
    s_pa_dev = NULL;
    s_i2c_lock = NULL;
    ESP_LOGW(TAG, "Audio unavailable, continuing with BLE DP control");
    return caps;
}

int microphone_enqueue_playback(uint16_t sn, uint8_t format,
                                const uint8_t *audio, uint16_t len, void *ctx)
{
    (void)ctx;
    if (!s_play_frames || !audio || !len || len > BLE_PLAY_MAX_BYTES) return -1;
    uint32_t epoch = atomic_load(&s_play_epoch);
    play_frame_t item = {.epoch = epoch, .sn = sn, .len = len, .format = format};
    memcpy(item.data, audio, len);
    if (xQueueSend(s_play_frames, &item, 0) == pdTRUE) return 0;
    /* Reclaim one stale-epoch slot if a session reset just raced a burst. */
    play_frame_t head;
    if (xQueuePeek(s_play_frames, &head, 0) == pdTRUE && head.epoch != epoch) {
        (void)xQueueReceive(s_play_frames, &head, 0);
        if (xQueueSend(s_play_frames, &item, 0) == pdTRUE) return 0;
    }
    ESP_LOGW(TAG, "Playback queue full, rejected 0x0093 sn=%u (%u bytes)", sn, len);
    return -1;
}

void microphone_reset_playback(void *ctx)
{
    (void)ctx;
    atomic_fetch_add(&s_play_epoch, 1u);
}

void microphone_set_volume(int volume)
{
    if (!s_play_dev || !s_i2c_lock) return;
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    xSemaphoreTake(s_i2c_lock, portMAX_DELAY);
    (void)esp_codec_dev_set_out_vol(s_play_dev, volume);
    xSemaphoreGive(s_i2c_lock);
}

void microphone_poll(ble_only_voice_t *voice, tuya_ble_prov_state_t *state, bool subscribed)
{
    static uint32_t requested;
    ble_only_audio_frame_t frame;
    bool ready = voice->available && s_capture_frames &&
                 xQueuePeek(s_capture_frames, &frame, 0) == pdTRUE;
    if (ble_only_voice_poll(voice, state, subscribed, ready ? &frame : NULL) && ready)
        xQueueReceive(s_capture_frames, &frame, 0);
    if (s_capture_requests && requested != voice->turn) {
        requested = voice->turn;
        capture_request_t request = {.turn = requested, .format = voice->format};
        xQueueReset(s_capture_frames);
        xQueueOverwrite(s_capture_requests, &request);
    }
}
