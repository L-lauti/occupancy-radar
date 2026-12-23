# devcfg: la identidad del dispositivo y las credenciales de aprovisionamiento.
# device_id.c no depende de ESP-IDF, así que tests/host también lo compila en la PC.
idf_component_register(
    SRCS "device_id.c" "devcfg_creds.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES nvs_flash
)
