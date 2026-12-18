# occupancy-radar

Contador de ocupación IoT de código abierto: un radar mmWave HLK-LD2450 de 24 GHz leído por un ESP32-C3, que reporta por MQTT con TLS mutuo a un backend propio en una Raspberry Pi y se gestiona de forma remota como una pequeña flota (aprovisionamiento, diagnóstico, configuración remota y actualizaciones OTA firmadas con rollback).

> **Estado: fase 4 (confiabilidad).** El servidor corre en la Raspberry Pi y gestiona nodos virtuales de punta a punta: alta con un certificado por dispositivo, datos en vivo, comandos y actualizaciones de firmware con rollback. El firmware del nodo ya lee el radar, se conecta al servidor por MQTT con TLS mutuo, atiende comandos y se actualiza por OTA con imágenes firmadas y rollback; falta probarlo con la placa, que todavía no llegó. El conteo pasa por una lógica de ocupación con tiempos de confirmación y espera, zonas y línea de paso, probada en la PC con escenarios grabados del simulador. Los eventos se guardan en la flash antes de publicarse, así que sin broker o con un corte de energía no se pierden. Ver [ROADMAP.md](ROADMAP.md).

Es un proyecto de portfolio. El objetivo es mostrar, de punta a punta y con un alcance honesto, prácticas de IoT embebido de nivel producción.

## Arquitectura

```
LD2450 --UART--> nodo radar ESP32-C3 --MQTT/mTLS--> Raspberry Pi 4B (Docker Compose)
                 (cola de eventos en flash)         mosquitto | redis | ingest | api + dashboard + OTA
```

Lo que está construido hasta ahora: [docs/architecture.md](docs/architecture.md). Diseño objetivo de todas las fases: [docs/design.md](docs/design.md). Decisiones clave: [docs/decisions/](docs/decisions/).

## Hardware

| Componente | Función |
|---|---|
| ESP32-C3 Super Mini (4 MB de flash, sin PSRAM) | Nodo radar |
| HLK-LD2450 | Radar de 24 GHz, hasta 3 objetivos, UART a 256000 baudios |
| Raspberry Pi 4B | Servidor del backend y simulador de tramas por su UART |

## Estructura del repositorio

```
firmware/radar-node/   aplicación ESP-IDF para el ESP32-C3
components/            componentes ESP-IDF compartidos (la lógica pura se prueba en la PC)
server/                servidor de la flota (Docker Compose): broker, ingesta, página web y OTA
tools/                 herramientas en Python: chequeos del CI, dispositivo virtual
tests/host/            tests unitarios en C que corren en la PC (Unity + CMake)
tests/tools/           tests con pytest de las herramientas en Python
server/backend/tests/  tests con pytest del servidor
docs/                  arquitectura, tests, ADRs, notas de demo
```

## Inicio rápido

### Firmware

Requiere **ESP-IDF v5.5.7** (la versión que usa el CI).

```sh
cd firmware/radar-node
idf.py build
idf.py -p <PUERTO> flash monitor     # PUERTO: COM5 en Windows, /dev/ttyACM0 en Linux
```

El target (`esp32c3`), el tamaño de la flash y la tabla de particiones salen de `sdkconfig.defaults`, así que no hace falta `set-target`. La consola usa el USB-Serial-JTAG integrado de la placa: se conecta el cable USB-C y se usa el puerto que aparece.

Para conectarse al servidor, el nodo necesita sus credenciales y el Wi-Fi: se da de alta en la página, se descarga el `.zip` y se graba con [`tools/provision`](tools/provision/README.md) (pide la contraseña del Wi-Fi):

```sh
python -m tools.provision occ-a1b2c3.zip --ssid MiRed --port <PUERTO>
```

Ejemplo de salida después del arranque:

```
I (...) radar-node: boot device_id=occ-a1b2c3 fw=v0.1.0 idf=v5.5.7 reset=power_on partition=ota_0
I (...) radar-node: chip esp32c3 rev v0.4, 1 core(s), wifi ble emb_flash, flash 4 MB
I (...) radar-node: heap free=... min_free=...
I (...) net: wifi_connected ip=192.168.1.40 rssi=-58 down_ms=...
I (...) mqtt: mqtt_connected connects=1
I (...) radar-node: alive uptime_s=10 heap_free=... heap_min_free=... radar_count=1 radar_rate_hz=10.0 ... wifi=1 mqtt=1
```

El valor de `reset` es el motivo del último reinicio y depende de cómo se reinició la placa. El formato del log está explicado en [docs/architecture.md](docs/architecture.md).

Las OTA solo aceptan imágenes firmadas con la clave del proyecto, y la placa compara contra la clave de la app que tiene grabada. Por eso, para que una placa nueva acepte OTA, la primera grabación se hace con la imagen firmada y no con `idf.py flash` ([ADR 0004](docs/decisions/0004-firma-de-imagenes-sin-efuses.md), [`tools/firmware`](tools/firmware/README.md)):

```sh
python -m tools.firmware keygen                 # una sola vez; la clave queda fuera del repositorio
python -m tools.firmware sign                   # firma build/radar-node.bin y muestra su sha256
python -m tools.firmware flash --port <PUERTO>  # bootloader, particiones y la app firmada
```

Después, cada versión nueva se firma con `sign` y se sube en la página, en Firmware.

### Servidor y dispositivo virtual

En la Raspberry Pi, con Docker:

```sh
cd server
cp .env.example .env          # SERVER_HOSTS: la IP de la Pi y su nombre .local
docker compose up -d --build
docker compose logs api | grep código    # código para crear el primer usuario
```

Después se entra a `https://<IP de la Pi>/`, se crea el usuario y se da de alta un dispositivo, que descarga su `.zip` de credenciales. Sin hardware, ese `.zip` lo usa el dispositivo virtual desde la PC:

```sh
python -m tools.virtual_device --bundle tools/virtual_device/out/occ-a1b2c3.zip
```

Paso a paso, incluida la CA para el navegador y las OTA: [server/README.md](server/README.md) y [tools/virtual_device/README.md](tools/virtual_device/README.md). Contrato MQTT: [docs/mqtt-api.md](docs/mqtt-api.md).

### Tests en la PC y herramientas

```sh
# Tests unitarios en C (requiere CMake y un compilador de C)
cmake -S tests/host -B build-host
cmake --build build-host
ctest --test-dir build-host --output-on-failure

# Herramientas en Python (Python 3.11 o superior)
python -m venv .venv
. .venv/bin/activate        # Windows: .venv\Scripts\activate
pip install -r requirements-dev.txt
ruff check . && ruff format --check . && pytest
```

Más detalles en [docs/testing.md](docs/testing.md).

## Limitaciones

- El LD2450 sigue como máximo 3 objetivos, así que en ambientes con más de 3 personas el conteo queda por debajo del real.
- El contador de entradas y salidas por línea de paso es una heurística: depende de que el radar siga a la persona de un lado al otro.

## Cómo contribuir

Reglas de trabajo, incluido el manejo de secretos: [CONTRIBUTING.md](CONTRIBUTING.md).

## Licencia

MIT, ver [LICENSE](LICENSE).
