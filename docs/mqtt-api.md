# Contrato MQTT

Interfaz entre los dispositivos y el servidor de la flota. La cumplen el firmware del nodo radar y el [dispositivo virtual](../tools/virtual_device/README.md); la valida `server/backend/occ_server/ingest.py`. Los nombres de topics y de campos quedan en inglés porque son la interfaz entre el firmware y el backend.

## Conexión

| | |
|---|---|
| Broker | mosquitto en la Raspberry Pi, puerto 8883. No hay puerto sin TLS. |
| TLS | 1.2 o superior, con certificado de cliente obligatorio (mTLS). El certificado del broker lo firma la CA del servidor, que viene en el `.zip` de alta como `ca.crt`. |
| Identidad | El CN del certificado del cliente es el ID del dispositivo (`occ-a1b2c3`), y es también su usuario en el broker (`use_identity_as_username`). No hay contraseñas. |
| Client ID | El ID del dispositivo. El broker lo reemplaza siempre por el CN (`use_username_as_clientid`), así que un dispositivo no puede usar el id de otro. |
| Keepalive | 30 s. |
| Testamento (LWT) | `occ/v1/{id}/status`, QoS 1, retenido: `{"v":1,"state":"offline","reason":"conn_lost"}` |

Las ACL del broker (`server/mosquitto/acl`) dejan que cada dispositivo publique y lea solo bajo su propio prefijo, así que ningún dispositivo puede ver los datos de otro ni hacerse pasar por él:

| El dispositivo publica | El dispositivo lee |
|---|---|
| `status`, `telemetry`, `events`, `diag`, `log`, `cmd/ack`, `coredump` | `cmd`, `config` |

## Reglas generales

- Todos los topics van bajo `occ/v1/{id}/`. El `v1` del topic y el campo `v` del payload cambian juntos si el contrato se rompe.
- Los payloads son JSON en UTF-8 y llevan `"v": 1`. El servidor descarta los mensajes con otro `v`, los que no son JSON y los de dispositivos que no están dados de alta. Si llegan mensajes de un ID desconocido, genera una alerta como máximo cada 10 minutos.
- `ts` es la hora del dispositivo en segundos Unix, con decimales. El nodo la pone en hora por SNTP al conectarse; hasta entonces no manda el campo, en lugar de mandar una hora de 1970. El servidor le agrega `rx`, la hora en que recibió el mensaje. La página ordena y grafica por `rx`, así que un reloj atrasado o un mensaje sin `ts` no desordena el historial.
- El servidor ignora los campos que no conoce y recorta los textos largos (por ejemplo, 512 caracteres en `log.msg`).

## Topics

| Topic | Sentido | QoS | Retenido | Cuándo |
|---|---|---|---|---|
| `status` | dispositivo → servidor | 1 | sí | al conectarse, antes de un reinicio planificado y como testamento |
| `telemetry` | dispositivo → servidor | 0 | no | 2 veces por segundo |
| `events` | dispositivo → servidor | 1 | no | cuando cambia el conteo, el de un área o alguien cruza la línea de paso |
| `diag` | dispositivo → servidor | 1 | no | cada 30 s |
| `log` | dispositivo → servidor | 1 | no | mensajes de log que valen la pena ver de forma remota |
| `cmd` | servidor → dispositivo | 1 | no | cuando alguien manda un comando desde la página |
| `cmd/ack` | dispositivo → servidor | 1 | no | cada cambio de estado de un comando |
| `coredump` | dispositivo → servidor | 1 | no | después de arrancar, si quedó guardado el core dump de una falla |
| `config` | servidor → dispositivo | 1 | sí | reservado para la configuración remota; hoy no se usa |

### `status`

Al conectarse:

```json
{"v": 1, "state": "online", "type": "radar-node", "fw": "0.2.0", "hw": "esp32c3",
 "sensor": "LD2450", "cmds": ["reboot", "identify", "radar_reset", "ota"]}
```

