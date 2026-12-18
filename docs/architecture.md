# Arquitectura

> Documento vivo: lo que está construido hasta ahora. Las secciones marcadas como *(planificado)* describen fases posteriores del [ROADMAP.md](../ROADMAP.md); el diseño objetivo completo está en [design.md](design.md).

## Sistema

```
LD2450 --UART1 256000 8N1--> nodo radar ESP32-C3 --MQTT sobre mTLS (8883)--> Raspberry Pi 4B
                             radar_rx -> occupancy -> publisher              mosquitto | redis | ingest | api
                             cola de eventos en LittleFS                     dashboard, flota, archivos OTA
```

## Firmware del nodo radar

### Hoy (fase 0)

`firmware/radar-node/main/main.c` arranca, imprime un banner de identidad y escribe un latido periódico en el log. Consola: el USB-Serial-JTAG integrado, que deja libres las dos UART.

Log de arranque, con pares `clave=valor` en cada línea para que las herramientas puedan parsearlo:

```
boot device_id=occ-a1b2c3 fw=v0.1.0 idf=v5.5.7 reset=power_on partition=ota_0
chip esp32c3 rev v0.4, 1 core(s), wifi ble emb_flash, flash 4 MB
heap free=... min_free=...
alive uptime_s=10 heap_free=... heap_min_free=...     (cada CONFIG_RADAR_NODE_HEARTBEAT_PERIOD_S)
```

- `device_id`: `occ-` más los últimos 3 bytes de la MAC de la estación Wi-Fi, en hexadecimal y en minúsculas (`components/devcfg/device_id.c`). También es el client id de MQTT y el CN del certificado.
- `fw`: `git describe` del build (`v0.1.0`, o `v0.1.0-3-gabc1234` entre tags).
- `reset`: el motivo del último reinicio (`power_on`, `usb`, `panic`, `task_wdt`, `brownout`...), tomado de `esp_reset_reason()`.

Las claves y los valores del log quedan en inglés a propósito: los leen herramientas y no dependen del idioma de la documentación.

### Tareas *(planificado)*

`radar_rx` (cola de eventos del driver UART) → `occupancy` → `publisher`, conectadas por colas de FreeRTOS. Watchdog de tareas habilitado; nada bloqueante en los callbacks.

### Componentes

Ver [components/README.md](../components/README.md).

## Mapa de la flash

4 MB: dos slots OTA de 1792 KB, NVS para la configuración, una partición NVS aparte para los certificados, una partición `nvs_keys` reservada, un core dump de 64 KB y una cola de eventos LittleFS de 320 KB. Detalle y justificación: [ADR 0002](decisions/0002-flash-partition-layout.md).

## Build y versiones

- ESP-IDF v5.5.7, fijado en el CI ([ADR 0001](decisions/0001-esp-idf-over-arduino.md)).
- `sdkconfig` se genera a partir de `sdkconfig.defaults` y no se commitea.
- Los tags de release siguen `vMAJOR.MINOR.PATCH`; el firmware informa el tag mediante `git describe`.
