---
title: 接入自定义纯 BLE 产品
sidebar_label: 接入自定义产品
---

# 接入自定义纯 BLE 产品

从[窗帘示例](./curtain.md)复用 NimBLE、绑定和本地 DP 注册表。以下示例假设 DP 1 是可读写的布尔开关，DP 2 是只读的 0–100 数值。请按自己的产品定义替换 ID、类型和范围。

## 准备工程和产品定义 {#project}

1. 在涂鸦 IoT 平台创建 BLE 单模产品，配置[功能点](../../guides/dp-basics.md)，按[设备授权流程](../../get-authkey.md)领取同一产品的 UUID 和 Auth Key。
2. [下载功能点调试文件](./extract-schema.md#download)，保存为仓库根目录的 `downloaded.json`。在 Bash 或 Zsh 中执行以下命令，使用新的同级目录以保留组件相对路径。

```sh
mkdir -p examples/esp-idf/ble-only/my-device
cp -R examples/esp-idf/ble-only/curtain/{CMakeLists.txt,sdkconfig.defaults,main} examples/esp-idf/ble-only/my-device/
python3 tools/extract_dp_schema.py downloaded.json examples/esp-idf/ble-only/my-device/main/product_schema.h
```

核对生成的 DPID 和类型。若缺少功能点，请查看[支持的 DP 数据类型](./extract-schema.md#supported-types)。工具不会覆盖已有文件，更新时先生成到新文件再对比。进入 `examples/esp-idf/ble-only/my-device/`。

- 将 `CMakeLists.txt` 中的项目名改成 `project(ble_only_my_device)`。
- 修改 `main/Kconfig.projbuild` 的菜单名和 `BLE_ONLY_PRODUCT_KEY` 的 `default` 值，填入实际产品 ID。保留 UUID 和 Auth Key 的配置项。
- 在 `main/main.c` 中用以下头文件和初始化替换 `curtain.h` 和原来的 `s_persistence`。省略 `initial_dp_state` 时使用 schema 默认值。

```c
#include "product_schema.h"

static ble_only_persistence_t s_persistence = {
    .schema = BLE_ONLY_PRODUCT_SCHEMA,
};
```

## 接入控制和反馈 {#control}

保留 `app_main()` 中的 `.dp_write = on_dp_write`、`.dp_query = on_dp_query` 和 `.dp_ctx = &s_persistence`，并将窗帘示例末尾的 `ble_only_start_unbound(&s_persistence, cfg, process_ble)` 替换为 `ble_only_start(&s_persistence, cfg, process_ble)` 以在重启后恢复绑定。`ble_only_start()` 将凭据存储、解绑和轮询接入 NimBLE，并用 `ble_only_persistence_t.schema` 初始化 IoT 客户端。`ble_only_*` 是示例辅助函数，实现在 `examples/common/ble-only/` 和 `examples/esp-idf/pair/common/`。

1. **写入**。保留 `ble_only_reports_apply_write()` 和成功后的 `ble_only_mark_dp_changed()`。整批通过校验后，用下方代码替换 `tuya_ble_dp_next()` 循环内的窗帘分支。先观察日志，再把开关目标值复制给驱动任务。ACK 表示命令已接受，硬件执行结果由状态 DP 报告。
2. **查询**。保留 `ble_only_reports_queue_query()`。空 ID 列表查询全部可用值，首次测量前跳过只读 DP 2。
3. **测量**。硬件任务通过队列交付读数。在 `process_ble()` 中确认 `s_persistence.client` 有效，取到新读数后调用 `ble_only_reports_set_status(&s_reports, s_persistence.client, 2, value)`。检查返回值，再由原有 `ble_only_reports_poll()` 发送。此辅助函数支持只读非负整数、枚举索引和位图。

```c
if (item.id == 1 && item.type == TUYA_BLE_DP_TYPE_BOOL) {
    ESP_LOGI("my_device", "Switch requested: %s", item.scalar.boolean ? "on" : "off");
}
```

## 验证绑定和持久化 {#verify}

在新工程中执行[首次配置](../ble-only-activate.md#configuration)，使用新菜单和匹配的授权。按[烧录与绑定步骤](../ble-only-activate.md#esp-idf-build)添加设备。应用通过 `ble_only_start()` 恢复 NVS 记录。固件中的 schema CRC 与保存记录匹配时恢复非 RAW 快照，变化时保留匹配的绑定凭据并重新初始化 DP。

| 操作 | 预期结果 |
| --- | --- |
| 打开 DP 1，查询后重启并重连 | 快照保存后，查询仍返回开。向 DP 2 写入时应拒绝整批 |
| 提交 DP 2 的测量值 75 | 面板收到 `0x8006`，查询返回 75。重启后等待新测量 |
| 测试存储写入失败后恢复 | 保持轮询，确认即使断连也会重试保存，再重启核对 |
| 连接时从 App 移除设备 | 应答前保存解绑标记。清理完成后重启显示 `(unbound)` |

可用[主机测试](../../reference/tuya-ble.md#verification)模拟快照写入失败和解绑恢复。更换 BLE 协议栈时参见[移植指南](../../guides/ble-porting.md)。
