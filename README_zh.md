# Tuya Agentic-kit

[English](README.md) | 中文

智能硬件接入 Tuya AI 平台的多模态端侧 SDK，支持语音对话、图片理解/生成、设备侧 MCP。

## 特性

- 语音/文本对话，低延迟
- 图片理解与生成
- 设备侧 MCP（Model Context Protocol）支持
- 设备数据点（DP）管理：schema 校验、本地缓存、批量上报、下行回调、状态持久化
- OTA 固件升级：云端协议（版本上报 / 升级检查 / 状态回报），下载与烧录由应用负责
- 芯片和操作系统无关：macOS、Linux、FreeRTOS (ESP32)、MIPS、ARM
- 全球化部署，支持多数据中心区域

## SDK 模块

| 模块 | 头文件 | 说明 |
|------|--------|------|
| RTC TCP Client | `tuya_ai.h` | tRTC(tuya自研RTC协议) TCP 实现，开源实现，PAL 可移植 |
| RTC Client | `stm_open.h` | tRTC(tuya自研RTC协议) UDP 实现，预编译静态库形式 |
| IoT Client | `iot_client.h`、`iot_dp.h`、`iot_ota.h` | 设备激活、MQTT 连接、会话令牌获取；数据点（DP）管理（schema 校验 / 缓存 / 上下行 / 持久化）；OTA 固件升级（云端协议） |
| Business Client | `tuya_biz_client.h`、`tuya_ai_role.h` | 设备侧云端业务 API：AI 角色查询、切换、编辑、删除，以及语言和音色查询；复用 IoT ATOP，PAL 可移植 |
| Tuya BLE | `tuya_ble_prov.h` | BLE 配网、单模绑定与本地控制 |

## 环境要求

| 工具 | 版本 | macOS | Linux (Debian/Ubuntu) |
|------|------|-------|----------------------|
| CMake | >= 3.20 | `brew install cmake` | `apt install cmake` |

Bundled 依赖（mbedTLS、cJSON、coreHTTP、coreMQTT）会自动编译，无需单独安装。

## 编译

```sh

git clone https://github.com/tuya/agentic-kit.git
cd agentic-kit

git submodule update --init --recursive

mkdir -p build && cd build
cmake .. && make
```

## 运行示例

编译 POSIX 平台示例（示例是独立工程，请使用单独的构建目录，避免与上面 SDK 构建的 `build/` 缓存冲突）：

```sh
cmake -S examples/posix -B build-examples
cmake --build build-examples
```

运行：

```sh
# 语音/文本聊天（RTC TCP Client）
./build-examples/text_chat_demo

# 设备扫码配网
./build-examples/scan_by_device_pair_demo

# App 扫码配网
./build-examples/scan_by_app_pair_demo

# 设备数据点（DP）管理
./build-examples/dp_management_demo

# OTA 固件升级（云端协议）
./build-examples/ota_demo
```

### BLE 单点示例

以下 ESP-IDF 工程均可独立编译。产品工程已包含绑定流程。

| 工程 | 产品 ID | 验证内容 |
| --- | --- | --- |
| [BLE 单点配网](examples/esp-idf/pair/pair-by-ble-only/README.md) | `9ss6zuxt`（可配置） | 绑定、重连、8 个 DP 面板控制和 `0x001D`/`0x0023` 数据透传回显 |
| [AI 耳机](examples/esp-idf/ble-only/ai-earphones/README.md) | `judaytxe` | 35 个 DP、ES7210 采集与 Opus 上行、ES8311 播放下行 Opus 音频 |
| [智能窗帘](examples/esp-idf/ble-only/curtain/README.md) | `b9pa4ubn` | 19 个 DP、开合指令和状态上报，电机驱动需自行接入 |

在主机上运行 `(cd build-examples && ./ble_only_activate)` 可离线验证绑定与重连。详见[BLE 单点配网教程](docs-site/docs/tutorials/ble-only-activate.md)。

## 版本与发布

SDK 版本定义在 `modules/iot-client/src/iot_internal.h` 的 `SDK_VERSION` 宏中，有两种状态（类似 maven 的 release / `-SNAPSHOT`）：

- `agentic-kit_X.Y.Z` — 已发布状态（该值对应 `vX.Y.Z` 标签）
- `agentic-kit_X.Y.Z-dev` — 开发周期状态

使用 `tools/bump_version` 在两种状态间切换：

```sh
tools/bump_version show                              # 查看当前版本与状态
tools/bump_version next [--major|--minor|--patch]    # 开始下一开发周期（默认 --patch）
tools/bump_version release                           # 发布：去掉 -dev 后缀
```

发布流程（脚本只改版本号，其余步骤手动完成）：

1. 运行 `tools/bump_version release`（发布前版本应为 `X.Y.Z-dev`）
2. 通过 GitLab MR 评审合并头文件和 `CHANGELOG.md` 改动
3. 从已验证的发布提交创建 `git tag -a vX.Y.Z`，并推送标签到 `origin`
4. 在 GitLab 上创建 Release，并手工同步指定发布标签到 GitHub
5. 通过新 MR 运行 `tools/bump_version next` 开始下一开发周期

完整流程见[开发规范（英文）](CONTRIBUTING.md#changelog-and-releases)。

## 参与开发

采用模式 A：GitHub PR 与 GitLab MR 均可贡献，统一在 GitLab 评审合并，再手工同步到 GitHub。
详见[开发规范（英文）](CONTRIBUTING.md)与[同步操作手册（英文）](docs/development/manual-contribution-sync.md)。
代码与构建约束见 [AGENTS.md](AGENTS.md)。

## 项目结构

```
modules/
  rtc-tcp-client/     # tRTC(tuya自研RTC协议) TCP 实现（开源）
  rtc-client/         # tRTC(tuya自研RTC协议) UDP 实现（预编译库）
  iot-client/         # 设备激活、MQTT、token、数据点（DP）管理
  tuya-ble/           # BLE 配网与本地控制
examples/
  posix/              # macOS/Linux 示例
  esp-idf/            # ESP32 示例
pal/                  # 平台抽象层
common/               # 公共工具代码
third_party/          # 第三方库
docs-site/            # 文档站点
```

## 许可证

本项目整体基于 [Apache License 2.0](LICENSE) 开源。

**例外**：`modules/rtc-client/` 模块**不开源**，其中的预编译静态库（`libstm.a`）及配套头文件为 Tuya Inc. 专有资产。客户可自由使用、复制、修改、合并、发布、分发该模块，包括嵌入到硬件产品中（无论是否结合 agentic-kit 使用），唯一限制是**不得对预编译库进行逆向工程、反编译或反汇编**。详见 [modules/rtc-client/LICENSE](modules/rtc-client/LICENSE)。
