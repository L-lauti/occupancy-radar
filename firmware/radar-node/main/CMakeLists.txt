idf_component_register(
    SRCS "main.c" "radar.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES devcfg ld2450 app_update esp_app_format esp_driver_uart esp_timer spi_flash
)
