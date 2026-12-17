# Diseño

Diseño objetivo de todas las fases del [roadmap](../ROADMAP.md). Lo que ya está construido se describe en [architecture.md](architecture.md); las reglas de trabajo están en [CONTRIBUTING.md](../CONTRIBUTING.md).

## Resumen

Contador de ocupación IoT de código abierto, basado en un radar mmWave HLK-LD2450 de 24 GHz y un ESP32-C3 Super Mini, con un backend propio en una Raspberry Pi 4B.

El dispositivo cuenta personas (hasta 3 objetivos simultáneos, el límite de hardware del radar), envía telemetría y eventos por MQTT con TLS mutuo, sobrevive a cortes de red sin perder eventos y se gestiona de forma remota como una pequeña flota: aprovisionamiento, diagnóstico, configuración remota y actualizaciones OTA firmadas con rollback.

El proyecto es autónomo: no usa Home Assistant ni ESPHome.

## Hardware

| Componente | Notas |
|---|---|
| ESP32-C3 Super Mini | RISC-V de un núcleo, 400 KB de SRAM, 4 MB de flash, Wi-Fi 4 + BLE 5, sin PSRAM. Consola por el USB-Serial-JTAG integrado. |
| HLK-LD2450 | Alimentación de 5 V, lógica UART de 3,3 V, 256000 baudios 8N1, hasta 3 objetivos, unas 10 tramas/s. |
| Raspberry Pi 4B 4 GB | Servidor del backend. También sirve como simulador de tramas por su UART de 3,3 V (GPIO14 TX / GPIO15 RX). |
| ESP32-3248S035C (opcional, fase 7) | ESP32 clásico con pantalla táctil capacitiva de 3,5", sin PSRAM. Nodo de visualización local. |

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

Cada detalle se tiene que verificar contra el PDF oficial del protocolo serie del HLK-LD2450 antes de depender de él.

- Trama de reporte, 30 bytes: encabezado `AA FF 03 00`, tres objetivos de 8 bytes, cierre `55 CC`.
- Cada objetivo, en little-endian: x (mm), y (mm), velocidad (cm/s), resolución de distancia (uint16, mm).
- Particularidad del signo en x, y y velocidad: con el MSB en 1 el valor es positivo, con el MSB en 0 es negativo; la magnitud es `raw & 0x7FFF`. Un objetivo todo en cero significa que no hay objetivo.
- Trama de comando: encabezado `FD FC FB FA`, longitud de datos uint16, palabra de comando uint16, valor, cierre `04 03 02 01`. La palabra de comando del ACK es `command | 0x0100`.
- Comandos: habilitar configuración `0x00FF` (valor `0x0001`), terminar configuración `0x00FE`, un solo objetivo `0x0080`, varios objetivos `0x0090`, consultar modo de seguimiento `0x0091`, versión de firmware `0x00A0`, configurar baudios `0x00A1`, reset de fábrica `0x00A2`, reinicio `0x00A3`, Bluetooth `0x00A4` (encendido `0x0100`, apagado `0x0000`), MAC `0x00A5`, consultar filtro de zonas `0x00C1`, configurar filtro de zonas `0x00C2`.
- Seguridad: el Bluetooth del radar se desactiva durante el aprovisionamiento (permite reconfigurarlo con la app del fabricante). Queda por verificar si hace falta un reinicio para que tome efecto.

## Vista general del sistema

```
LD2450 --UART--> nodo radar ESP32-C3 --MQTT/mTLS--> Raspberry Pi 4B (Docker Compose)
                 (cola de eventos en LittleFS)      mosquitto | redis | ingest | api + dashboard + OTA
                                                        ^
                nodo con pantalla ESP32-3248S035C --MQTT/mTLS (fase 7)
```

## Estructura del repositorio

```
firmware/
  radar-node/        app ESP-IDF para el ESP32-C3
  display-node/      app ESP-IDF para el ESP32-3248S035C (fase 7)
components/          componentes ESP-IDF compartidos
  ld2450/            parser + armado de comandos, sin dependencias de ESP-IDF (se prueba en la PC)
  occupancy/         filtrado, antirrebote, zonas, conteo (lógica pura)
  event_queue/       cola de eventos persistente en LittleFS
  net/               Wi-Fi, reconexión con backoff, aprovisionamiento
  mqtt_link/         cliente esp-mqtt, TLS, LWT, esquema de topics
  ota/               OTA por HTTPS, verificación del manifiesto, autotest para el rollback
  diag/              recolección de diagnóstico
  devcfg/            identidad del dispositivo, configuración en NVS, configuración remota con versión
server/              docker-compose.yml, mosquitto/, backend/ (ingest y api), pi/
tools/               virtual_device/, provision/, sim/, capture/, faults/
tests/               tests unitarios en la PC y tests de integración
docs/                arquitectura, diseño, mqtt-api, seguridad, tests, requisitos, decisions/ (ADRs)
```

## Diseño del firmware

- ESP-IDF v5.5.7, fijado en el CI (`.github/workflows/ci.yml`), en el README y en este archivo; se cambian juntos. C11. Los componentes exponen APIs pequeñas y fáciles de testear.
- Tareas: `radar_rx` (cola de eventos del driver UART) → `occupancy` → `publisher`. Watchdog de tareas habilitado. Nada bloqueante dentro de los callbacks.
- Identidad del dispositivo: `device_id = "occ-" + últimos 3 bytes de la MAC, en hexadecimal`.
- Tabla de particiones para 4 MB: nvs, otadata, phy_init, ota_0, ota_1, una partición NVS dedicada a los certificados y una partición LittleFS para la cola de eventos. Tamaños y justificación en el [ADR 0002](decisions/0002-flash-partition-layout.md).

