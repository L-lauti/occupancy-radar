# mqtt_link: conexión con el broker. mqtt_msg.c (topics y payloads del contrato) solo depende de cJSON,
# así que tests/host también lo compila en la PC.
idf_component_register(
    SRCS "mqtt_msg.c" "mqtt_link.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common freertos
    PRIV_REQUIRES esp_event esp_netif esp_timer json log mqtt net
)
