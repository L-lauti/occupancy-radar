# ROADMAP — occupancy-radar

Cada fase es un milestone de GitHub y tiene que poder mostrarse por sí sola.

El servidor de la flota va antes que el firmware: se puede construir y mostrar sin hardware gracias al dispositivo virtual, y cuando llegue la placa el nodo real se conecta a algo que ya funciona. El contrato entre los dos está en [docs/mqtt-api.md](docs/mqtt-api.md).

## Estado

| Fase | Estado | Versión |
|---|---|---|
| 0 — Base | Hecha | [v0.1.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.1.0) |
| 1 — Servidor y gestión de la flota | Hecha | [v0.2.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.2.0) |
| 2 — Nodo mínimo de punta a punta | Hecha, también en el ESP32-C3 con el radar real | [v0.3.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.3.0) |
| 3 — Lógica de ocupación | Hecha | [v0.4.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.4.0) |
| 4 — Confiabilidad | Cola de eventos y core dump hechos; faltan la configuración remota y el Wi-Fi por BLE | [v0.5.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.5.0) |
| 5 — AWS IoT Core | Pendiente | |
| 6 — Seguridad por hardware | Pendiente | |
| 7 — Nodo con pantalla | Descartada | |
| 8 — Robustez y pulido | En curso: el ESP32-C3 con el radar real pasó OTA, vuelta atrás, broker caído y corte de energía | [v0.6.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.6.0) |

La v1.0.0 sale cuando el ESP32-C3 con el radar real pase las mismas pruebas que la placa de pruebas.

## Fase 0 — Base
- Estructura del repositorio según `docs/design.md`, `.gitignore` para secretos, licencia y esqueleto del README.
- Proyecto ESP-IDF de `radar-node` que arranca y escribe en el log por USB-Serial-JTAG.
- GitHub Actions: build del firmware (ESP-IDF fijo), tests en la PC, ruff + pytest, gitleaks.
- Tablero de GitHub Projects, un milestone por fase, plantillas de issues.
- Raspberry Pi preparada como servidor con `server/pi/setup.sh`.

**Terminada cuando:** el CI está en verde en un proyecto vacío pero real, y la placa se flashea y escribe en el log.

## Fase 1 — Servidor y gestión de la flota (con dispositivo virtual)
- Docker Compose en la Pi: mosquitto (solo 8883, mTLS, ACL por dispositivo), redis, ingest y api.
- CA del servidor y alta de dispositivos con un certificado propio, desde la página o desde la línea de comandos ([ADR 0003](docs/decisions/0003-alta-de-dispositivos-con-certificado.md)).
- Página con login: flota, detalle de cada dispositivo con datos en vivo, comandos, logs y eventos, alertas y firmware.
- OTA desde la página: subir la imagen, validar proyecto, chip y tamaño, mandar el comando y seguir el avance hasta la confirmación o el rollback.
- Ingesta con deduplicación de eventos por `seq` y alertas (desconexión, temperatura, memoria, cola desbordada, comandos fallidos).
- `tools/virtual_device`: nodo simulado que cumple el contrato, incluida una OTA que falla y vuelve atrás.

**Terminada cuando:** en una Pi recién instalada, `docker compose up` levanta todo; un dispositivo virtual se da de alta desde la página, muestra datos en vivo, responde a los comandos y se actualiza, y una versión defectuosa vuelve atrás sola.

## Fase 2 — Nodo mínimo de punta a punta
- Componente `ld2450`: parser por streaming (máquina de estados, resincronización ante bytes inválidos), decodificación de la particularidad del signo, armado de comandos, parser de ACK. Tests en la PC con tramas válidas, corruptas, truncadas y pegadas una tras otra.
- `tools/sim` (tramas por escenarios hacia un puerto serie o un archivo) y `tools/capture` (grabar tramas reales para los tests).
- Wi-Fi con reconexión y backoff, potencia de transmisión configurable.
- MQTT sobre mTLS con el contrato de `docs/mqtt-api.md`: `status` con testamento, telemetría, eventos de conteo, `diag` y `log`.
- `tools/provision`: grabar el `.zip` del alta en la partición `certs` y apagar el Bluetooth del radar.
- Comandos y OTA por HTTPS con imagen firmada, autotest y rollback del bootloader.

**Terminada cuando:** un nodo real con el LD2450 aparece en la página con su conteo en vivo, se actualiza desde la página, y una imagen defectuosa vuelve atrás sola.

## Fase 3 — Lógica de ocupación
- Componente `occupancy`: tiempo de confirmación, histéresis, zonas, eventos de cambio de conteo.
- Contador opcional de entradas y salidas por cruce de línea.
- Tests en la PC alimentados con escenarios del simulador y capturas grabadas.

**Terminada cuando:** los escenarios grabados producen los conteos y eventos esperados, sin parpadeos.

## Fase 4 — Confiabilidad
- Cola de eventos persistente en LittleFS con `seq`, vaciado en orden y política de descartar el más viejo.
- Configuración remota con versión (topic `config`): zonas y frecuencias editables desde la página.
- Aprovisionamiento del Wi-Fi por BLE.
- Core dump de la última falla subido al servidor.

**Terminada cuando:** con el broker detenido 10 minutos, al volver no se pierde ni se duplica ningún evento.

## Fase 5 — AWS IoT Core
- Puente MQTT desde la Pi hacia AWS IoT Core, con su propio certificado y solo los topics que hacen falta.
- La flota sigue funcionando en la red local si se corta internet.

**Terminada cuando:** los eventos de un nodo aparecen en AWS IoT Core sin cambiar el firmware, y un corte de internet no afecta al sistema local.

## Fase 6 — Seguridad por hardware y credenciales (solo en la placa de repuesto)
- Secure Boot V2, cifrado de la flash, cifrado del NVS.
- Revocación de certificados (CRL en el broker) al dar de baja un dispositivo.
- Alta por CSR: la clave del dispositivo se genera en el chip y nunca sale de él.
- Documentar el procedimiento, el manejo de las claves y qué es irreversible.

**Terminada cuando:** la placa de repuesto arranca solo firmware firmado, un dispositivo dado de baja ya no puede conectarse al broker y el procedimiento está documentado.

## Fase 7 — Nodo con pantalla (descartada)
Se descartó el 18/12/2026: un ESP32-3248S035C que mostrara el conteo, el mapa de objetivos y el estado de la flota repetía lo que ya muestra la página. La fase 8 conserva su número para que coincida con su milestone.

## Fase 8 — Robustez y pulido para el portfolio
- Pruebas de fallas registradas: broker caído, Wi-Fi caído, corte de energía durante una OTA, radar desconectado.
- `docs/requirements.md` con requisitos identificados y trazabilidad a los tests.
- `docs/riesgos.md`: análisis de riesgos (peligro, causa, control, verificación), enlazado con los requisitos.
- README con video de demo, diagrama de arquitectura, limitaciones y ADRs.

**Terminada cuando:** alguien que revisa el proyecto puede entenderlo, compilarlo y correrlo solo con el README.
