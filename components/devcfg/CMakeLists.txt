# devcfg: por ahora, la identidad del dispositivo; configuración en NVS y remota desde la fase 4.
# device_id.c no depende de ESP-IDF, así que tests/host también lo compila en la PC.
idf_component_register(
    SRCS "device_id.c"
    INCLUDE_DIRS "include"
)
