idf_component_register(
    SRCS "main.c"
    PRIV_REQUIRES agentic_kit esp_event esp_netif esp_wifi json mbedtls nvs_flash wifi_provisioning
)
