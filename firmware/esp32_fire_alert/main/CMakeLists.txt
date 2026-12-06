idf_component_register(
    SRCS "main.c" "dht11.c"
    INCLUDE_DIRS "."
    REQUIRES driver esp_adc esp_event esp_http_client esp_netif esp_rom esp_timer esp_wifi mbedtls nvs_flash
)
