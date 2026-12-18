# ld2450: protocolo serie del HLK-LD2450 (parser, comandos, ACK). Lógica pura, sin dependencias de
# ESP-IDF: tests/host lo compila y lo prueba en la PC. El manejo de la UART está en la app.
idf_component_register(
    SRCS "ld2450.c"
    INCLUDE_DIRS "include"
)
