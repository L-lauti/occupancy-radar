# Changelog

Todos los cambios relevantes del proyecto se documentan aquí. El formato sigue [Keep a Changelog](https://keepachangelog.com/es-ES/1.1.0/) y las versiones siguen [Versionado Semántico](https://semver.org/lang/es/).

## [0.6.1] - 2026-12-22

### Cambiado

- El firmware es el mismo que en la v0.6.0: esta versión solo cambia la documentación.
- El ROADMAP muestra solo lo hecho: las fases 0 a 5, cada una con su versión, sus partes tildadas y cómo se comprobó. La fase de robustez pasa a ser la fase 5. Salen las fases que no se hicieron (AWS IoT Core, seguridad por hardware y nodo con pantalla) y, de la fase 4, la configuración remota y el Wi-Fi por Bluetooth.
- El README muestra fotos del nodo y un GIF de la página en vivo con el radar real.
- La instalación de la v0.6.0 en el ESP32-C3 queda en `docs/testing.md`, y el diseño, los ADR y las guías de las herramientas describen el proyecto como está.

## [0.6.0] - 2026-12-22

### Agregado

- Filtro de objetivos trabados: a veces el LD2450 sigue mandando, durante segundos, el último objetivo de alguien que salió por el costado, idéntico en cada trama. Un objetivo que se repite igual 3 s se ignora y deja de contarse; se cuenta en `frozen`, en el log de la lógica de ocupación. En el ESP32-C3 con el radar real se vieron objetivos así de 4 a 35 s.
- Suavizado del punto que se muestra: la telemetría manda la posición de cada persona seguida promediada (300 ms) y con una zona muerta de 20 cm, así el punto de la página no salta cuando alguien sentado mueve una mano. El conteo sigue usando la posición del radar.
- Opciones del menuconfig `Ocupacion` para el suavizado, la zona muerta y el tiempo de los objetivos trabados (0 los apaga).

### Corregido

- Después de un rollback, el nodo quedaba reiniciándose sin parar. Con las imágenes firmadas, buscar la versión inválida al arrancar verifica su firma RSA, y eso desbordaba la pila de la tarea main (3,5 KB). Lo mismo pasaba con el autotest (4 KB) cuando fallaba y buscaba a qué versión volver. Las dos pilas pasan a 8 KB, como la tarea de la OTA, y el arranque informa cuánta pila le quedó libre (`stack_min_free`). Se encontró probando un rollback en el ESP32-C3 con el radar real.

## [0.5.0] - 2026-12-18

### Agregado

- Cola de eventos persistente (`components/event_queue`, ADR 0005): cada evento se guarda en la partición LittleFS `eventq` antes de publicarse y sale de la cola cuando el broker lo confirma. Sin broker se acumulan unos 1700 eventos, que después salen en orden. Con la cola llena se descarta el archivo más viejo y se cuenta en `dropped`. Después de un corte de energía se recupera lo que quedó en la flash, verificando cada registro con su CRC.
- Tests en la PC de la cola: cortes de energía, archivos cortados o dañados, cola llena, un corte de 1500 eventos y la capacidad con el tamaño del nodo.
- `tools/faults`: revisa en Redis que, después de una falla, no falte ni se repita ningún `seq`. Procedimiento de la prueba del broker detenido en `docs/testing.md`.
- Radar simulado en el perfil de la placa de pruebas (`CONFIG_RADAR_NODE_FAKE_RADAR`): una persona entra y sale cada 30 s, para tener eventos sin el LD2450.
- Core dump de la última falla (ADR 0006): al arrancar, el nodo manda por MQTT un resumen (tarea, `pc`, motivo, backtrace, versión) y el volcado en partes de 512 bytes, y borra la partición cuando el broker confirmó todo. El servidor genera una alerta con el resumen, arma el volcado, controla el sha256 y guarda los últimos 5 de cada dispositivo. La página los muestra en la tarjeta «Fallas», con descarga, borrado y si el ELF coincide con un firmware subido.
- Comando `crash`, solo en la compilación de pruebas (`CONFIG_RADAR_NODE_TEST_CRASH`), para provocar una falla y probar el core dump. La página muestra el botón solo si el dispositivo lo anuncia.
- El servidor guarda el sha256 del ELF de cada firmware subido; el de los que se subieron antes lo completa al listarlos.

### Cambiado

- `seq` crece de a uno, sin saltos después de un reinicio: un hueco en el servidor es un evento perdido. La primera vez que arranca esta versión queda un hueco de menos de 100, y si una OTA vuelve a la versión anterior, esta sigue sin repetir ningún `seq`.
- La interrupción de la UART va en IRAM, para que el radar no pierda bytes mientras se borra un sector de la flash.
- El gráfico de ocupación de la página ubica los cambios de conteo guardados por la hora del nodo, así los que llegan tarde desde la cola quedan en su lugar.
- El roadmap descarta la fase 7 (nodo con pantalla): repetía lo que ya muestra la página.
- README más corto y fácil de leer: qué hace, cómo funciona con un diagrama, todos los requisitos juntos, la puesta en marcha en tres pasos y las versiones.
- Se saca `CONTRIBUTING.md`: el proyecto lo hace una sola persona.

## [0.4.0] - 2026-12-18

### Agregado

- Componente `occupancy`: decide cuántas personas hay siguiendo a cada objetivo entre tramas, con filtrado de objetivos imposibles, tiempo de confirmación (1 s) y de espera (2,5 s), relevo cuando el radar vuelve a encontrar a alguien en otro lado y un conteo que tiene que sostenerse 300 ms. Opcionales: zonas excluidas, áreas con histéresis (`zone_changed`) y una línea de paso que cuenta entradas y salidas (`line_crossed`), configurables en el menuconfig.
- Tests en la PC de la lógica de ocupación con cuatro escenarios grabados del simulador que traen cuántas personas hay de verdad en cada trama: sin parpadeos y con el conteo a tiempo en más del 99 % de las tramas.
- `tools/sim`: `--dropout` hace que el radar pierda de vista a alguien unas tramas, y `--truth` graba junto a las tramas cuántas personas hay de verdad.
- La telemetría dice qué objetivos cuenta la lógica de ocupación (`counted`), y la página dibuja con un círculo hueco lo que el radar ve pero no cuenta. La página también muestra los eventos de zona y de línea de paso.

### Cambiado

- El conteo del nodo (`count` en la telemetría y `count_changed`) sale de la lógica de ocupación en lugar de contar los objetivos de cada trama. La tarea del radar encola todos los reportes para no perder ninguno entre dos pasadas del publisher.

## [0.3.0] - 2026-12-18

### Agregado

- Componente `ld2450`: parser de tramas por streaming que se resincroniza ante bytes inválidos, decodificación del signo, armado de comandos y lectura de ACK, sin dependencias de ESP-IDF y con tests en la PC.
- El firmware lee el LD2450 por la UART1 (pines y baudios configurables en Kconfig), consulta su versión de firmware al arrancar y suma al latido el conteo, las tramas por segundo, las tramas inválidas y los silencios del radar.
- `tools/sim`: generador de tramas del LD2450 con escenarios (vacío, personas caminando, personas quietas, reflejo fantasma) y tramas dañadas, hacia un archivo o un puerto serie, que contesta los comandos como el radar.
- `tools/capture`: graba las tramas del radar real con un resumen en `.json` para usarlas en los tests.
- Firmware conectado al servidor: Wi-Fi con potencia máxima configurable y reconexión con backoff y jitter, MQTT con TLS mutuo y testamento, `status` online con los comandos que acepta, telemetría a 2 Hz, eventos `count_changed` con `seq` persistente, diagnóstico cada 30 s y log remoto con límite de mensajes.
- Comandos en el firmware: `reboot` (confirma después de reconectarse), `identify` con el LED de la placa y `radar_reset`.
- Hora por SNTP; los mensajes salen sin `ts` hasta que el reloj está en hora.
- En el primer arranque después de aprovisionar, el nodo apaga el Bluetooth del radar.
- `tools/provision`: arma la partición NVS `certs` con el `.zip` del alta y el Wi-Fi, verifica que el id sea el de la placa y la graba con esptool.
- Tests en la PC del backoff y de los payloads MQTT (con cJSON).
- OTA en el firmware: descarga por HTTPS contra la CA del servidor, control del encabezado (chip, proyecto y versión) antes de borrar el slot, sha256 de la descarga, firma verificada por `esp_ota_end()` y avance de a 10 %. Mientras dura, rechaza los otros comandos.
- Autotest de la versión nueva (Wi-Fi, broker y tramas del radar, con tiempo y cantidad de tramas en Kconfig). Si no pasa, el bootloader vuelve a la versión anterior y el nodo informa el motivo en `cmd/ack` después de arrancar.
- Imágenes de la app firmadas con RSA-3072, sin secure boot por hardware ni eFuses (ADR 0004).
- `tools/firmware`: crea la clave de firma fuera del repositorio, firma y verifica la imagen del build y graba la primera app firmada en una placa nueva.
- Perfil `sdkconfig.esp32-pruebas` para probar Wi-Fi, MQTT y OTA con un ESP32-WROOM-32 sin radar, y opción `--chip` en `tools/provision`.
- Botón para borrar el historial de comandos de un dispositivo, con confirmación. Quedan los comandos que siguen en curso, para no perder, por ejemplo, el resultado de una OTA, y se registra una alerta con el usuario.

### Cambiado

- El dispositivo virtual dice "cierre inválido" en lugar de "checksum inválido": las tramas del LD2450 no tienen checksum.
- Las notas del protocolo del LD2450 quedan contrastadas con el PDF oficial V1.03: 10 tramas por segundo, comandos válidos solo en modo configuración y cambios que toman efecto al reiniciar el radar.
- El dispositivo virtual informa el arranque en frío como `power_on`, igual que el firmware y el contrato.
- El nodo no intenta conectarse al broker mientras el Wi-Fi no tiene IP: el log ya no se llena de `Host is unreachable` al arrancar ni cuando se cae el Wi-Fi.
- El detalle de un dispositivo arma dos columnas que se apilan cada una por su lado: los logs quedan debajo del radar, sin el hueco que dejaba la columna de los comandos. El historial de comandos muestra la hora y el usuario juntos.
- Las confirmaciones (dar de baja, actualizar el firmware, borrar un firmware o el historial) usan un diálogo de la página en lugar del `confirm()` del navegador.

### Corregido

- Después de reiniciar la Raspberry Pi, un dispositivo que se había desconectado mientras estaba apagada seguía en línea y aceptaba comandos: el broker restauraba su `status` retenido y nadie publicaba el testamento. Ahora la ingesta ignora los `status` retenidos de los dispositivos que ya conoce y da por desconectado al que no manda nada en 90 s.

## [0.2.0] - 2026-12-18

### Agregado

- Script `server/pi/setup.sh` para preparar la Raspberry Pi como servidor: Docker con Compose, SSH solo con clave, actualizaciones de seguridad automáticas y la UART de GPIO14/15 libre para el simulador de tramas.
- Servidor de la flota en Docker Compose para la Raspberry Pi: mosquitto solo con mTLS y ACL por dispositivo, redis, ingesta y página web.
- CA del servidor y alta de dispositivos con un certificado propio desde la página o la línea de comandos; el `.zip` de credenciales es lo único que tiene la clave privada.
- Página con login, barra lateral y una tarjeta con imagen por dispositivo: flota, detalle con radar y ocupación en vivo, diagnóstico, comandos, historial, logs, eventos, alertas y firmware, en modo claro y oscuro y adaptada al celular.
- OTA desde la página: el servidor valida proyecto, chip y tamaño de la imagen, distribuye el archivo por HTTPS y sigue el avance hasta la confirmación o el rollback.
- Ingesta con deduplicación de eventos por `seq` y alertas por desconexión, temperatura, memoria, cola desbordada y comandos fallidos.
- Dispositivo virtual en Python para probar el servidor sin hardware, incluida una OTA que falla y vuelve atrás.
- Documentación del contrato MQTT (`docs/mqtt-api.md`) y ADR 0003 sobre el alta con certificados.

### Cambiado

- El roadmap pone el servidor de la flota antes que el firmware y suma una fase para AWS IoT Core.

## [0.1.0] - 2026-12-18

### Agregado

- App ESP-IDF `radar-node` para el ESP32-C3, que arranca y escribe en el log su identidad y un latido por USB-Serial-JTAG.
- Tabla de particiones de 4 MB con dos slots OTA y particiones para certificados (NVS), core dump y cola de eventos.
- Componente `devcfg` con el id del dispositivo (`occ-` + últimos 3 bytes de la MAC).
- Tests unitarios en la PC con Unity, que en el CI corren con ASan y UBSan.
- CI: build del firmware con ESP-IDF v5.5.7 fijo, tope de tamaño de la app, ruff, pytest, gitleaks.
- Plantillas de issues y de pull requests, Dependabot para Actions y pip.

[0.6.1]: https://github.com/L-lauti/occupancy-radar/compare/v0.6.0...v0.6.1
[0.6.0]: https://github.com/L-lauti/occupancy-radar/compare/v0.5.0...v0.6.0
[0.5.0]: https://github.com/L-lauti/occupancy-radar/compare/v0.4.0...v0.5.0
[0.4.0]: https://github.com/L-lauti/occupancy-radar/compare/v0.3.0...v0.4.0
[0.3.0]: https://github.com/L-lauti/occupancy-radar/compare/v0.2.0...v0.3.0
[0.2.0]: https://github.com/L-lauti/occupancy-radar/compare/v0.1.0...v0.2.0
[0.1.0]: https://github.com/L-lauti/occupancy-radar/releases/tag/v0.1.0
