---
title: AI earphones (judaytxe)
sidebar_label: AI earphones
---

# AI earphones (`judaytxe`)

Connect a Lichuang ESP32-S3 to the Tuya App. Test the switch and recording controls in the 35-DP schema, then stream ES7210 microphone audio to the App as Opus frames over BLE.

## Configure and flash {#setup}

This project includes [BLE-only Activation](../ble-only-activate.md). To configure it for the first time, activate ESP-IDF 5.5.2 and run these commands from the repository root.

```sh
git submodule update --init --recursive
cd examples/esp-idf/ble-only/ai-earphones
idf.py set-target esp32s3
idf.py menuconfig
```

Open **AI earphones (judaytxe)** and enter the [Device UUID and Device Auth Key](../../get-authkey.md) issued for the fixed product ID `judaytxe`. Each project has its own `sdkconfig`. Save and exit. For subsequent builds, run `idf.py build flash monitor` here. Repeating `set-target` creates a new configuration.

On ESP32-S3, `CONFIG_BLE_ONLY_AUDIO` is enabled by default. The ES7210 uses I2C1 address `0x41` with SDA and SCL on GPIO 1 and 2. I2S0 uses GPIO 38, 14, 13 and 12 for MCLK, BCLK, WS and DIN respectively. Disable this option to test ordinary DPs on boards with different wiring.

```sh
idf.py build
idf.py flash monitor
```

If the monitor shows `(unbound)`, enable Bluetooth and network access on the phone and add `AKBLE` in the Tuya App. If the monitor shows `Started BLE-only activation example (bound)`, reconnect instead. To reuse a binding, keep the same product ID, Device UUID and Auth Key and preserve NVS. See [troubleshooting](../ble-only-activate.md#troubleshooting) for busy ports or missing devices.

## Record in the App {#record}

1. Check for `ES7210 ready` at boot. Toggle boolean DP 7 and compare the panel and serial log. Ordinary DPs remain available if microphone initialization fails.
2. Select the BLE device in **Audio Input Settings** and start live recording in **AI Notes**. Look for `Voice turn start`, `record_control response` and increasing `Voice TX 0x0091` sequence numbers. The monitor logs every 50th frame, starting at zero.
3. Pause and resume. Verify that the sequence continues. End the recording and play it back in the App to check the microphone source. Unsubscribing, disconnecting or removing the device stops capture.

## Verify DP 63 and audio frames {#record-control}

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

The device encodes 16 kHz, 16-bit mono audio in 20 ms Opus frames and sends them via `0x0091`. Recording commands and audio are never saved in NVS. The example also supports [Hey Tuya voice control](../../reference/tuya-ble.md#voice) (`0x0094`).

## AI earphone DPs {#dps}

Queries include read-only DPs 2, 3 and 4 once measurements are available. The recording controller handles DP 63 separately. The local registry validates the other writable DPs and holds their current values.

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

Run these commands from the repository root to test the BLE protocol and example logic on the host. No board is required.

```sh
git submodule update --init --recursive
cmake -S . -B build -DAGENTIC_KIT_BUILD_TESTS=ON -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build build --target tuya_ble_test -j 4
ctest --test-dir build -R '^tuya_ble_test$' --output-on-failure --no-tests=error
```
