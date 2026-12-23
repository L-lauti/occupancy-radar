# ROADMAP — occupancy-radar

Lo que tiene el proyecto, fase por fase. Cada fase es un milestone de GitHub y salió en su propia versión.

El servidor de la flota se hizo antes que el firmware: se construyó y se probó sin hardware con el dispositivo virtual, y el nodo real se conectó después a algo que ya funcionaba. El contrato entre los dos está en [docs/mqtt-api.md](docs/mqtt-api.md).

## Estado

| | Fase | Versión |
|---|---|---|
| ✅ | 0 — Base | [v0.1.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.1.0) |
| ✅ | 1 — Servidor y gestión de la flota | [v0.2.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.2.0) |
| ✅ | 2 — Nodo mínimo de punta a punta | [v0.3.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.3.0) |
| ✅ | 3 — Lógica de ocupación | [v0.4.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.4.0) |
| ✅ | 4 — Confiabilidad | [v0.5.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.5.0) |
| ✅ | 5 — Radar real y robustez | [v0.6.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.6.0) |

## Fase 0 — Base
- ✅ Estructura del repositorio según `docs/design.md`, `.gitignore` para secretos, licencia y README.
- ✅ Proyecto ESP-IDF de `radar-node` que arranca y escribe en el log por USB-Serial-JTAG.
- ✅ GitHub Actions: build del firmware (ESP-IDF fijo), tests en la PC, ruff + pytest, gitleaks.
- ✅ Un milestone por fase y plantillas de issues y de pull requests.
- ✅ Raspberry Pi preparada como servidor con `server/pi/setup.sh`.

**Comprobado:** el CI pasa en cada cambio, y el ESP32-C3 se graba y escribe en el log ([demo](docs/demo/phase-0.md)).

## Fase 1 — Servidor y gestión de la flota (con dispositivo virtual)
- ✅ Docker Compose en la Pi: mosquitto (solo 8883, mTLS, ACL por dispositivo), redis, ingest y api.
- ✅ CA del servidor y alta de dispositivos con un certificado propio, desde la página o desde la línea de comandos ([ADR 0003](docs/decisions/0003-alta-de-dispositivos-con-certificado.md)).
- ✅ Página con login: flota, detalle de cada dispositivo con datos en vivo, comandos, logs y eventos, alertas y firmware.
- ✅ OTA desde la página: subir la imagen, validar proyecto, chip y tamaño, mandar el comando y seguir el avance hasta la confirmación o el rollback.
- ✅ Ingesta con deduplicación de eventos por `seq` y alertas (desconexión, temperatura, memoria, cola desbordada, comandos fallidos).
- ✅ `tools/virtual_device`: nodo simulado que cumple el contrato, incluida una OTA que falla y vuelve atrás.

**Comprobado:** en una Pi recién instalada, `docker compose up` levanta todo; un dispositivo virtual se da de alta desde la página, muestra datos en vivo, responde a los comandos y se actualiza, y una versión defectuosa vuelve atrás sola ([demo](docs/demo/phase-1.md)).

## Fase 2 — Nodo mínimo de punta a punta
- ✅ Componente `ld2450`: parser por streaming (máquina de estados, resincronización ante bytes inválidos), decodificación de la particularidad del signo, armado de comandos, parser de ACK. Tests en la PC con tramas válidas, corruptas, truncadas y pegadas una tras otra.
- ✅ `tools/sim` (tramas por escenarios hacia un puerto serie o un archivo) y `tools/capture` (grabar tramas reales para los tests).
- ✅ Wi-Fi con reconexión y backoff, potencia de transmisión configurable.
- ✅ MQTT sobre mTLS con el contrato de `docs/mqtt-api.md`: `status` con testamento, telemetría, eventos de conteo, `diag` y `log`.
- ✅ `tools/provision`: grabar el `.zip` del alta en la partición `certs` y apagar el Bluetooth del radar.
- ✅ Comandos y OTA por HTTPS con imagen firmada, autotest y rollback del bootloader.

**Comprobado:** el ESP32-C3 con el LD2450 aparece en la página con su conteo en vivo, se actualiza desde la página, rechaza una imagen firmada con otra clave, y una imagen que no pasa el autotest vuelve atrás sola ([pruebas](docs/testing.md#ota-y-rollback-en-el-esp32-c3-con-el-radar-real)).

## Fase 3 — Lógica de ocupación
- ✅ Componente `occupancy`: tiempo de confirmación, histéresis, zonas, eventos de cambio de conteo.
- ✅ Contador opcional de entradas y salidas por cruce de línea.
- ✅ Tests en la PC alimentados con escenarios del simulador y capturas grabadas.

**Comprobado:** los escenarios grabados producen los conteos y eventos esperados, sin parpadeos, y el ESP32-C3 cuenta con el radar real ([demo](docs/demo/phase-3.md)).

## Fase 4 — Confiabilidad
- ✅ Cola de eventos persistente en LittleFS con `seq`, vaciado en orden y política de descartar el más viejo ([ADR 0005](docs/decisions/0005-cola-de-eventos.md)).
- ✅ Core dump de la última falla subido al servidor ([ADR 0006](docs/decisions/0006-core-dump-por-mqtt.md)).

**Comprobado:** con el broker detenido 10 minutos, y también con cortes de energía, al volver no se pierde ni se duplica ningún evento; una falla provocada llega al servidor con su core dump, que muestra la línea del código donde falló ([demo](docs/demo/phase-4.md), [pruebas](docs/testing.md#fallas)).

## Fase 5 — Radar real y robustez
- ✅ El ESP32-C3 con el LD2450 dado de alta, conectado al servidor y actualizado por OTA desde la página.
- ✅ Pruebas de fallas en el ESP32-C3 registradas en [docs/testing.md](docs/testing.md#fallas): imagen firmada con otra clave, autotest que falla y vuelve atrás, broker caído y cortes de energía.
- ✅ Arreglo del reinicio en bucle después de una vuelta atrás, que apareció en esas pruebas.
- ✅ Filtro de movimiento: el punto de la página suavizado y los objetivos trabados del radar descartados, con sus opciones en el menuconfig.

**Comprobado:** la v0.6.0 se instaló por OTA en el ESP32-C3, pasó el autotest con el radar real y siguió numerando los eventos sin saltos ([pruebas](docs/testing.md#ota-y-rollback-en-el-esp32-c3-con-el-radar-real)).
