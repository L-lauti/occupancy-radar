idf_component_register(
    SRCS "main.c" "radar.c" "commands.c" "coredump.c" "led.c" "publisher.c" "remote_log.c" "sysinfo.c" "wallclock.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES devcfg event_queue ld2450 net mqtt_link occupancy ota app_update esp_app_format esp_driver_gpio esp_driver_tsens
                  esp_driver_uart esp_event esp_netif esp_partition esp_timer espcoredump mbedtls nvs_flash spi_flash
)
