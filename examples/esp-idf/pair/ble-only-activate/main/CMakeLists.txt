idf_component_register(
    SRCS "main.c" "../../common/tuya_ble_nimble.c"
         "../../../../common/ble-only-activate/ble_only_persistence.c"
         "../../../../common/ble-only-activate/ble_only_reports.c"
    INCLUDE_DIRS "../../common"
    REQUIRES bt agentic_kit
    PRIV_INCLUDE_DIRS "../../../../common/ble-only-activate"
    PRIV_REQUIRES nvs_flash esp_event esp_netif esp_wifi esp_timer
)
