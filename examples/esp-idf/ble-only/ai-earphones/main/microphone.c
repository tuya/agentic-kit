#include "microphone.h"

#include "driver/i2c_master.h"
#include "driver/i2s_tdm.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "esp_opus_enc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include <stdlib.h>
#include <string.h>

#define TAG "ble_mic"
enum { RATE = 16000, SAMPLES = RATE / 50, SLOTS = 4, ADC_ADDR = 0x41 };

typedef struct {
    uint32_t turn;
    uint8_t format;
} capture_request_t;

static QueueHandle_t requests, frames;
static i2s_chan_handle_t rx;
static const audio_codec_if_t *adc;

/* The Lichuang S3 has one microphone and a playback reference. Read only
 * slot 0 into the Opus input. No DAC, amplifier or playback task is needed. */
static bool capture(capture_request_t request)
{
    static int16_t pcm[SAMPLES * SLOTS];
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
    bool healthy = false, enabled = false;
    unsigned sent = 0, dropped = 0;
    if (esp_opus_enc_open(&cfg, sizeof(cfg), &encoder) != ESP_AUDIO_ERR_OK || !encoder ||
        esp_opus_enc_get_frame_size(encoder, &input_size, &output_size) != ESP_AUDIO_ERR_OK ||
        input_size != SAMPLES * sizeof(int16_t) || output_size <= 0 ||
        !(buffer = malloc(output_size))) {
        ESP_LOGE(TAG, "Could not initialize Opus at %d bps", bitrate);
        goto done;
    }
    if (uxQueueMessagesWaiting(requests)) {
        healthy = true;
        goto done;
    }
    enabled = i2s_channel_enable(rx) == ESP_OK;
    if (!enabled || adc->enable(adc, true) != 0 ||
        adc->set_mic_channel_gain(adc, ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0), 30.0f) != 0) {
        ESP_LOGE(TAG, "Could not start ES7210 capture");
        goto done;
    }
    ESP_LOGI(TAG, "Voice turn start: Opus mono %d Hz, %d bps, 20 ms", RATE, bitrate);
    while (!uxQueueMessagesWaiting(requests)) {
        size_t bytes = 0;
        esp_err_t rc = i2s_channel_read(rx, pcm, sizeof(pcm), &bytes, 200);
        /* A stop or a new turn may have arrived during the blocking read. */
        if (uxQueueMessagesWaiting(requests)) break;
        if (rc != ESP_OK || bytes != sizeof(pcm)) {
            ESP_LOGE(TAG, "Microphone read failed (%u bytes)", (unsigned)bytes);
            goto done;
        }
        for (size_t i = 0; i < SAMPLES; ++i) pcm[i] = pcm[i * SLOTS];
        esp_audio_enc_in_frame_t in = {.buffer = (uint8_t *)pcm, .len = input_size};
        esp_audio_enc_out_frame_t out = {.buffer = buffer, .len = output_size};
        if (esp_opus_enc_process(encoder, &in, &out) != ESP_AUDIO_ERR_OK ||
            out.encoded_bytes != bitrate / 400) {
            ESP_LOGE(TAG, "Opus frame failed (%u bytes)", (unsigned)out.encoded_bytes);
            goto done;
        }
        if (uxQueueMessagesWaiting(requests)) break;
        ble_only_audio_frame_t frame = {.turn = request.turn, .len = out.encoded_bytes};
        memcpy(frame.data, buffer, frame.len);
        if (xQueueSend(frames, &frame, 0) == pdTRUE) ++sent;
        else ++dropped;
    }
    healthy = true;
