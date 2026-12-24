#include "ble_only_activation.h"

void app_main(void)
{
    /* A single-mode device can bind, reconnect and unbind without a schema. */
    static ble_only_persistence_t activation;
    ble_only_start(&activation, (tuya_ble_prov_cfg_ext_t){0}, NULL);
}
