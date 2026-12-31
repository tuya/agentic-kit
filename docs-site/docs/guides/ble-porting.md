---
title: 移植 BLE 协议栈
sidebar_label: BLE 协议栈移植
---

# 移植 BLE 协议栈

把平台的广播、GATT 和定时器事件接到 `tuya_ble_prov_state_t`。以 `examples/esp-idf/pair/common/tuya_ble_nimble.c` 为对照，先在主机验证初始化，再连接目标板。使用现成 ESP-IDF 端口的产品可以直接[接入自定义产品](../tutorials/ble-only/custom-product.md)。

## 在主机初始化端口 {#host}

在 macOS 或 Linux 上初始化仓库子模块，准备 CMake 3.20 以上版本和已安装 `jsonschema`、`jinja2` 的 Python 3。以下命令从仓库根目录运行。创建 `ble-port/` 目录，将以下代码保存为 `ble-port/main.c`。示例使用模拟身份和单槽通知缓冲区。

```c
#include <stdio.h>
#include <string.h>
#include "iot_client.h"
#include "tuya_ble_prov.h"

static tuya_ble_prov_state_t state;
static uint8_t pending[TUYA_BLE_TX_BUF_SIZE];
static uint16_t pending_len;

static int notify(const uint8_t *data, uint16_t len, void *ctx)
{
    (void)ctx;
    if (pending_len) return TUYA_BLE_SEND_BUSY;
    if (len > sizeof(pending)) return -1;
    memcpy(pending, data, len);
    pending_len = len;
    return 0;
}

int main(void)
{
    const tuya_ble_prov_cfg_ext_t cfg = {
        .device_name = "AKBLE",
        .product_key = "testprod",
        .uuid = "0123456789abcdef",
        .auth_key = "0123456789abcdef0123456789abcdef",
        .send_fn = notify,
        .comm_ability = TUYA_BLE_COMM_ABILITY_BLE,
    };
    if (iot_init_default() != OPRT_OK) return 1;
    if (tuya_ble_prov_init(&state, &cfg) != 0) return 1;
    const uint8_t *adv, *rsp;
    uint8_t adv_len, rsp_len;
    tuya_ble_prov_get_adv_data(&state, &adv, &adv_len, &rsp, &rsp_len);
    if (!adv || !rsp || !adv_len || !rsp_len) return 1;
    if (tuya_ble_prov_set_gatt_payload(&state, 23 - 3) != 0) return 1;
    if (tuya_ble_prov_tick(&state, 0) < 0) return 1;
    tuya_ble_prov_close(&state);
    printf("adv=%u rsp=%u\n", (unsigned)adv_len, (unsigned)rsp_len);
    return 0;
}
```

将以下配置保存为 `ble-port/CMakeLists.txt`，再执行构建命令。

```cmake
cmake_minimum_required(VERSION 3.20)
project(ble_port C)
set(AGENTIC_KIT_BUILD_TESTS OFF CACHE BOOL "")
add_subdirectory("${KIT}" kit)
add_executable(ble_port main.c "${KIT}/modules/tuya-ble/test/tuya_ble_hal_host.c")
target_link_libraries(ble_port PRIVATE tuya_iot_client tuya_ble)
```

```sh
cmake -S ble-port -B ble-port/build -DKIT="$PWD" -DPython3_EXECUTABLE="$(command -v python3)"
cmake --build ble-port/build --target ble_port -j 4
./ble-port/build/ble_port
```

输出 `adv=23 rsp=31` 表示此配置已生成广播和扫描响应。该程序仅验证初始化、载荷预算、时钟和关闭。用[离线回环](../tutorials/ble-only-activate.md#posix-offline)验证扩展 Pairing 和重连，用[主机协议测试](../reference/tuya-ble.md#verification)验证忙重试和超时。

## 映射 GATT 事件 {#gatt}

目标板使用平台随机源替换主机 HAL，按[移植约定](../reference/tuya-ble.md#lifecycle)初始化。用设备授权替换模拟身份，接入[单模绑定回调](../reference/tuya-ble.md#单模绑定)。为每个连接保留独立状态，所有 SDK 操作串行投递到 BLE 所属上下文。

注册主服务 `0xFD50`。下表使用标准 UUID 字符串，NimBLE 的 `BLE_UUID128_INIT` 按相反字节顺序列出。

| 特征 | UUID | 平台操作 |
| --- | --- | --- |
| Write / Write Without Response | `00000001-0000-1001-8001-00805f9b07d0` | 将一次写入的缓冲链展平，检查长度为 1 到 `TUYA_BLE_RX_BUF_SIZE`，调用 `tuya_ble_prov_on_data()` |
| Notify | `00000002-0000-1001-8001-00805f9b07d0` | 跟踪订阅状态，在 `send_fn` 中把分片复制到协议栈 |
| Read | `00000003-0000-1001-8001-00805f9b07d0` | 调用 `tuya_ble_prov_get_read_payload()`，依次返回广播数据和扫描响应 |

## 驱动连接与任务 {#events}

1. 协议栈就绪后调用 `tuya_ble_prov_get_adv_data()`，分别设置广播和扫描响应，再启动可连接广播。新连接建立时调用 `tuya_ble_prov_close()` 清理旧会话，清除订阅标志并传入首次单调毫秒时间。
2. 初始通知预算为 20 字节。协商后将 ATT MTU 减 3，最大取 512，传给 `tuya_ble_prov_set_gatt_payload()`。检查返回值，避免把 MTU 当作可用载荷。
3. 将示例中的 `notify` 接到协议栈。未订阅或缓冲区忙时返回 `TUYA_BLE_SEND_BUSY`。已接受的分片返回 0。订阅开启或发送槽释放时，清空对应槽位并调度 `tuya_ble_prov_tx_ready()`。不要在发送回调内重入 SDK。
4. 定期调用 `tuya_ble_prov_tick()`。NimBLE 示例在已订阅且配置语音回调时每 10 ms 调度，其他情况为 100 ms。返回负值时终止连接。断开或主机复位时调用 `tuya_ble_prov_close()`，丢弃旧任务结果。恢复广播前重新读取广播数据。
5. BLE 回调将借用数据复制到有界队列，附带 `connection_generation`。硬件任务将结果和原编号送回 BLE 所属上下文，只对当前会话上报。队列满时拒绝请求。详见[跨任务 DP 处理](../reference/tuya-ble.md#integration)。

真机先用默认 MTU 绑定，再测试延迟订阅、分片中途断开和重连。确认旧连接的通知不会在新连接发出，且重连后可重新查询状态。