- `type`: el proyecto del firmware. Tiene que coincidir con el tipo con el que se dio de alta el dispositivo; si no, el servidor genera una alerta.
- `hw`: el chip. El servidor solo ofrece firmware compilado para ese chip.
- `cmds`: los comandos que el dispositivo sabe ejecutar. La página muestra solo esos, y el servidor rechaza los demás.

Antes de desconectarse a propósito:

```json
{"v": 1, "state": "offline", "reason": "ota"}
```

| `reason` | Significado | Nivel de la alerta |
|---|---|---|
| `reboot` | se reinicia porque se lo pidieron | información |
| `ota` | se reinicia para arrancar con el firmware nuevo | información |
| `shutdown` | se apaga | atención |
| `conn_lost` | el testamento: se cortó la conexión sin aviso | atención |
| `timeout` | lo pone el servidor, no el dispositivo: no llegó nada en 90 s | atención |

Volver a conectarse después de estar desconectado genera una alerta de información.

El testamento no alcanza en todos los casos. Si el broker se reinicia (por ejemplo, porque se apagó la Raspberry Pi) mientras un dispositivo está conectado, nadie publica su testamento, y el broker restaura el último `status` retenido, que dice `online`. Por eso el servidor usa `diag`, que llega cada 30 s, como latido:

- Si pasan 90 s sin ningún mensaje en vivo de un dispositivo en línea, lo da por desconectado con el motivo `timeout`, genera una alerta y deja de aceptarle comandos.
- Los mensajes retenidos que el broker repite al reconectarse no cuentan como señal de vida: solo sirven para conocer el estado de un dispositivo que el servidor todavía no vio nunca.
- Cuando vuelve a llegar cualquier mensaje en vivo del dispositivo, el servidor lo marca en línea otra vez.
- La API tampoco acepta comandos para un dispositivo en línea que no manda nada hace más de 90 s, aunque la ingesta todavía no lo haya marcado.

### `telemetry`

```json
{"v": 1, "ts": 1765990000.5, "count": 1,
 "targets": [{"x": -420, "y": 1830, "speed": 0, "res": 360, "counted": true},
             {"x": 1500, "y": 4200, "speed": 0, "res": 360, "counted": false}]}
```

