# Diseño

Diseño objetivo de todas las fases del [roadmap](../ROADMAP.md). Lo que ya está construido se describe en [architecture.md](architecture.md).

## Resumen

Contador de ocupación IoT de código abierto, basado en un radar mmWave HLK-LD2450 de 24 GHz y un ESP32-C3 Super Mini, con un backend propio en una Raspberry Pi 4B.

El dispositivo cuenta personas (hasta 3 objetivos simultáneos, el límite de hardware del radar), envía telemetría y eventos por MQTT con TLS mutuo, sobrevive a cortes de red sin perder eventos y se gestiona de forma remota como una pequeña flota: aprovisionamiento, diagnóstico, configuración remota y actualizaciones OTA firmadas con rollback.

El proyecto es autónomo: no usa Home Assistant ni ESPHome.

## Hardware

| Componente | Notas |
|---|---|
| ESP32-C3 Super Mini | RISC-V de un núcleo, 400 KB de SRAM, 4 MB de flash, Wi-Fi 4 + BLE 5, sin PSRAM. Consola por el USB-Serial-JTAG integrado. |
| HLK-LD2450 | Alimentación de 5 V, lógica UART de 3,3 V, 256000 baudios 8N1, hasta 3 objetivos, 10 tramas/s. |
| Raspberry Pi 4B 4 GB | Servidor del backend. También sirve como simulador de tramas por su UART de 3,3 V (GPIO14 TX / GPIO15 RX). |
| ESP32-WROOM-32 (placa de pruebas) | ESP32 clásico revisión v1.0, 4 MB de flash. Sirve para probar Wi-Fi, MQTT y OTA sin el radar ([más abajo](#placa-de-pruebas-esp32-sin-radar)). No es el nodo. |

Gabinete: "LD2450 presence radar ESP32-C3 case (corner mount)" de MakerWorld. Imprimir la revisión con agujeros de ventilación traseros. Los cables van soldados directamente a los pads del C3.

### Conexiones (nodo radar)

| LD2450 | ESP32-C3 Super Mini |
|---|---|
| 5V | 5V (VBUS del USB) |
| GND | GND |
| TX | GPIO20 (RX de UART1) |
| RX | GPIO21 (TX de UART1) |

- Los pines son opciones de Kconfig; la tabla muestra los valores por defecto.
- Evitar los pines de strapping GPIO2, GPIO8 y GPIO9 (GPIO8 además maneja el LED de la placa).
- GPIO20/21 son los pines por defecto de UART0, así que los mensajes de arranque de la ROM pueden llegar al RX del radar durante el boot. El radar debería ignorarlos; queda por confirmar en las pruebas.

### Problemas conocidos

- Algunos lotes del ESP32-C3 Super Mini tienen Wi-Fi inestable con la potencia de transmisión por defecto. La potencia máxima es una opción de Kconfig y el RSSI queda en el log.
- Sin PSRAM: hay que cuidar el heap. Una sesión TLS consume decenas de KB. El heap libre mínimo se reporta en el diagnóstico.
- Temperatura: el sensor de temperatura interno se reporta en el diagnóstico.

## Notas sobre el protocolo del LD2450

Lo que sigue está contrastado con el PDF oficial del protocolo serie de Hi-Link (V1.03) y con dos implementaciones independientes que funcionan con el radar: el componente `ld2450` de ESPHome y el crate de Rust `ld2450-proto` 0.2.0. Falta compararlo con el radar real; lo que todavía es dudoso está marcado.

- Trama de reporte, 30 bytes: encabezado `AA FF 03 00`, tres objetivos de 8 bytes, cierre `55 CC`. **No tiene checksum.**
- Cada objetivo, en little-endian: x (mm), y (mm), velocidad (cm/s), resolución de distancia (uint16, mm).
- Particularidad del signo en x, y y velocidad: con el MSB en 1 el valor es positivo, con el MSB en 0 es negativo; la magnitud es `raw & 0x7FFF`. Ejemplo de ESPHome: `0E 03 B1 86 10 00 40 01` es x = −782 mm, y = 1713 mm, velocidad = −16 cm/s, resolución = 320 mm.
- Un objetivo con x = 0 e y = 0 es un lugar vacío.
- El radar manda 10 tramas por segundo. El PDF no dice qué signo de la velocidad corresponde a acercarse: queda por confirmar con el radar.
- Trama de comando: encabezado `FD FC FB FA`, longitud uint16 (palabra de comando + valor), palabra de comando uint16, valor, cierre `04 03 02 01`.
- ACK: misma forma; la palabra de comando es `command | 0x0100` y después viene un estado uint16 (0 = aceptado) y los datos de respuesta. La versión de firmware llega como tipo uint16, versión mayor uint16 y menor uint32, y se muestra como ESPHome: `2.04.23022511`. Habilitar configuración responde además la versión del protocolo (0x0001) y el tamaño del buffer (0x0040).
- Comandos: habilitar configuración `0x00FF` (valor 1), terminar configuración `0x00FE`, un solo objetivo `0x0080`, varios objetivos `0x0090`, consultar modo de seguimiento `0x0091`, versión de firmware `0x00A0`, configurar baudios `0x00A1` (índice: 5 = 115200, 7 = 256000), reset de fábrica `0x00A2`, reinicio `0x00A3`, Bluetooth `0x00A4` (valor 1 encendido, 0 apagado), MAC `0x00A5`, consultar filtro de zonas `0x00C1`, configurar filtro de zonas `0x00C2` (26 bytes). Todos los valores son uint16 little-endian.
- Los comandos van entre "habilitar configuración" y "terminar configuración": según el PDF, cualquier otro comando que no venga después de habilitar la configuración es inválido, y al terminarla el radar vuelve al modo de trabajo. Eso sugiere que mientras tanto no manda reportes, pero el PDF no lo dice; la tarea del firmware los procesa igual.
- Los cambios de Bluetooth y de baudios se guardan aunque se corte la luz y, como el reset de fábrica, toman efecto recién al reiniciar el radar (lo dice el PDF, y ESPHome lo reinicia después de cada uno). El filtro de zonas también se guarda, pero se aplica enseguida.
- La respuesta de la MAC no está clara: el texto del PDF dice un byte de tipo (0x00) y 3 bytes de MAC, pero el ejemplo trae largo 10, o sea 6 bytes de MAC. El firmware no la usa y el simulador la acepta sin datos; queda por ver con el radar.
- Seguridad: el Bluetooth del radar se desactiva durante el aprovisionamiento, porque con él cualquiera cerca puede reconfigurarlo con la app del fabricante.

### Consecuencia de no tener checksum

El parser descarta las tramas con el cierre o el largo mal y se resincroniza, pero un bit cambiado dentro de una trama con el encabezado y el cierre correctos pasa como dato válido. La captura del simulador `tests/fixtures/ld2450/sim-ghost-corrupt.bin` lo muestra: en un lugar vacío (todo en cero) cambia el bit 13 de y, y aparece un objetivo en x = 0, y = −8192 mm, detrás del radar y más lejos que su alcance (unos 6 m según el fabricante). Por eso el componente `occupancy` (fase 3) tiene que filtrar posiciones y velocidades imposibles y saltos entre tramas, en lugar de confiar en cada trama.

## Vista general del sistema

```
LD2450 --UART--> nodo radar ESP32-C3 --MQTT/mTLS--> Raspberry Pi 4B (Docker Compose)
                 (cola de eventos en LittleFS)      mosquitto | redis | ingest | api + dashboard + OTA
```

## Estructura del repositorio

```
firmware/
  radar-node/        app ESP-IDF para el ESP32-C3
components/          componentes ESP-IDF compartidos
  ld2450/            parser + armado de comandos, sin dependencias de ESP-IDF (se prueba en la PC)
  occupancy/         filtrado, antirrebote, zonas, conteo (lógica pura)
  event_queue/       cola de eventos persistente en LittleFS
  net/               Wi-Fi, reconexión con backoff, aprovisionamiento
  mqtt_link/         cliente esp-mqtt, TLS, LWT, esquema de topics
  ota/               OTA por HTTPS, control del encabezado, sha256 y firma, autotest para el rollback
  diag/              recolección de diagnóstico
  devcfg/            identidad del dispositivo, configuración en NVS, configuración remota con versión
server/              docker-compose.yml, mosquitto/, backend/ (ingest y api), pi/
tools/               virtual_device/, provision/, firmware/, sim/, capture/, faults/
tests/               tests unitarios en la PC y tests de integración
docs/                arquitectura, diseño, mqtt-api, seguridad, tests, requisitos, decisions/ (ADRs)
```

## Diseño del firmware

- ESP-IDF v5.5.7, fijado en el CI (`.github/workflows/ci.yml`), en el README y en este archivo; se cambian juntos. C11. Los componentes exponen APIs pequeñas y fáciles de testear.
- Tareas: `radar` → `publisher` (que corre la lógica de `occupancy`), más `commands` y la tarea propia de esp-mqtt. Watchdog de tareas habilitado. Nada bloqueante dentro de los callbacks: el de MQTT solo valida el comando y lo encola.
- La tarea `radar` es la única que toca la UART1 y el parser: lee de a 64 bytes con un timeout de 50 ms, deja el último reporte en una cola de un elemento (`xQueueOverwrite`) que los demás leen sin bloquear, encola todos los reportes para la lógica de ocupación (16, un segundo y medio; si se llena se pierde el más viejo y se cuenta en `overruns`) y cuenta tramas válidas e inválidas, bytes descartados y silencios del radar (más de 2 s sin tramas). Al arrancar le pide la versión de firmware; si el radar no contesta, lo avisa en el log con los pines a revisar. Los pedidos de otras tareas (reiniciar el radar, apagar su Bluetooth) le llegan por una cola, así que nunca hay dos tareas escribiendo en la UART.
- La tarea `publisher` saca cada 100 ms los reportes encolados, los pasa por la [lógica de ocupación](#lógica-de-ocupación) con la hora en que llegaron y guarda sus eventos (`count_changed`, `zone_changed`, `line_crossed`) en la [cola persistente](#confiabilidad), desde donde los publica. También manda la telemetría (2 Hz), el diagnóstico (al conectarse y cada 30 s, junto con los contadores de la lógica en la consola) y los mensajes de log remotos, con un límite de 10 seguidos y uno cada 6 s.
- `seq` crece de a uno y sin saltos, también después de un reinicio: antes de usar uno se guarda el siguiente en NVS. Un hueco en los `seq` que guardó el servidor es un evento perdido.
- Red: Wi-Fi en modo estación con potencia máxima configurable (por defecto 8,5 dBm, ver [Problemas conocidos](#problemas-conocidos)). El Wi-Fi y la conexión con el broker reintentan con backoff exponencial y jitter (de 1 s a 60 s); MQTT reintenta enseguida cuando vuelve la IP y no lo intenta mientras no haya IP ([ver abajo](#mqtt-espera-la-ip)). El reloj se pone en hora por SNTP; hasta entonces los mensajes salen sin `ts`.
- Credenciales: el id, el broker, la CA, el certificado, la clave y el Wi-Fi se leen de la partición NVS `certs`, que graba [`tools/provision`](../tools/provision/README.md). Sin credenciales, el nodo sigue leyendo el radar y lo avisa en el log. En el primer arranque de cada aprovisionamiento apaga el Bluetooth del radar.
- Comandos: `reboot` guarda el id del comando en NVS, publica `status` offline con motivo `reboot` y confirma `done` después de reconectarse; `identify` hace parpadear el LED (GPIO8, configurable); `radar_reset` reinicia el radar por la UART; `ota` actualiza el firmware (ver [OTA](#ota)). Mientras dura una OTA, los demás comandos responden `failed`.
- Identidad del dispositivo: `device_id = "occ-" + últimos 3 bytes de la MAC, en hexadecimal`.
- Tabla de particiones para 4 MB: nvs, otadata, phy_init, ota_0, ota_1, una partición NVS dedicada a los certificados y una partición LittleFS para la cola de eventos. Tamaños y justificación en el [ADR 0002](decisions/0002-flash-partition-layout.md).

### MQTT espera la IP

> **Para explicar:** el nodo no intenta conectarse al broker hasta que el Wi-Fi tiene IP. Se encontró probando la placa de pruebas.

**Qué pasaba.** Al arrancar, el Wi-Fi tarda unos segundos en conectarse y conseguir IP, pero el cliente MQTT arrancaba enseguida. Sin IP no hay ruta hacia el broker, así que cada intento fallaba con `Host is unreachable`, y el backoff lo repetía tres o cuatro veces hasta que llegaba la IP. Se conectaba igual, pero el log quedaba lleno de errores que no eran problemas reales. Lo mismo pasaba cada vez que se caía el Wi-Fi.

**Qué cambió** (`components/mqtt_link/mqtt_link.c`):

1. `mqtt_link_start()` prepara el cliente, pero solo lo arranca si ya hay IP. Si no, el log dice `wait_ip=1` y lo arranca el evento de IP (`IP_EVENT_STA_GOT_IP`) cuando llega.
2. Si se corta la conexión y no hay IP, no se programan reintentos (`mqtt_wait_ip` en el log). Cuando vuelve la IP, se reconecta en el momento.
3. Con IP, todo sigue igual: si el broker no contesta, se reintenta con backoff y jitter.

**Por qué importa.** Ahora un error de conexión en el log siempre es un problema real: el broker caído, un certificado mal o un firewall. Además, el nodo no gasta intentos de TLS, que piden memoria, cuando ya se sabe que van a fallar. Un detalle: el arranque puede venir de dos lados a la vez (el arranque del firmware y el evento de IP), así que un flag atómico (`start_once()`) asegura que el cliente arranque una sola vez.

## Lógica de ocupación

> **Para explicar:** el radar dice qué ve en cada trama; la lógica decide cuántas personas hay. Está en `components/occupancy`, sin dependencias de ESP-IDF, y se prueba en la PC con escenarios grabados del simulador.

**Por qué no alcanza con contar objetivos.** El LD2450 pierde por unas tramas a una persona quieta o tapada por otra, ve reflejos en paredes y muebles de metal, y una trama con un bit cambiado (no tiene checksum) puede traer un objetivo imposible. Si se cuentan los objetivos de cada trama, el conteo parpadea.

**Cómo cuenta**, en cada trama (unas 10 por segundo):

1. **Filtrado.** Se descarta lo que el radar no puede ver (detrás, a más de 6,5 m, fuera de ±65° o a más de 5 m/s), lo que cae en una zona excluida y los objetivos trabados: a veces el radar sigue mandando, durante segundos, el último objetivo de alguien que salió por el costado, con la misma posición y velocidad en cada trama. Una persona de verdad, aunque esté quieta, siempre se mueve unos milímetros, así que un objetivo que se repite idéntico 3 s se ignora, aunque el radar lo cambie de lugar en el reporte.
2. **Seguimiento.** Cada objetivo se asigna a la persona seguida más cercana, si está a menos de 60 cm; la distancia crece 1,5 m por cada segundo que no se la ve, hasta 2,5 m, porque pudo seguir caminando. Primero se asignan las personas ya contadas, así un objetivo nuevo que aparece al lado no les roba la detección.
3. **Confirmación.** Un objetivo nuevo se cuenta después de verse 1 s, con huecos de hasta 0,5 s. Un fantasma de pocas tramas no llega.
4. **Espera.** Una persona contada que el radar deja de ver sigue contada 2,5 s, quieta en su último lugar.
5. **Relevo.** Si un objetivo nuevo se confirma mientras hay una persona contada que no se ve, ocupa su lugar en vez de sumar una más: casi siempre es la misma persona, que el radar volvió a encontrar en otro lado. Sin esto, el conteo sube y vuelve a bajar 2,5 s después.
6. **Asentamiento.** Un conteo nuevo tiene que sostenerse 300 ms para generar un evento.

**El punto que se muestra.** Con una persona quieta, el radar igual mueve su posición unos centímetros de una trama a otra, y bastante más si mueve un brazo; en el ESP32-C3 con el radar real, alguien sentado temblaba 6 cm de desvío y saltos de hasta 15 cm. Para la telemetría (el punto de la página), la posición de cada persona seguida se suaviza con un promedio exponencial de 300 ms y una zona muerta de 20 cm: el punto no se mueve hasta que la posición suavizada se aleja más que eso. Caminando, el punto va atrás de la persona, unos 50 cm a 1 m/s. El seguimiento, las zonas y la línea de paso usan la posición del radar, sin suavizar, así que el conteo no cambia. Lo que no se sigue (un reflejo excluido, un objetivo trabado) sale con la posición del radar.

La confirmación, la espera, el suavizado, la zona muerta y el tiempo de los objetivos trabados se cambian en el menuconfig (`Ocupacion`): una confirmación y una espera más altas dan menos parpadeos, pero más demora al entrar y al salir. Cada evento sale con la hora en que llegó la trama, no con la hora en que corrió la tarea.

**Zonas y línea de paso** (opcionales, `Ocupacion` → `Zonas y linea de paso` en el menuconfig; hasta 4 zonas y una línea, en mm desde el radar):

- `exclude=x1,y1,x2,y2`: lo que se detecta adentro se ignora. Sirve para un reflejo fijo o un ventilador.
- `area:nombre=x1,y1,x2,y2`: cuenta cuántas personas contadas hay adentro y manda `zone_changed`. Tiene histéresis: para entrar hay que estar adentro y para salir hay que alejarse 20 cm del borde, así alguien parado en el borde no la hace parpadear.
- `line=x1,y1,x2,y2`: cuenta entradas y salidas (`line_crossed`). Es una heurística: depende de que el radar siga a la persona de un lado de la línea al otro, con 20 cm de margen a cada lado. Rodear una punta no cuenta, y alguien que el radar pierde justo sobre la línea puede no contarse.

Si el texto tiene un error, el nodo lo avisa en el log y cuenta igual, sin zonas.

**Cómo se prueba.** `tools/sim --truth` graba, junto a las tramas, cuántas personas hay de verdad en cada una, sin contar los reflejos. `tests/host/test_occupancy.c` pasa cuatro escenarios grabados ([`tests/fixtures/occupancy/`](../tests/fixtures/occupancy/README.md)) por la lógica y los compara con esa verdad:

| Escenario | Tramas | Cambios reales | Eventos | Fuera de tiempo | Parpadeos |
|---|---|---|---|---|---|
| Sala vacía, tramas dañadas | 300 | 0 | 0 | 0 | 0 |
| 3 personas quietas, tramas dañadas | 600 | 0 | 1 (0 → 3 a los 1,3 s) | 0 | 0 |
| 10 minutos de gente que entra y sale; en el 3 % de las tramas el radar deja de ver a alguien hasta 1,5 s | 6000 | 63 | 53 | 37 (0,6 %) | 0 |
| Reflejo fijo con su zona excluida, tramas dañadas | 3000 | 26 | 21 | 0 | 0 |

- **Fuera de tiempo:** tramas en las que el conteo no coincide con ninguno de los valores reales de los últimos 3 s.
- **Parpadeo:** el conteo pasa a un valor que nunca fue real en ese rato y vuelve antes de 3 s.

Hay menos eventos que cambios reales porque, cuando alguien sale y otro entra en menos de un segundo, el conteo no llega a moverse. Se probaron otros valores. Con huecos de 1 s en la confirmación, las tramas fuera de tiempo del escenario con gente bajan de 37 a 15, pero un objetivo que aparece y desaparece se confirmaría con pocas detecciones, y habría que exigir un mínimo. Con 3 o 4 s de espera, el conteo tarda más de 3 s en bajar cuando alguien sale. Se dejaron los valores de arriba.

**Límite de hardware:** el radar sigue como máximo 3 objetivos, así que en ambientes con más de 3 personas el conteo queda por debajo del real. Está aclarado en el README.

## Esquema MQTT

Topics bajo `occ/v1/{device_id}/`:

| Topic | QoS | Retenido | Contenido |
|---|---|---|---|
| `status` | 1 | sí | `online` con versión, hardware y comandos que acepta / `offline` con el motivo (LWT) |
| `telemetry` | 0 | no | objetivos y conteo, con frecuencia limitada (2 Hz por defecto) |
| `events` | 1 | no | cambios de conteo y de zonas, con `seq` |
| `diag` | 1 | no | versión del firmware, uptime, motivo del último reset, RSSI, heap libre mínimo, temperatura, ocupación de la cola, eventos descartados |
| `log` | 1 | no | mensajes de log que valen la pena ver de forma remota |
| `config` | 1 | sí | configuración deseada (zonas, frecuencias), con `version` |
| `cmd` / `cmd/ack` | 1 | no | `reboot`, `ota`, `identify`, `radar_reset` y sus resultados |

Los payloads son JSON con `v` (versión del esquema), `ts` y `seq` cuando corresponde. Los nombres de topics y campos quedan en inglés porque son la interfaz entre el firmware y el backend. Referencia completa de los payloads: [mqtt-api.md](mqtt-api.md).

## Confiabilidad

La cola de eventos y sus límites están en el [ADR 0005](decisions/0005-cola-de-eventos.md).

- Los eventos llevan un `seq` que crece de a uno, sin saltos, y se persiste en NVS.
- Cada evento se guarda en LittleFS (partición `eventq`) antes de publicarse y sale de la cola recién cuando el broker lo confirma (PUBACK). Sin conexión se acumulan y, al volver, salen en orden, de a 8 sin esperar la confirmación de cada uno.
- Entran unos 1700 eventos. Con la cola llena se descarta el archivo más viejo (unos 36 eventos); los descartados se cuentan y se reportan en `diag`.
- Después de un corte de energía o de una reconexión pueden llegar eventos repetidos: el servidor los descarta por `(device_id, seq)`.
- La interrupción de la UART del radar está en IRAM, para no perder bytes mientras se borra un sector de la flash.
- Reconexión de Wi-Fi y MQTT con backoff exponencial y jitter.

## Seguridad

- TLS mutuo con un certificado por dispositivo, firmado por la CA del servidor al darlo de alta ([ADR 0003](decisions/0003-alta-de-dispositivos-con-certificado.md)). Las ACL del broker atan el CN de cada certificado a sus propios topics.
- Los certificados viven en una partición NVS dedicada (cifrada en la fase 6).
- OTA por HTTPS contra la CA local, con imágenes de la app firmadas (RSA-3072) y verificadas antes de instalarlas. Por ahora sin secure boot por hardware: `CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT`, sin eFuses ([ADR 0004](decisions/0004-firma-de-imagenes-sin-efuses.md)). Secure Boot V2 completo y cifrado de la flash llegan en la fase 6, en una placa de repuesto.
- Las claves de firma nunca salen de la máquina del dueño del proyecto y nunca entran al repositorio ni al CI.

## OTA

El contrato (comando, respuestas y textos) está en [mqtt-api.md](mqtt-api.md#actualización-de-firmware-ota). En el firmware:

1. El comando `ota` trae versión, URL, sha256 y tamaño. Antes de aceptarlo, el nodo controla que la versión sea distinta de la suya, que la URL sea `https://`, que el sha256 tenga 64 dígitos hexadecimales y que el tamaño entre en el slot libre. Guarda el id del comando, la versión pedida y la actual en la NVS (namespace `ota`) y responde `accepted`.
2. Una tarea aparte descarga con `esp_http_client`, verificando el certificado del servidor con la misma CA que usa para el broker. Lee primero los 112 bytes del encabezado y controla que la imagen sea una app para el mismo chip (el ESP32-C3 en el nodo), del proyecto `radar-node` y de la versión pedida. Solo entonces llama a `esp_ota_begin()`, que borra el slot.
3. Escribe con `esp_ota_write()`, calcula el sha256 de lo que llega y responde `in_progress` de a 10 % (de 10 a 90).
4. Al final compara el sha256 con el del comando y llama a `esp_ota_end()`, que valida la imagen y verifica su firma con la clave de la app que está corriendo ([ADR 0004](decisions/0004-firma-de-imagenes-sin-efuses.md)). Si algo falla, responde `failed` con el motivo, borra lo guardado y sigue con la versión actual.
5. Elige el slot nuevo para arrancar, responde `in_progress` 100, publica `status` offline con motivo `ota` y reinicia.
6. La versión nueva arranca a prueba (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`). Una tarea revisa cada segundo, durante un tiempo máximo, que haya Wi-Fi, broker y una cantidad de tramas válidas del radar. El tiempo y la cantidad se configuran en Kconfig, menú *Autotest de la OTA*: por defecto 120 s y 20 tramas, y con 0 tramas no se exige el radar, para una placa sin radar.
7. Si pasa, marca la versión como válida y responde `done`. Si no pasa, guarda qué faltó, avisa con un `in_progress` si hay broker y le pide al bootloader que vuelva a la versión anterior. Si la versión nueva se cuelga o se reinicia antes de terminar el autotest, el bootloader también vuelve atrás solo.
8. Al arrancar, `ota_boot()` compara lo guardado en la NVS con la versión que corre y con la última partición inválida, y arma la respuesta: `done`, "no pasó la autoverificación", "no arrancó bien" o "no quedó instalada" (por ejemplo, si se cortó la luz durante la descarga). La manda apenas se conecta al broker, y recién ahí borra lo guardado.

Se usa `esp_http_client` con `esp_ota_ops` en lugar de `esp_https_ota`. Con la API avanzada de `esp_https_ota` se podría hacer casi lo mismo, pero así el bucle queda a la vista y la descarga entera entra en unas 130 líneas: se controla el encabezado antes de borrar el slot, se calcula el sha256 contra el del comando y cada error tiene un texto claro para la página. Las decisiones que se pueden probar sin la placa (controles del pedido y del encabezado, pasos del avance, respuesta después de arrancar) están en `ota_check.c`, con tests en la PC.

Riesgos que hay que medir en la placa:

- Durante la descarga hay dos sesiones TLS abiertas a la vez, la de MQTT y la de HTTPS. Si falta memoria, la opción es `CONFIG_MBEDTLS_DYNAMIC_BUFFER`, que achica los buffers de mbedTLS a cambio de más trabajo para el heap. En la placa de pruebas (ESP32 clásico, que tiene más RAM que el C3) el heap libre bajó de unos 150 KB a 85 KB durante la descarga; en el C3 queda por medir.
- La verificación del nombre del servidor cuando la URL usa una IP: el certificado de la Pi tiene que traer esa IP entre sus nombres (`SERVER_HOSTS`, igual que para el broker).

## Backend (Raspberry Pi)

- Raspberry Pi OS Lite de 64 bits, Docker Compose.
- `mosquitto`: solo el puerto 8883, `require_certificate`, `use_identity_as_username`, archivo de ACL.
- `pki-init`: crea la CA y los certificados del servidor y los renueva antes de que venzan.
- `redis`: registro de dispositivos, último estado, streams de eventos, logs y alertas, comandos, usuarios.
- `ingest`: Python 3.11+, cliente MQTT con asyncio → Redis, deduplicación, alertas (dispositivo desconectado por LWT o porque dejó de mandar mensajes, temperatura alta, cola desbordada, heap bajo, comandos fallidos).
- `api`: FastAPI con una página en HTML/JS sin dependencias externas (actualizaciones en vivo con server-sent events): login, flota, alta y baja de dispositivos, comandos con su historial, logs, alertas, subida de firmware y OTA, archivos de firmware por HTTPS. La edición de la configuración llega en la fase 4.
- Calidad del código Python: ruff, pytest, type hints.

## Herramientas (Python)

- `tools/virtual_device`: nodo radar simulado que cumple el contrato MQTT, para desarrollar y probar el servidor sin hardware.
- `tools/provision`: grabar en la partición NVS `certs` el `.zip` que genera el alta y los datos del Wi-Fi; verifica antes que el id del alta sea el de la placa.
- `tools/firmware`: crear la clave de firma fuera del repositorio, firmar y verificar la imagen del build y grabar la primera app firmada en una placa nueva.
- `tools/sim`: generador de tramas del LD2450 con escenarios (de 0 a 3 personas caminando, objetivos fantasma, ruido, tramas corruptas y truncadas). Escribe en un puerto serie (UART de la Pi o adaptador USB-UART) o en un archivo.
- `tools/capture`: grabar tramas reales para reproducirlas en los tests.
- `tools/faults`: revisar en Redis que, después de una falla, no falte ni se repita ningún evento. Más adelante: detener el broker, cortar la red y una lista de verificación para el corte de energía durante una OTA.

## Tests

- Tests unitarios en la PC para `ld2450`, `occupancy` y la lógica de la cola (Unity con CMake directo). El parser en C y el de Python del simulador se comparan con la misma captura: tienen que encontrar exactamente las mismas tramas.
- pytest para el backend.
- Integración: simulador → dispositivo → broker → verificaciones en Redis.
- Pruebas de fallas con resultados registrados en `docs/testing.md`.

## CI (GitHub Actions)

- Build del firmware con una versión fija de ESP-IDF (esp32c3).
- Tests unitarios en la PC, ruff y pytest, build de Docker Compose.
- Escaneo de secretos (gitleaks).
- Con cada tag: adjuntar los binarios al release. La firma se hace localmente.

## Documentación

- README: presentación, video o GIF de demo, diagrama de arquitectura, inicio rápido, limitaciones.
- `docs/requirements.md` y `docs/riesgos.md`: IDs de requisitos, análisis de riesgos y trazabilidad a los tests.
- ADRs en `docs/decisions/` para las decisiones clave (ESP-IDF en lugar de Arduino, mTLS, Redis, diseño de la cola).
- Fuera de alcance, dicho con honestidad: Ethernet y LTE. El código de red pasa por `esp_netif`, así que más adelante se podría agregar una interfaz Ethernet.

## Compilar y flashear

ESP-IDF v5.5.7 corre de forma nativa en Windows (instalado con el ESP-IDF Installation Manager, EIM), Linux y macOS. En Windows se compila y se flashea por el puerto COM de la placa (USB-Serial-JTAG); no hace falta WSL ni usbipd. El CI compila en Linux dentro del contenedor `espressif/idf:v5.5.7`.

El build sale sin firmar. Para que una placa acepte OTA, la primera grabación se hace con la imagen firmada (`python -m tools.firmware flash`) y no con `idf.py flash` ([ADR 0004](decisions/0004-firma-de-imagenes-sin-efuses.md)).

### Placa de pruebas: ESP32 sin radar

Mientras no está el C3, un ESP32-WROOM-32 sirve para probar el camino de red de punta a punta: Wi-Fi, MQTT con TLS mutuo, comandos y OTA con su rollback. El perfil `firmware/radar-node/sdkconfig.esp32-pruebas` se suma a `sdkconfig.defaults` y compila en otra carpeta, sin tocar el build del nodo:

```sh
cd firmware/radar-node
idf.py -B build-esp32 -D IDF_TARGET=esp32 -D SDKCONFIG=build-esp32/sdkconfig \
  -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.esp32-pruebas" build
```

Qué cambia respecto del nodo:

- La consola va por la UART0 (el chip USB-serie de la placa), el radar por GPIO16/17 y el LED en GPIO2.
- El autotest de la OTA no exige tramas del radar. Para probar el rollback se compila otra imagen con `CONFIG_RADAR_NODE_OTA_SELFTEST_RADAR_FRAMES=20`: sin radar no pasa el autotest y la placa vuelve sola a la versión anterior.
- La potencia de Wi-Fi queda en 20 dBm; el límite de 8,5 dBm es por los problemas de algunos lotes del Super Mini.
- El ESP32 clásico no tiene sensor de temperatura, así que el diagnóstico manda `temp_c` en `null`.
- **Las imágenes no van firmadas.** En el ESP32 clásico, ESP-IDF solo permite verificar la firma RSA de la app con la revisión v3.0 o posterior del chip, y la placa de pruebas es v1.0. La firma ([ADR 0004](decisions/0004-firma-de-imagenes-sin-efuses.md)) se prueba en el C3.

La primera grabación se hace con esptool desde la carpeta del build (en el ESP32 clásico el bootloader va en 0x1000), después se aprovisiona con `--chip esp32` ([tools/provision](../tools/provision/README.md)) y desde ahí las versiones nuevas llegan por OTA desde la página:

```sh
cd build-esp32
python -m esptool --chip esp32 -p COM3 write-flash "@flash_args"
```

Para las OTA se sube `build-esp32/radar-node.bin`. El nodo rechaza una imagen con su misma versión, y la versión sale de `git describe`: para probar dos builds del mismo commit, se compila cada uno con su `-D PROJECT_VER=...`.