done:
    if (enabled) {
        if (adc->enable(adc, false) != 0) ESP_LOGE(TAG, "Could not disable ES7210");
        if (i2s_channel_disable(rx) != ESP_OK) ESP_LOGE(TAG, "Could not disable I2S RX");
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
        xQueueReceive(requests, &request, portMAX_DELAY);
        if (request.turn && !capture(request)) {
            ble_only_audio_frame_t failed = {.turn = request.turn};
            /* Preserve a failure even if the BLE link is congested. */
            while (!uxQueueMessagesWaiting(requests) &&
                   xQueueSend(frames, &failed, pdMS_TO_TICKS(20)) != pdTRUE) {}
        }
    }
}

bool microphone_init(void)
{
    i2c_master_bus_handle_t bus = NULL;
    const audio_codec_ctrl_if_t *ctrl = NULL;
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_1, .sda_io_num = GPIO_NUM_1, .scl_io_num = GPIO_NUM_2,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    if (i2c_new_master_bus(&bus_cfg, &bus) != ESP_OK) goto fail;
    if (i2c_master_probe(bus, ADC_ADDR, 100) != ESP_OK) {
        i2c_master_bus_reset(bus);
        if (i2c_master_probe(bus, ADC_ADDR, 100) != ESP_OK) goto fail;
    }
    audio_codec_i2c_cfg_t i2c = {.port = I2C_NUM_1, .addr = ADC_ADDR << 1, .bus_handle = bus};
    ctrl = audio_codec_new_i2c_ctrl(&i2c);
    if (!ctrl) goto fail;
    es7210_codec_cfg_t codec = {
        .ctrl_if = ctrl,
        .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4,
    };
    adc = es7210_codec_new(&codec);
    esp_codec_dev_sample_info_t fs = {.sample_rate = RATE, .channel = SLOTS, .bits_per_sample = 16};
    if (!adc || adc->set_fs(adc, &fs) != 0) goto fail;

    i2s_chan_config_t channel = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    channel.dma_frame_num = SAMPLES / 2;
    channel.dma_desc_num = 4;
    i2s_tdm_config_t tdm = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO,
                        I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
        .gpio_cfg = {.mclk = GPIO_NUM_38, .bclk = GPIO_NUM_14, .ws = GPIO_NUM_13,
                     .din = GPIO_NUM_12, .dout = I2S_GPIO_UNUSED},
    };
    if (i2s_new_channel(&channel, NULL, &rx) != ESP_OK ||
        i2s_channel_init_tdm_mode(rx, &tdm) != ESP_OK) goto fail;
    requests = xQueueCreate(1, sizeof(capture_request_t));
    frames = xQueueCreate(8, sizeof(ble_only_audio_frame_t));
    /* The SILK encoder needs a large stack. Keep it off the NimBLE host. */
    if (!requests || !frames ||
        xTaskCreate(capture_task, "ble_mic", 24 * 1024, NULL, 5, NULL) != pdPASS) goto fail;
    ESP_LOGI(TAG, "ES7210 ready at 0x41, 16 kHz, waiting for App recording control");
    return true;
fail:
    if (frames) vQueueDelete(frames);
    if (requests) vQueueDelete(requests);
    if (rx) i2s_del_channel(rx);
    if (adc) audio_codec_delete_codec_if(adc);
    if (ctrl) audio_codec_delete_ctrl_if(ctrl);
    if (bus) i2c_del_master_bus(bus);
    ESP_LOGW(TAG, "Audio unavailable, continuing with BLE DP control");
    return false;
}

void microphone_poll(ble_only_voice_t *voice, tuya_ble_prov_state_t *state, bool subscribed)
{
    static uint32_t requested;
    ble_only_audio_frame_t frame;
    bool ready = voice->available && xQueuePeek(frames, &frame, 0) == pdTRUE;
    if (ble_only_voice_poll(voice, state, subscribed, ready ? &frame : NULL) && ready)
        xQueueReceive(frames, &frame, 0);
    if (requested != voice->turn) {
        requested = voice->turn;
        capture_request_t request = {.turn = requested, .format = voice->format};
        xQueueReset(frames);
        xQueueOverwrite(requests, &request);
    }
}