Hasta 3 objetivos, el límite del LD2450. `x` (lateral) e `y` (hacia adelante) en mm desde el radar, `speed` en cm/s y `res`, la resolución de distancia en mm, tal como los entrega el radar después de decodificar el signo. La posición de un objetivo que la lógica de ocupación sigue va suavizada, para que el punto de la página no tiemble ([design.md](design.md#lógica-de-ocupación)); la de los demás es la del radar.

`count` no es la cantidad de objetivos: es el conteo de la lógica de ocupación ([design.md](design.md#lógica-de-ocupación)), el mismo que el último `count_changed`. Puede ser menor (un reflejo, alguien que recién aparece y todavía no se confirmó) o mayor (una persona quieta que el radar dejó de ver hace menos de 2,5 s). `counted` dice si ese objetivo es una de las personas contadas. Un firmware anterior a la fase 3 no lo manda, y el servidor lo guarda como `null`.

El servidor guarda solo la última telemetría de cada dispositivo, durante 30 s.

### `events`

```json
{"v": 1, "ts": 1765990003.0, "seq": 418, "type": "count_changed", "count": 3, "prev": 2}
{"v": 1, "ts": 1765990003.0, "seq": 419, "type": "zone_changed", "zone": "escritorio", "count": 1, "prev": 0}
{"v": 1, "ts": 1765990011.4, "seq": 420, "type": "line_crossed", "dir": "in"}
```

| `type` | Cuándo | Campos |
|---|---|---|
| `count_changed` | Cambió cuántas personas hay. | `count`, `prev` |
| `zone_changed` | Cambió cuántas personas hay en un área del menuconfig. | `zone` (su nombre), `count`, `prev` |
| `line_crossed` | Una persona contada cruzó la línea de paso. | `dir`: `in` o `out` |

Los tres los genera la lógica de ocupación, que pide que un cambio se sostenga 300 ms antes de mandarlo: un conteo que va y vuelve en una trama no genera eventos. Las áreas y la línea solo existen si se configuraron (`Ocupacion` en el menuconfig).

`seq` crece de a uno, sin saltos, y sobrevive a los reinicios: un hueco quiere decir que se perdió un evento. Con QoS 1 el broker puede entregar un evento más de una vez, y el nodo vuelve a mandar los que no le confirmaron después de reconectarse o de un corte de energía, así que el servidor descarta los repetidos por `(id, seq)` y recuerda los últimos 5000 de cada dispositivo. El historial de la página se arma con estos eventos.

Los eventos esperan en la cola persistente del nodo mientras no hay broker ([ADR 0005](decisions/0005-cola-de-eventos.md)) y llegan después, en orden: `ts` es la hora en que pasó y `rx` (lo agrega el servidor) la hora en que llegó.

### `diag`

```json
{"v": 1, "fw": "0.2.0", "uptime_s": 86400, "reset_reason": "sw", "rssi": -58,
 "heap_min": 152340, "temp_c": 41.2, "queue_len": 0, "dropped": 0}
```

| Campo | Significado | Alerta |
|---|---|---|
| `uptime_s` | segundos desde el último arranque | |
| `reset_reason` | motivo del último reinicio (`power_on`, `sw`, `panic`, `task_wdt`, `brownout`...) | |
| `rssi` | señal del Wi-Fi, dBm | |
| `heap_min` | heap libre mínimo desde el arranque, bytes | por debajo de 20 000; se normaliza en 30 000 |
| `temp_c` | temperatura interna del chip, °C; `null` si no se pudo leer o el chip no tiene sensor | desde 75; se normaliza en 70 |
| `queue_len` | eventos esperando en la cola persistente | |
| `dropped` | eventos perdidos desde el arranque: se llenó la cola o no se pudo escribir la flash | cada vez que aumenta |

Los umbrales tienen histéresis para que un valor que oscila en el borde no genere una alerta por mensaje.

### `log`

```json
{"v": 1, "ts": 1765990010.2, "level": "warning", "tag": "radar", "msg": "trama con cierre inválido, descartada"}
```

`level` es `debug`, `info`, `warning` o `error`. El servidor guarda los últimos 1000 de cada dispositivo. El nodo guarda hasta 8 mensajes en memoria mientras no tiene conexión y manda como mucho 10 seguidos y después uno cada 6 s. Los que no entran en la memoria se cuentan, y antes del siguiente mensaje se avisa con un `warning` («se descartaron N mensajes de log»). Todos se ven igual por el USB.

### `cmd`

```json
{"v": 1, "id": "c-9f1d2e4a7b3c", "cmd": "identify", "args": {}}
```

| `cmd` | `args` | Qué hace |
|---|---|---|
| `reboot` | | reinicia el dispositivo |
| `identify` | | hace parpadear el LED para encontrarlo físicamente |
| `radar_reset` | | reinicia el radar sin reiniciar el ESP32 |
| `ota` | `version`, `url`, `sha256`, `size` | actualiza el firmware (ver abajo) |
| `crash` | | solo en la compilación de pruebas (`CONFIG_RADAR_NODE_TEST_CRASH`): se cuelga a propósito, para probar el core dump |

El servidor manda un comando solo si el dispositivo está conectado y lo anuncia en `status.cmds`.

### `cmd/ack`

```json
{"v": 1, "id": "c-9f1d2e4a7b3c", "status": "in_progress", "progress": 54, "detail": "escribiendo en el otro slot"}
```

`status` es `accepted`, `in_progress`, `done` o `failed`; `progress` (0 a 100) y `detail` son opcionales. Un `failed` genera una alerta de atención con el `detail`, por ejemplo "occ-a1b2c3 no pudo actualizar el firmware: volvió a la 0.2.0".

### `coredump`

Cuando el nodo se cuelga (una excepción, un `abort()`, un `assert`, el watchdog), ESP-IDF guarda un core dump en formato ELF en la partición `coredump` (64 KB) antes de reiniciar. En el arranque siguiente el nodo lo manda por este topic, en dos clases de mensaje que se distinguen por sus campos.

Primero, el resumen:

```json
{"v": 1, "sha256": "9b1c...", "size": 18432, "fw": "0.4.0", "elf_sha256": "3c1f0a9be",
 "task": "commands", "pc": "0x400d5a3c", "addr": "0x00000000", "reason": "StoreProhibited",
 "backtrace": ["0x400d5a3c", "0x400d6b10", "0x400d8e44"], "backtrace_corrupted": false}
```

| Campo | Significado |
|---|---|
| `sha256` | del volcado entero; identifica la falla |
| `size` | bytes del volcado, hasta 128 KiB |
| `fw` | la versión que se colgó, si todavía está en uno de los slots; si no, `null` |
| `elf_sha256` | el comienzo (9 dígitos hex) del sha256 del ELF de esa compilación |
| `task` | la tarea que estaba corriendo |
| `pc` | la instrucción donde se colgó |
| `addr` | opcional: la dirección de memoria que causó la excepción |
| `reason` | opcional: el mensaje del `abort()` o del `assert`, o el nombre de la excepción (`StoreProhibited`, `Load access fault`...) |
| `backtrace`, `backtrace_corrupted` | opcionales, solo en los chips Xtensa: hasta 16 direcciones de la pila de llamadas y si la pila estaba dañada |

Después, el volcado en partes de hasta 512 bytes, en base64:

```json
{"v": 1, "sha256": "9b1c...", "off": 1024, "data": "f0VMRgEBAQAAAAAAAAAAAAQAXgABAAAA..."}
```

El nodo:

- Manda todo con QoS 1, con hasta 4 mensajes esperando la confirmación del broker al mismo tiempo, así no le ocupa la memoria ni la conexión a la telemetría.
- Borra la partición recién cuando el broker confirmó (PUBACK) el resumen y todas las partes. Si se corta la conexión o pasan 30 s sin confirmaciones, vuelve a mandar lo que falta. Si se reinicia antes de terminar, empieza otra vez en el arranque siguiente.
- Si el volcado está dañado (falla la verificación de ESP-IDF), no lo manda: avisa con un `log` de nivel `warning` y borra la partición.

El servidor:

- Acepta las partes en cualquier orden, antes o después del resumen, e ignora las repetidas. Lo que va juntando dura 24 h.
- Con el resumen genera enseguida una alerta de atención, por ejemplo "occ-a1b2c3 se reinició por una falla: StoreProhibited en la tarea commands (pc 0x400d5a3c).".
- Cuando llegó todo, arma el volcado y controla el sha256. Si no coincide, lo descarta y genera otra alerta. Si coincide, lo guarda y la página lo muestra en la tarjeta «Fallas» del dispositivo, desde donde se descarga.
- Ignora un volcado que ya tiene guardado: pasa si el nodo se reconecta antes de recibir las últimas confirmaciones y lo vuelve a mandar.

Para leer un volcado hace falta el ELF de la misma compilación. La página indica si coincide con un firmware subido, comparando `elf_sha256`. Desde la carpeta del proyecto, con ese build:

```sh
idf.py coredump-info --core occ-a1b2c3-coredump-0.4.0-20261218-153012.bin
```

## Actualización de firmware (OTA)

```json
{"v": 1, "id": "c-5be0a3c1d9f2", "cmd": "ota",
 "args": {"version": "0.3.0", "url": "https://192.168.1.25/fw/301e5e9c...bin",
          "sha256": "301e5e9c...", "size": 65536}}
```

Antes de mandarlo, el servidor comprueba que el proyecto de la imagen coincida con el `type` del dispositivo, que el chip coincida con `hw` y que la versión sea distinta de la que tiene. El proyecto, el chip y la versión los lee de la descripción de la app que trae la propia imagen de ESP-IDF.

El dispositivo:

1. Controla el pedido: la versión tiene que ser distinta de la suya, la URL `https://`, el sha256 de 64 dígitos hexadecimales y el tamaño tiene que entrar en el slot libre. Si no, responde `failed` ("el nodo ya tiene esa versión", "la imagen no entra en el slot OTA"). También responde `failed` si ya hay otra OTA en curso o si la versión actual todavía se está autoverificando.
2. Responde `accepted` ("descargando 0.3.0").
3. Descarga la imagen por HTTPS, verificando el certificado del servidor contra `ca.crt`. La URL no pide sesión: el nombre del archivo es su sha256 y la imagen no tiene secretos.
4. Antes de borrar el slot, lee el encabezado y controla que sea una app para su chip, de su proyecto y de la versión pedida. Si no, responde `failed` ("la imagen trae la versión 0.2.9 y se pidió la 0.3.0") y no toca nada.
5. La escribe en el slot OTA que no está usando y responde `in_progress` de a 10 % (de 10 a 90).
6. Comprueba el tamaño, el sha256 y la firma de la imagen. La firma tiene que ser de la misma clave que firmó la versión que está corriendo ([ADR 0004](decisions/0004-firma-de-imagenes-sin-efuses.md)). Si algo no coincide, responde `failed` ("la imagen no es válida o no está firmada con la clave del proyecto") y sigue con la versión actual.
7. Responde `in_progress` con `progress` 100 ("imagen verificada, reiniciando"), publica `status` offline con `reason: "ota"` y reinicia en el slot nuevo.
8. Se autoverifica: Wi-Fi, broker y tramas válidas del radar, con un tiempo máximo. Si pasa, marca la versión como válida y responde `done` ("versión 0.3.0 funcionando"). Si no pasa, avisa con un `in_progress` ("no pasó la autoverificación (sin tramas del radar); volviendo a la 0.2.0"), el bootloader vuelve a la versión anterior y, ya con esa versión, responde `failed` ("la versión 0.3.0 no pasó la autoverificación (sin tramas del radar); volvió a la 0.2.0").

Otros finales posibles, todos con `failed`:

- La versión nueva se colgó o se reinició antes de terminar el autotest y el bootloader volvió solo: "la versión 0.3.0 no arrancó bien; volvió a la 0.2.0".
- Se cortó la luz durante la descarga: "la versión 0.3.0 no quedó instalada; sigue la 0.2.0".

Mientras dura la OTA, los demás comandos responden `failed` ("hay una actualización en curso"). El dispositivo guarda el comando pendiente entre reinicios para poder responder después de arrancar. La firma de las imágenes se hace en la PC del dueño del proyecto con [`tools/firmware`](../tools/firmware/README.md); el servidor solo las guarda y las distribuye.

## Qué guarda el servidor

| Dato | Dónde | Retención |
|---|---|---|
| Estado de cada dispositivo | hash `device:{id}` en Redis | hasta que se da de baja |
| Última telemetría | `telemetry:{id}` | 30 s |
| Último diagnóstico | `diag:{id}` | hasta el siguiente |
| Eventos y logs | streams `events:{id}`, `logs:{id}` | últimos 1000 de cada uno |
| Comandos | `commands:{id}` y `command:{cmd_id}` | últimos 50, durante 30 días, o hasta que alguien borra el historial |
| Core dumps | `coredumps:{id}` y `coredump:{id}:{sha256}` | últimos 5 de cada dispositivo, o hasta que alguien los borra |
| Core dumps a medio llegar | `coredump_upload:{id}:{sha256}`, `coredump_parts:{id}:{sha256}` | 24 h |
| Alertas de toda la flota | stream `alerts` | últimas 1000 |
