---
title: Port a BLE stack
sidebar_label: BLE stack porting
---

# Port a BLE stack

Connect advertising, GATT and timer events to `tuya_ble_prov_state_t`. Use `examples/esp-idf/pair/common/tuya_ble_nimble.c` as a reference. Start on the host, then connect a board. If you already use the ESP-IDF port, go to [Integrate a custom product](../tutorials/ble-only/custom-product.md).

## Initialize the port on a host {#host}

On macOS or Linux, initialize the repository submodules and use CMake 3.20 or later and Python 3 with `jsonschema` and `jinja2` installed. Run the commands from the repository root. Create `ble-port/` and save this code as `ble-port/main.c`. It uses a synthetic identity and a single notification slot.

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

Save the configuration as `ble-port/CMakeLists.txt`, then run the build commands.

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

With this configuration, `adv=23 rsp=31` confirms advertising and scan response generation. This program checks initialization, payload sizing, timing and close. Run the [offline loopback](../tutorials/ble-only-activate.md#posix-offline) for extended Pairing and reconnect, then the [host tests](../reference/tuya-ble.md#verification) for backpressure and timeouts.

## Map GATT events {#gatt}

Replace the host HAL with platform entropy and follow the [port requirements](../reference/tuya-ble.md#lifecycle). Use the authorized device identity and install the [single-mode binding callbacks](../reference/tuya-ble.md#单模绑定). Keep separate state per connection and serialize SDK calls on the BLE owner.

Register primary service `0xFD50`. These are canonical UUIDs. NimBLE lists the bytes in reverse order in `BLE_UUID128_INIT`.

| Characteristic | UUID | Port action |
| --- | --- | --- |
| Write / Write Without Response | `00000001-0000-1001-8001-00805f9b07d0` | Flatten one write, check for 1 through `TUYA_BLE_RX_BUF_SIZE` bytes and call `tuya_ble_prov_on_data()` |
| Notify | `00000002-0000-1001-8001-00805f9b07d0` | Track subscriptions and copy fragments to the stack in `send_fn` |
| Read | `00000003-0000-1001-8001-00805f9b07d0` | Call `tuya_ble_prov_get_read_payload()` and append advertising data followed by the scan response |

## Drive the connection and tasks {#events}

1. When the stack is ready, call `tuya_ble_prov_get_adv_data()`, set the two payloads separately and start connectable advertising. On a new connection, call `tuya_ble_prov_close()` to clear the prior session, clear subscription state and supply the first monotonic tick in milliseconds.
2. Start with a 20-byte notification budget. After negotiation, subtract 3 from the ATT MTU, cap the result at 512 and pass it to `tuya_ble_prov_set_gatt_payload()`. Check the return code.
3. Connect `notify` to the stack. Return `TUYA_BLE_SEND_BUSY` when unsubscribed or out of space and 0 for an accepted fragment. Schedule `tuya_ble_prov_tx_ready()` on subscription or when a completed send frees its slot. Clear the completed slot first. Avoid reentry from the send callback.
4. Schedule `tuya_ble_prov_tick()` periodically. NimBLE uses 10 ms when subscribed with a voice callback and 100 ms otherwise. Terminate the link on a negative result. On disconnect or host reset, call `tuya_ble_prov_close()` and discard stale work. Fetch fresh payloads before advertising again.
5. Copy borrowed callback data into a bounded queue with `connection_generation`. Return hardware results with that generation to the BLE owner and report only for the current session. Reject requests when the queue is full. See [cross-task DP handling](../reference/tuya-ble.md#integration).

On hardware, bind at the default MTU, delay subscription, disconnect during fragmentation and reconnect. Verify that old notifications never reach the new connection and that fresh queries work.
