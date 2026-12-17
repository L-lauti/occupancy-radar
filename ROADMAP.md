# ROADMAP — occupancy-radar

Cada fase es un milestone de GitHub y tiene que poder mostrarse por sí sola. Las fases 0, 1, 2 y 4 pueden empezar antes de que llegue el hardware.

## Fase 0 — Base
- Estructura del repositorio según `docs/design.md`, `.gitignore` para secretos, licencia y esqueleto del README.
- Proyecto ESP-IDF de `radar-node` que arranca y escribe en el log por USB-Serial-JTAG.
- GitHub Actions: build del firmware (ESP-IDF fijo), tests en la PC, ruff + pytest, gitleaks.
- Tablero de GitHub Projects, un milestone por fase, plantillas de issues.

**Terminada cuando:** el CI está en verde en un proyecto vacío pero real, y la placa se flashea y escribe en el log.

## Fase 1 — Driver del LD2450 y simulador
- Componente `ld2450`: parser por streaming (máquina de estados, resincronización ante bytes inválidos), decodificación de la particularidad del signo, armado de comandos, parser de ACK.
- Tests unitarios en la PC con tramas válidas, corruptas, truncadas y pegadas una tras otra.
- `tools/sim`: generador de tramas por escenarios, hacia un puerto serie o un archivo.
- `tools/capture`: grabar tramas reales cuando llegue el hardware.

**Terminada cuando:** el parser pasa los tests en la PC y, en el hardware, muestra en el log los objetivos en vivo del radar real y del simulador.

## Fase 2 — Lógica de ocupación
- Componente `occupancy`: tiempo de confirmación, histéresis, zonas, eventos de cambio de conteo.
- Contador opcional de entradas y salidas por cruce de línea.
- Tests en la PC alimentados con escenarios del simulador y capturas grabadas.

**Terminada cuando:** los escenarios grabados producen los conteos y eventos esperados, sin parpadeos.

## Fase 3 — Conectividad y confiabilidad
- Wi-Fi con backoff y potencia de transmisión configurable; aprovisionamiento del Wi-Fi por BLE.
- MQTT sobre mTLS, LWT, esquema de topics de `docs/design.md`.
- Cola de eventos persistente en LittleFS con `seq`, vaciado en orden y política de descartar el más viejo.

**Terminada cuando:** con el broker detenido 10 minutos, al volver no se pierde ni se duplica ningún evento.

## Fase 4 — Backend en la Raspberry Pi
- Docker Compose: mosquitto (8883, ACLs), redis, ingest, api.
- Ingest con deduplicación y alertas.
- Dashboard: conteo en vivo, mapa de objetivos, vista de la flota, alertas.

**Terminada cuando:** `docker compose up` en una Pi recién instalada levanta todo el stack y el dashboard muestra datos en vivo.

## Fase 5 — Gestión de la flota
- `tools/pki` y `tools/provision`: certificados por dispositivo, partición NVS de certificados, registro, Bluetooth del radar apagado.
- Diagnóstico en `diag`, configuración remota con versionado, comandos con ACK.
- OTA por HTTPS firmada, con manifiesto, autotest y rollback.

**Terminada cuando:** una placa nueva pasa de vacía a conectada con un solo comando, y un firmware defectuoso vuelve atrás solo.

## Fase 6 — Nodo con pantalla (opcional)
- Un ESP32-3248S035C se suscribe por mTLS y muestra el conteo, el mapa de objetivos y el estado de la flota.
- Mismo flujo de aprovisionamiento y OTA que el nodo radar.

**Terminada cuando:** dos tipos distintos de dispositivo se gestionan desde el mismo dashboard.

## Fase 7 — Seguridad por hardware (solo en la placa de repuesto)
- Secure Boot V2, cifrado de la flash, cifrado del NVS.
- Documentar el procedimiento, el manejo de las claves y qué es irreversible.

**Terminada cuando:** la placa de repuesto arranca solo firmware firmado y el procedimiento está documentado.

## Fase 8 — Robustez y pulido para el portfolio
- Pruebas de fallas registradas: broker caído, Wi-Fi caído, corte de energía durante una OTA, radar desconectado.
- `docs/requirements.md` con trazabilidad a los tests.
- README con video de demo, diagrama de arquitectura, limitaciones y ADRs.
- Opcional: variante de la configuración del broker para AWS IoT Core.

**Terminada cuando:** alguien que revisa el proyecto puede entenderlo, compilarlo y correrlo solo con el README.
