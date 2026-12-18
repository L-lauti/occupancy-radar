# net: Wi-Fi en modo estación con reconexión. backoff.c no depende de ESP-IDF, así que tests/host
# también lo compila en la PC.
idf_component_register(
    SRCS "backoff.c" "net.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common freertos
    PRIV_REQUIRES esp_event esp_netif esp_timer esp_wifi log
)
