---
title: Integrate a custom BLE-only product
sidebar_label: Integrate a custom product
---

# Integrate a custom BLE-only product

Reuse NimBLE, binding and the local DP registry from the [curtain example](./curtain.md). This walkthrough assumes a writable boolean switch on DP 1 and a read-only measurement from 0 to 100 on DP 2. Substitute the IDs, types and ranges from your product.

## Prepare the project and schema {#project}

1. Create a single-mode BLE product on the Tuya IoT platform, define its [DPs](../../guides/dp-basics.md) and obtain the matching UUID and Auth Key through [device authorization](../../get-authkey.md).
2. [Download the function debugging file](./extract-schema.md#download) as `downloaded.json` in the repository root. Run these commands in Bash or Zsh. A new sibling directory keeps the component paths valid.

```sh
mkdir -p examples/esp-idf/ble-only/my-device
cp -R examples/esp-idf/ble-only/curtain/{CMakeLists.txt,sdkconfig.defaults,main} examples/esp-idf/ble-only/my-device/
python3 tools/extract_dp_schema.py downloaded.json examples/esp-idf/ble-only/my-device/main/product_schema.h
```

Check the generated IDs and types against the [supported DP types](./extract-schema.md#supported-types). The tool refuses to overwrite an existing file. Generate updates separately and compare them. Enter `examples/esp-idf/ble-only/my-device/`.

- Set `project(ble_only_my_device)` in `CMakeLists.txt`.
- In `main/Kconfig.projbuild`, change the menu name and set the `default` of `BLE_ONLY_PRODUCT_KEY` to your product ID. Keep the UUID and Auth Key fields.
- In `main/main.c`, replace the `curtain.h` include and the original `s_persistence` definition with the following. Omitting `initial_dp_state` uses the schema defaults.

```c
#include "product_schema.h"

static ble_only_persistence_t s_persistence = {
    .schema = BLE_ONLY_PRODUCT_SCHEMA,
};
```

## Connect control and feedback {#control}

Keep `.dp_write = on_dp_write`, `.dp_query = on_dp_query` and `.dp_ctx = &s_persistence` in `app_main()`, and replace `ble_only_start_unbound(&s_persistence, cfg, process_ble)` with `ble_only_start(&s_persistence, cfg, process_ble)` so the firmware restores its saved binding across reboots. The `ble_only_start()` helper connects credential storage, Unbind and polling to NimBLE and initializes the IoT client with the `ble_only_persistence_t.schema` schema. The `ble_only_*` helpers live in `examples/common/ble-only/` and `examples/esp-idf/pair/common/`.

1. **Writes**. Keep `ble_only_reports_apply_write()` and call `ble_only_mark_dp_changed()` on success. After the full batch passes validation, replace the curtain branches in the `tuya_ble_dp_next()` loop with the code below. Check the log first, then copy the requested switch state to the driver task. The ACK confirms acceptance. Report hardware outcomes through a status DP.
2. **Queries**. Keep `ble_only_reports_queue_query()`. An empty ID list requests all available values. Queries skip read-only DP 2 until the first measurement.
3. **Measurements**. Pass readings from the hardware task through a queue. In `process_ble()`, check `s_persistence.client` and call `ble_only_reports_set_status(&s_reports, s_persistence.client, 2, value)` for each new reading. Check the result and let the existing `ble_only_reports_poll()` send updates. The helper supports read-only nonnegative integers, enum indices and bitmaps.

```c
if (item.id == 1 && item.type == TUYA_BLE_DP_TYPE_BOOL) {
    ESP_LOGI("my_device", "Switch requested: %s", item.scalar.boolean ? "on" : "off");
}
```

## Verify binding and persistence {#verify}

Follow [first-time setup](../ble-only-activate.md#configuration) in your new project using its menu and matching credentials. [Flash and bind](../ble-only-activate.md#esp-idf-build). The `ble_only_start()` helper restores the NVS record. A matching firmware schema CRC restores the non-RAW snapshot. A changed CRC keeps matching binding credentials and reinitializes the DPs.

| Action | Expected result |
| --- | --- |
| Turn DP 1 on, query it and reboot after the snapshot is saved | Reconnect and query DP 1. It remains on. A write including DP 2 rejects the batch |
| Supply a reading of 75 for DP 2 | The panel receives `0x8006` and queries return 75. After reboot, wait for a fresh measurement |
| Restore storage after a simulated write failure | Keep polling and verify that saving retries even while disconnected. Reboot to check the result |
| Remove the connected device in the App | The device saves a removal marker before the ACK. After cleanup, reboot into `(unbound)` |

Use the [host tests](../../reference/tuya-ble.md#verification) to simulate snapshot failures and Unbind recovery. For another BLE stack, follow the [porting guide](../../guides/ble-porting.md).
