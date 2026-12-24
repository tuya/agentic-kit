idf_component_register(
    # Keep the NimBLE HAL linked even with an empty device identity.
    WHOLE_ARCHIVE
    SRCS "main.c" "../../../pair/common/tuya_ble_nimble.c"
         "../../../pair/common/ble_only_activation.c"
         "../../../../common/ble-only/ble_only_persistence.c"
         "../../../../common/ble-only/ble_only_reports.c"
         "../../../../common/ble-only/ble_only_voice.c"
    PRIV_INCLUDE_DIRS "../../../pair/common" "../../../../common/ble-only"
                      "../../../components/agentic_kit/kit_opts"
    REQUIRES bt agentic_kit
    PRIV_REQUIRES nvs_flash esp_event esp_netif esp_wifi esp_timer esp_driver_i2c esp_driver_i2s
)

if(CONFIG_BLE_ONLY_AUDIO)
    target_sources(${COMPONENT_LIB} PRIVATE "microphone.c")
endif()
