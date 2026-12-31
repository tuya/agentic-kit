# Tuya Agentic-kit

English | [中文](README_zh.md)

Multimodal device-side SDK for connecting smart hardware to the Tuya AI platform. Supports voice chat, image understanding/generation, and device-side MCP.

## Features

- Voice/text conversation with low latency
- Image understanding and generation
- Device-side MCP (Model Context Protocol) support
- Device data point (DP) management: schema validation, local cache, batch reporting, downlink callbacks, state persistence
- OTA firmware upgrade: cloud protocol (version report / upgrade check / status report); download and flash owned by the application
- Platform and chip agnostic: macOS, Linux, FreeRTOS (ESP32), MIPS, ARM
- Global deployment with multiple data center regions

## SDK Modules

| Module | Header | Description |
|--------|--------|-------------|
| RTC TCP Client | `tuya_ai.h` | tRTC (Tuya RTC protocol), TCP implementation, fully open sourced with PAL portability |
| RTC Client | `stm_open.h` | tRTC (Tuya RTC protocol), UDP implementation, pre-compiled static library |
| IoT Client | `iot_client.h`, `iot_dp.h`, `iot_ota.h` | Device activation, MQTT, session token; Data Point (DP) management (schema validation / cache / up- & downlink / persistence); OTA firmware upgrade (cloud protocol) |
| Tuya BLE | `tuya_ble_prov.h` | BLE Provisioning, single-mode binding and Bound control |
| Business Client | `tuya_biz_client.h`, `tuya_ai_role.h` | Typed cloud business APIs: AI role queries, selection, editing and deletion, plus language/timbre queries; uses public IoT ATOP and PAL |

## Prerequisites

| Tool | Version | macOS | Linux (Debian/Ubuntu) |
|------|---------|-------|----------------------|
| CMake | >= 3.20 | `brew install cmake` | `apt install cmake` |

Bundled dependencies (mbedTLS, cJSON, coreHTTP, coreMQTT) are built automatically.

## Build

```sh
git clone https://github.com/tuya/agentic-kit.git
cd agentic-kit

git submodule update --init --recursive

mkdir -p build && cd build
cmake .. && make
```
## Run Examples

Build the posix examples (a standalone project — use a separate build directory so it does not clash with the SDK's `build/` cache above):

```sh
cmake -S examples/posix -B build-examples
cmake --build build-examples
```

Then run:

```sh
# Voice/text chat (RTC TCP Client)
./build-examples/text_chat_demo

# Device scan QR pairing
./build-examples/scan_by_device_pair_demo

# App scan QR pairing
./build-examples/scan_by_app_pair_demo

# Device data point (DP) management
./build-examples/dp_management_demo

# OTA firmware upgrade (cloud protocol)
./build-examples/ota_demo
```

### BLE single-point examples

Each ESP-IDF project builds independently. Both product examples include binding.

| Project | Product ID | What to verify |
| --- | --- | --- |
| [BLE Single-Point Provisioning](examples/esp-idf/pair/pair-by-ble-only/README.md) | `9ss6zuxt` (configurable) | Binding, reconnect, 8-DP panel control and `0x001D`/`0x0023` passthrough echo |
| [AI earphones](examples/esp-idf/ble-only/ai-earphones/README.md) | `judaytxe` | 35 DPs, ES7210 capture and Opus uplink, ES8311 playback of Opus downlink audio |
| [SmartCurtain](examples/esp-idf/ble-only/curtain/README.md) | `b9pa4ubn` | 19 DPs, curtain commands and status reports. Supply a motor driver for physical movement. |

On a host, run `(cd build-examples && ./ble_only_activate)` to verify binding and reconnect offline. See the [BLE Single-Point Provisioning tutorial](docs-site/i18n/en/docusaurus-plugin-content-docs/current/tutorials/ble-only-activate.md).

## Contributing

This repository accepts both GitHub PRs and GitLab MRs. Final review and merging happen in GitLab;
maintainers manually sync merged branches and release tags to GitHub. See the
[development guidelines](CONTRIBUTING.md) and
[manual sync runbook](docs/development/manual-contribution-sync.md).
Code and build constraints are documented in [AGENTS.md](AGENTS.md).

## Project Structure

```
modules/
  rtc-tcp-client/     # tRTC TCP implementation (open source)
  rtc-client/         # tRTC UDP implementation (pre-compiled libs)
  iot-client/         # Device activation, MQTT, token, Data Point (DP) management
  tuya-ble/           # BLE Provisioning and Bound control
examples/
  posix/              # macOS/Linux examples
  esp-idf/            # ESP32 examples
pal/                  # Platform Abstraction Layer
common/               # Shared utilities and logging
third_party/          # Bundled third-party libraries
docs-site/            # Documentation website
```

## License

This project is licensed under the [Apache License 2.0](LICENSE).

**Exception**: The `modules/rtc-client/` module is **not open source**. The pre-compiled static libraries (`libstm.a`) and accompanying header files are proprietary assets of Tuya Inc. Clients are free to use, copy, modify, merge, publish, and distribute this module, including embedding it in hardware products (whether or not combined with agentic-kit). The **sole restriction** is that clients may **not** reverse engineer, decompile, or disassemble the pre-compiled libraries. See [modules/rtc-client/LICENSE](modules/rtc-client/LICENSE) for details.
