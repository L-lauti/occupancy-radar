# ota: actualización de firmware por HTTPS con autotest y rollback. ota_check.c es lógica pura (sin ESP-IDF),
# así que tests/host también lo compila en la PC.
idf_component_register(
    SRCS "ota_check.c" "ota.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common mqtt_link
    PRIV_REQUIRES app_update esp_app_format esp_http_client esp_partition esp_timer freertos log mbedtls
                  nvs_flash
)
