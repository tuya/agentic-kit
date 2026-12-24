# AI earphones (judaytxe)

From the repository root, run `cd examples/esp-idf/ble-only/ai-earphones` to enter this project. Follow the [build and binding instructions](../README.md#build-and-run) for first-time setup. Once configured, run `idf.py build flash monitor` here.

Its [35-DP schema](../../../common/ble-only/ai_earphones.h) supports panel writes, queries and reports. Toggle boolean DP 7, check the reported value, then reboot and query it again. DP 1 is an enum with the values `interrupt`, `drop` and `off`.

Check the [DP logs](../README.md#dp-logs) for `DP write accepted id=7 type=BOOL len=1 value=true` when switching DP 7 on. Recording commands use the same format with `id=63 type=STRING`.

## Record audio in the App

`CONFIG_BLE_ONLY_AUDIO` defaults to enabled on ESP32-S3. Disable it in **AI earphones (judaytxe)** for boards with different wiring. ESP-IDF Component Manager installs `esp_codec_dev` 1.5.11 and `esp_audio_codec` 2.4.1.

The Lichuang ESP32-S3 uses an ES7210 at 7-bit address `0x41` on I2C1 (SDA GPIO 1, SCL GPIO 2). I2S0 uses MCLK GPIO 38, BCLK GPIO 14, WS GPIO 13 and DIN GPIO 12. The example takes microphone slot 0 from the four TDM slots and encodes 16-bit mono samples at 16 kHz in 20 ms Opus frames. It skips the playback reference.

1. Look for `ES7210 ready` at boot. If initialization fails, the example still supports Activation and ordinary DP control.
2. Connect the bound device in the App. Select the BLE device in **Audio Input Settings**, open **AI Notes** and start live recording.
3. Check for `Voice turn start`, a `record_control response` and increasing `Voice TX 0x0091` sequence numbers. The monitor logs every 50th frame, starting at zero. Pause and resume, then end the recording and listen to it in the App.

The App writes string DP 63 (`record_control`) using `0x0027`. The device sends the transport ACK separately from the panel result (`0x8006`). A successful start or resume requires the first encoded frame.

| App write | Result | Action |
| --- | --- | --- |
| `011` | `0110` | Start a new recording at 16 kbps (40 bytes per frame). |
| `001` | `0010` | Start a new recording at 32 kbps (80 bytes per frame). |
| `1` | `1000` | Pause capture and retain the sequence number. |
| `211` | `2110` | Resume with the previous settings and sequence number. |
| `3` | `3000` | End capture and discard unsent frames. A new recording starts at sequence zero. |
| `4` | `4000` | Acknowledge the panel keepalive without changing capture state. |

End recording while keeping the App connected. Check for `record_control response: 3000`. The monitor logs `Voice turn end` when capture stops, either at pause or on a direct stop. The `Voice TX 0x0091` log should stay quiet until the next start. A resume after stop returns `2111`. A Packet already in progress can finish.

A final result digit of `1` indicates failure, for example when stereo is requested. The example also accepts Hey Tuya start and stop commands (`0x0094`). Unsubscribing, disconnecting or removing the device stops capture. Recording commands and audio are never saved to NVS.

See the [AI earphones tutorial](../../../../docs-site/i18n/en/docusaurus-plugin-content-docs/current/tutorials/ble-only/ai-earphones.md) for the host protocol test.
