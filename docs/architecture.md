# Arquitectura

> Documento vivo: lo que está construido hasta ahora. Las secciones marcadas como *(planificado)* describen fases posteriores del [ROADMAP.md](../ROADMAP.md); el diseño objetivo completo está en [design.md](design.md).

## Sistema

```
LD2450 --UART1 256000 8N1--> nodo radar ESP32-C3 --MQTT sobre mTLS (8883)--> Raspberry Pi 4B
                             radar_rx -> occupancy -> publisher              mosquitto | redis | ingest | api
                             cola de eventos en LittleFS                     página, flota, archivos OTA
                                                                                  ^
                             dispositivo virtual (Python, en la PC) --MQTT/mTLS---+
```

Mientras no haya un nodo real conectado, el servidor se desarrolla y se prueba con el [dispositivo virtual](../tools/virtual_device/README.md), que usa las mismas credenciales y el mismo [contrato MQTT](mqtt-api.md) que el firmware.

## Firmware del nodo radar

### Hoy (fase 3)

`firmware/radar-node/main/main.c` imprime un banner de identidad, arranca la tarea del radar y, si la partición `certs` tiene credenciales, el Wi-Fi, el reloj, MQTT, el publicador y los comandos. Después escribe un latido periódico en el log. Consola: el USB-Serial-JTAG integrado, que deja libres las dos UART.

Log de arranque, con pares `clave=valor` en cada línea para que las herramientas puedan parsearlo:

```
boot device_id=occ-a1b2c3 fw=v0.1.0 idf=v5.5.7 reset=power_on partition=ota_0
chip esp32c3 rev v0.4, 1 core(s), wifi ble emb_flash, flash 4 MB
heap free=... min_free=...
alive uptime_s=10 heap_free=... heap_min_free=... radar_count=1 radar_rate_hz=10.0 ... wifi=1 mqtt=1
                                                      (cada CONFIG_RADAR_NODE_HEARTBEAT_PERIOD_S)
```

- `device_id`: `occ-` más los últimos 3 bytes de la MAC de la estación Wi-Fi, en hexadecimal y en minúsculas (`components/devcfg/device_id.c`). También es el client id de MQTT y el CN del certificado.
- `fw`: `git describe` del build (`v0.1.0`, o `v0.1.0-3-gabc1234` entre tags).
- `reset`: el motivo del último reinicio (`power_on`, `usb`, `panic`, `task_wdt`, `brownout`...), tomado de `esp_reset_reason()`.

Las claves y los valores del log quedan en inglés a propósito: los leen herramientas y no dependen del idioma de la documentación.

### Tareas

```
UART1 --> radar --(cada reporte, cola de 16)--> publisher [occupancy] --> mqtt_link --> broker
            |  \--(último reporte)--> latido                ^
            ^                                               |
            +---- pedidos (reiniciar, Bluetooth) ---- commands <-- cmd (callback de esp-mqtt)
```

