---
title: AI earphones (judaytxe)
sidebar_label: AI earphones
---

# AI earphones (`judaytxe`)

Connect a Lichuang ESP32-S3 to the Tuya App. Test the switch and recording controls in the 35-DP schema, stream ES7210 microphone audio to the App as Opus frames over BLE (`0x0091`), and decode App-originated `0x0093` Opus audio frames for playback through the onboard ES8311 speaker.

## Configure and flash {#setup}

Follow the [shared ESP-IDF setup](../ble-only-activate.md#panel-validation) for **AI earphones (judaytxe)**. Enter the credentials issued for this product.

On ESP32-S3, `CONFIG_BLE_ONLY_AUDIO` is enabled by default. I2C1 (SDA GPIO 1, SCL GPIO 2) connects the ES7210 ADC (`0x41`), ES8311 DAC (`0x18`), and PCA9557 I/O expander (`0x19`, `IO1` amplifier enable). I2S0 uses GPIO 38, 14, 13, 12 and 45 for MCLK, BCLK, WS, DIN and DOUT respectively. Disable this option to test ordinary DPs on boards with different wiring.

After [building and flashing](../ble-only-activate.md#esp-idf-build), follow the [binding instructions](../ble-only-activate.md#binding). Add the device when the log shows `(unbound)`. After Pairing, reboot and reconnect to the existing device when you see `(bound)`. See [troubleshooting](../ble-only-activate.md#troubleshooting) if needed.

## Record and play audio in the App {#record}

1. Check for `ES7210 ready` and `ES8311 ready` at boot. Toggle boolean DP 7 and compare the panel and serial log; adjust numeric DP 5 (`0–100`) to set speaker playback volume. Ordinary DPs remain available if audio codec initialization fails.
2. Select the BLE device in **Audio Input Settings** and start live recording in **AI Notes**. Look for `Voice turn start`, `record_control response` and increasing `Voice TX 0x0091` sequence numbers. When the App sends downlink audio via `0x0093` (such as face-to-face translation or assistant speech), look for `Voice playback start` and `Voice RX 0x0093` while audio plays on the onboard speaker. Both directions log every 50th frame.
3. Pause and resume. Verify that the sequence continues. End the recording and play it back in the App to check the microphone source. Unsubscribing, disconnecting or removing the device stops capture and invalidates queued playback.

## Verify DP 63 and audio frames {#record-control}

DP 63 controls recording. Hey Tuya can also control capture through `0x0094`. Microphone data travels up on `0x0091` and playback data arrives on `0x0093`. Stopping capture leaves playback to its own queue and idle timer.

A three-character start command encodes command, recording profile and use case. The second digit selects 32 kbps (`0`), 16 kbps (`1`) or stereo (`2`, reported as a failure on this single microphone). The third digit accepts `0`, `1`, `3` and `4`. The table uses `1` for recording. Use `3` for phone and earphone translation (`013`) or `4` for call translation (`014`). Write validation rejects dual-ear type `2`.

At the default INFO level, filter the serial monitor for `ble_only: DP` to see writes, queries and reports. The single-character stop command logs `DP write accepted id=63 type=STRING len=1 value="3"`. Look for the recording result under `DP report queued id=63`. The BLE transport accepted the report at this point. Verify delivery in the App.

The App writes string DP 63 (`record_control`) via `0x0027`. The write ACK confirms receipt. For start and resume, the device reports success via `0x8006` after encoding the first frame. A final digit of `1` indicates failure, for example when the microphone is unavailable or the App requests stereo.

| Action | App write | Success report | Audio frame |
| --- | --- | --- | --- |
| Start at 16 kbps | `011` | `0110` | 40 bytes |
| Start at 32 kbps | `001` | `0010` | 80 bytes |
| Pause | `1` | `1000` | Capture stops |
| Resume | `211` | `2110` | Previous settings |
| Stop | `3` | `3000` | Stop capture and discard unsent frames |
| Keepalive | `4` | `4000` | Preserve capture state |

End recording in the App while keeping BLE connected. Look for `record_control response: 3000`. The monitor logs `Voice turn end` when capture stops, either at pause or on a direct stop. No new `Voice TX 0x0091` logs should appear. A Packet already in progress can finish. A subsequent `211` returns `2111`. Only a new start reopens the microphone, with sequence zero.

## Downlink and playback queue {#playback}

The `voice_data` callback borrows Opus data. The example copies each `0x0093` packet into a queue. A playback task decodes it to 16 kHz mono PCM for the ES8311. The low four bits of `Flag` carry `format`, which uses different codes from the DP 63 recording profile.

| `format` | 20 ms CBR Opus frames | Split for 160 bytes |
| --- | --- | --- |
| `0` | Default packed format with inferred frame size | Try 4 × 40 first, then 2 × 80 |
| `1` | 32 kbps, 80 bytes | 2 × 80 |
| `2` | 16 kbps, 40 bytes | 4 × 40 |

For format 0, `opus_chunk_len()` in `microphone.c` compares the upper six bits of the first byte at candidate frame boundaries. For lengths above 40 divisible by 40, it falls back to 40 bytes if neither spacing matches. Other lengths go to the decoder intact. For `Opus decode failed`, check `fmt`, `len` and `chunk` in the first packet log.

- **Acceptance**. The example queues up to 24 packets of 1–480 bytes each. If full, it tries to reclaim one stale head entry and enqueue again. On failure it logs `Playback queue full` and rejects the packet. A successful [protocol reply](../../reference/tuya-ble.md#voice) confirms queue acceptance. Playback happens later.
- **End of playback**. After waiting 250 ms for another packet, the playback task disables the amplifier and mutes the output. Unsubscribe, disconnect and Unbind invalidate old entries. Recording commands and audio stay out of NVS.

## AI earphone DPs {#dps}

The example initializes the read-only battery levels for the left earbud, right earbud and charging case (DPs 2, 3 and 4) to 100% and Bluetooth status (DP 33) to `connected`. These are demonstration values supplied by the firmware. The recording controller handles DP 63 separately. The local registry validates the other writable DPs and holds their current values.

| DP | Access | Values |
| --- | --- | --- |
| 1 | Read/write | `interrupt`, `drop`, `off` |
| 2, 3, 4 | Read-only | 0–100 |
| 5, 11, 45 | Read/write | 0–100 |
| 6 | Read/write | `last`, `next` |
| 7, 12, 25, 42, 44, 46 | Read/write | Boolean |
| 8 | Read/write | `noise_cancellation`, `transparency`, `off` |
| 9 | Read/write | `commuting`, `indoor`, `outdoor`, `noise_set` |
| 10 | Read/write | `transparency`, `vocal`, `trn_set` |
| 17 | Read/write | `mode_1` through `mode_8` |
| 18, 43, 65, 66, 86, 101 | Read/write | RAW bytes |
| 19, 20, 21, 22, 23, 24 | Read/write | `down`, `up`, `next`, `previous`, `play`, `ambient_sound`, `voice_assistant` |
| 30 | Read/write | `mode_1`, `mode_2` |
| 31 | Read/write | 0–720 |
| 33 | Read/write | `disconnect`, `connecting`, `connected` |
| 62 | Read/write | `start`, `end` |
| 63 | Read/write | Recording control string. See the [command table](#record-control). |

## Host protocol tests {#host-tests}

Run the [BLE host tests](../../reference/tuya-ble.md#verification) without a board to verify recording control and voice downlink callbacks.
