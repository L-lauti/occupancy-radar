idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES devcfg app_update esp_app_format esp_timer spi_flash
)