- `radar`: única dueña de la UART1 y del parser del LD2450. Encola cada reporte con la hora en que llegó.
- `publisher`: pasa cada reporte por la lógica de ocupación (`components/occupancy`, ver [design.md](design.md#lógica-de-ocupación)), guarda sus eventos (`count_changed`, `zone_changed`, `line_crossed`) en la cola persistente (`components/event_queue`, [ADR 0005](decisions/0005-cola-de-eventos.md)) y los publica desde ahí a medida que el broker confirma los anteriores. También publica la telemetría con el conteo y qué objetivos cuenta, el diagnóstico y el log remoto. Es la única que vacía la cola del log remoto.
- `commands`: ejecuta los comandos que el callback de MQTT validó y encoló, y contesta en `cmd/ack`.
- Core dump: si al arrancar hay uno en la partición `coredump`, `publisher` lo manda de a partes y lo borra cuando el broker confirmó todo ([ADR 0006](decisions/0006-core-dump-por-mqtt.md)).
- El Wi-Fi y MQTT reintentan con backoff desde timers de `esp_timer`, sin tareas propias.

La lógica de ocupación no es una tarea aparte: es código puro que corre dentro de `publisher`, así que no necesita locks. El `radar_count` del latido es lo que ve el radar en ese momento, sin pasar por la lógica. Watchdog de tareas habilitado; nada bloqueante en los callbacks.

### Componentes

Ver [components/README.md](../components/README.md).

## Servidor de la flota (fase 1)

Docker Compose en la Raspberry Pi. Cómo levantarlo y operarlo: [server/README.md](../server/README.md).

```
dispositivo --MQTT/mTLS 8883--> mosquitto --> ingest --> redis <-- api (HTTPS 443) <-- navegador
     ^                              ^                      |  canal "live"  |
     |                              +--- cmd (QoS 1) ------+----------------+
     +--- descarga del firmware: https://<pi>/fw/<sha256>.bin ------------- api
```

- **`pki-init`** corre una vez en cada `docker compose up`: crea la CA (EC P-256, 10 años) si no existe y emite o renueva los certificados del broker, de la página y de los clientes `ingest` y `api`. Todo queda en el volumen `pki`.
- **`mosquitto`** escucha solo en el 8883, exige certificado de cliente y usa su CN como usuario y como client id, así que nadie puede conectarse con el id de otro para echarlo. Las ACL limitan cada dispositivo a `occ/v1/{su id}/`; `ingest` solo lee y `api` solo publica comandos y borra el estado retenido de los dispositivos dados de baja.
- **`ingest`** se suscribe a todos los dispositivos con sesión persistente: si la ingesta se reinicia, el broker le guarda los mensajes con QoS 1 que llegaron mientras tanto. Valida cada mensaje, descarta los de dispositivos no dados de alta y los eventos repetidos (por `seq`), guarda en Redis, genera alertas y publica cada cambio en el canal `live` de Redis. Como el broker restaura el `status` retenido al reiniciarse, el estado en línea no depende solo del testamento: un dispositivo que no manda nada en 90 s pasa a desconectado (ver [`status`](mqtt-api.md#status)).
- **`api`** es FastAPI con uvicorn sobre HTTPS. Sirve la página (HTML, CSS y JS propios, sin CDN), la API bajo `/api`, un stream de server-sent events que reenvía el canal `live`, y las imágenes de firmware en `/fw/{sha256}.bin`. Los comandos los publica con una conexión MQTT corta por comando.

### Alta de dispositivos

La API (o `occ_server.cli add-device`) genera la clave y el certificado del dispositivo con la CA, lo registra en Redis y devuelve un `.zip` con las credenciales. La clave privada no se guarda en el servidor. Detalle y alternativas: [ADR 0003](decisions/0003-alta-de-dispositivos-con-certificado.md).

### Seguridad de la página

- Usuarios con contraseña hasheada con scrypt. El primer usuario se crea con un código de un solo uso que aparece en el log de `api`.
- Sesión en una cookie firmada, `Secure`, `HttpOnly` y `SameSite=Strict`, que vence a las 12 horas. Lleva una huella de la contraseña guardada: si se cambia la contraseña o se borra el usuario, las sesiones abiertas dejan de valer.
- Los pedidos que cambian algo necesitan el encabezado `X-Requested-With`, que un formulario de otro sitio no puede mandar.
- Content-Security-Policy estricta (solo recursos propios) y bloqueo por IP después de 10 intentos de login fallidos en 15 minutos.
- La descarga de firmware no pide sesión, porque la hace el dispositivo: el nombre del archivo es su sha256 y la imagen no tiene secretos.

### OTA

El servidor lee de la propia imagen de ESP-IDF (`esp_app_desc_t`) el proyecto, la versión y el chip, y solo ofrece a cada dispositivo imágenes de su proyecto y su chip. El comando `ota` lleva la URL, el sha256 y el tamaño; el dispositivo informa el avance con `cmd/ack` y el resultado final llega después del reinicio, cuando la versión nueva se confirma o el bootloader vuelve a la anterior. Secuencia completa: [mqtt-api.md](mqtt-api.md#actualización-de-firmware-ota).

## Mapa de la flash

4 MB: dos slots OTA de 1792 KB, NVS para la configuración, una partición NVS aparte para los certificados, una partición `nvs_keys` reservada, un core dump de 64 KB y una cola de eventos LittleFS de 320 KB. Detalle y justificación: [ADR 0002](decisions/0002-flash-partition-layout.md).

## Build y versiones

- ESP-IDF v5.5.7, fijado en el CI ([ADR 0001](decisions/0001-esp-idf-over-arduino.md)).
- `sdkconfig` se genera a partir de `sdkconfig.defaults` y no se commitea.
- Los tags de release siguen `vMAJOR.MINOR.PATCH`; el firmware informa el tag mediante `git describe`.