## Lógica de ocupación

- Conteo = objetivos que pasan el filtrado: tiempo mínimo de confirmación, histéresis, filtro de zonas opcional.
- Se publica un evento cuando cambia el conteo o la ocupación de una zona.
- Opcional: contador de entradas y salidas por cruce de línea, documentado como heurística.
- Límite de hardware: el radar sigue como máximo 3 objetivos, así que en ambientes con más de 3 personas el conteo queda por debajo del real. Está aclarado en el README.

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

- Los eventos llevan un `seq` que crece de forma monótona y se persiste en NVS.
- Los eventos sin confirmar o generados sin conexión se guardan en LittleFS y se vacían en orden al reconectar.
- El servidor descarta duplicados por `(device_id, seq)`.
- Cola acotada con política de descartar el más viejo; los eventos descartados se cuentan y se reportan en `diag`.
- Reconexión de Wi-Fi y MQTT con backoff exponencial y jitter.

## Seguridad

- TLS mutuo con un certificado por dispositivo, firmado por la CA del servidor al darlo de alta ([ADR 0003](decisions/0003-alta-de-dispositivos-con-certificado.md)). Las ACL del broker atan el CN de cada certificado a sus propios topics.
- Los certificados viven en una partición NVS dedicada (cifrada en la fase 6).
- OTA por HTTPS contra la CA local, con imágenes de la app firmadas y verificadas antes de arrancar (primero `CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT`; Secure Boot V2 completo + cifrado de flash en la fase 6, en una placa de repuesto).
- Las claves de firma nunca salen de la máquina del dueño del proyecto y nunca entran al repositorio ni al CI.

## OTA

1. El servidor publica un comando `ota` con un manifiesto: versión, URL, SHA-256.
2. El dispositivo descarga con `esp_https_ota`, verifica y reinicia en el otro slot.
3. Autotest: Wi-Fi conectado, broker conectado y tramas válidas del radar dentro de N segundos.
4. Si pasa, la app se marca como válida. Si falla, rollback (`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`).
5. El resultado se reporta en `cmd/ack`.

## Backend (Raspberry Pi)

- Raspberry Pi OS Lite de 64 bits, Docker Compose.
- `mosquitto`: solo el puerto 8883, `require_certificate`, `use_identity_as_username`, archivo de ACL.
- `pki-init`: crea la CA y los certificados del servidor y los renueva antes de que venzan.
- `redis`: registro de dispositivos, último estado, streams de eventos, logs y alertas, comandos, usuarios.
- `ingest`: Python 3.11+, cliente MQTT con asyncio → Redis, deduplicación, alertas (dispositivo desconectado por LWT, temperatura alta, cola desbordada, heap bajo, comandos fallidos).
- `api`: FastAPI con una página en HTML/JS sin dependencias externas (actualizaciones en vivo con server-sent events): login, flota, alta y baja de dispositivos, comandos, logs, alertas, subida de firmware y OTA, archivos de firmware por HTTPS. La edición de la configuración llega en la fase 4.
- Calidad del código Python: ruff, pytest, type hints.

## Herramientas (Python)

- `tools/virtual_device`: nodo radar simulado que cumple el contrato MQTT, para desarrollar y probar el servidor sin hardware.
- `tools/provision`: grabar en la partición NVS de certificados el `.zip` que genera el alta y desactivar el Bluetooth del radar.
- `tools/sim`: generador de tramas del LD2450 con escenarios (de 0 a 3 personas caminando, objetivos fantasma, ruido, tramas corruptas y truncadas). Escribe en un puerto serie (UART de la Pi o adaptador USB-UART) o en un archivo.
- `tools/capture`: grabar tramas reales para reproducirlas en los tests.
- `tools/faults`: detener el broker, cortar la red y una lista de verificación para el corte de energía durante una OTA.

## Tests

- Tests unitarios en la PC para `ld2450`, `occupancy` y la lógica de la cola (Unity; target `linux` de ESP-IDF o CMake directo).
- pytest para el backend.
- Integración: simulador → dispositivo → broker → verificaciones en Redis.
- Pruebas de fallas con resultados registrados en `docs/testing.md`.

## CI (GitHub Actions)

- Build del firmware con una versión fija de ESP-IDF (esp32c3; esp32 para el nodo con pantalla).
- Tests unitarios en la PC, ruff y pytest, build de Docker Compose.
- Escaneo de secretos (gitleaks).
- Con cada tag: adjuntar los binarios al release. La firma se hace localmente.

## Documentación

- README: presentación, video o GIF de demo, diagrama de arquitectura, inicio rápido, limitaciones.
- `docs/requirements.md` y `docs/riesgos.md`: IDs de requisitos, análisis de riesgos y trazabilidad a los tests, inspirados en las prácticas de IEC 62304 e ISO 14971. No es una declaración de cumplimiento.
- ADRs en `docs/decisions/` para las decisiones clave (ESP-IDF en lugar de Arduino, mTLS, Redis, diseño de la cola).
- Fuera de alcance, dicho con honestidad: Ethernet, LTE, certificación médica. El código de red pasa por `esp_netif`, así que más adelante se podría agregar una interfaz Ethernet.

## Compilar y flashear

ESP-IDF v5.5.7 corre de forma nativa en Windows (instalado con el ESP-IDF Installation Manager, EIM), Linux y macOS. En Windows se compila y se flashea por el puerto COM de la placa (USB-Serial-JTAG); no hace falta WSL ni usbipd. El CI compila en Linux dentro del contenedor `espressif/idf:v5.5.7`.
