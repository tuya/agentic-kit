# AI earphones (judaytxe)

From the repository root, run `cd examples/esp-idf/ble-only/ai-earphones` to enter this project. Follow the [build and binding instructions](../README.md#build-and-run) for first-time setup. Once configured, run `idf.py build flash monitor` here.

Its [35-DP schema](../../../common/ble-only/ai_earphones.h) supports panel writes, queries and reports. After Pairing, reboot and check for `(bound)` before reconnecting from the App. Toggle boolean DP 7 and check the reported value. DP 1 is an enum with the values `interrupt`, `drop` and `off`.

Check the [DP logs](../README.md#dp-logs) for `DP write accepted id=7 type=BOOL len=1 value=true` when switching DP 7 on. Recording commands use the same format with `id=63 type=STRING`.

## Record and play audio with the App

`CONFIG_BLE_ONLY_AUDIO` defaults to enabled on ESP32-S3. Disable it in **AI earphones (judaytxe)** for boards with different wiring. ESP-IDF Component Manager installs `esp_codec_dev` 1.5.11 and `esp_audio_codec` 2.4.1.

The Lichuang ESP32-S3 shares I2C1 (SDA GPIO 1, SCL GPIO 2) between an ES7210 ADC at 7-bit address `0x41`, an ES8311 DAC at `0x18`, and a PCA9557 I/O expander at `0x19` (`IO1` enables the speaker amplifier). Full-duplex I2S0 uses MCLK GPIO 38, BCLK GPIO 14, WS GPIO 13, DIN GPIO 12 and DOUT GPIO 45 at 16 kHz. The example encodes ES7210 microphone audio into 20 ms mono Opus frames for `0x0091` uplink and decodes `0x0093` mono Opus downlink frames from the App to the onboard speaker. DP 5 (`0..100`) adjusts speaker volume.

1. Look for `ES7210 ready` and `ES8311 ready` at boot. If initialization fails, the example still supports Activation and ordinary DP control.
2. Connect the bound device in the App. Select the BLE device in **Audio Input Settings**, open **AI Notes** and start live recording, or start **Face-to-Face Translation** to hear App-synthesized audio played through the onboard speaker (`Voice playback start` and `Voice RX 0x0093`).
3. Check for `Voice turn start`, a `record_control response` and increasing `Voice TX 0x0091` sequence numbers. The monitor logs every 50th frame, starting at zero. Pause and resume, then end the recording and listen to it in the App.

End recording while connected. Check for `record_control response: 3000` and verify that `Voice TX 0x0091` logs stop. See the [DP 63 command table and audio checks](../../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/tutorials/ble-only/ai-earphones.md#verify-dp-63-and-audio-frames-record-control) for expected responses and frame sizes.

Run the [BLE host tests](../../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/reference/tuya-ble.md#verification-and-boundaries-verification) to check the protocol without a board.
