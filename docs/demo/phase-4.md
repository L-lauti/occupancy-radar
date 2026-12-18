# Demo de la fase 4: confiabilidad

La fase tiene cuatro partes: la cola de eventos persistente, la configuración remota, el aprovisionamiento del Wi-Fi por BLE y el core dump. Esta nota avanza con cada una.

## Cola de eventos persistente

### Qué mostrar

1. Por qué hace falta: hasta la fase 3, sin broker, los eventos esperaban en RAM, con lugar para unos 150, y un reinicio se los llevaba. Ahora cada evento se guarda en la flash antes de publicarse y sale de la cola recién cuando el broker lo confirma. El diseño, la capacidad (unos 1700 eventos) y el desgaste de la flash están en el [ADR 0005](../decisions/0005-cola-de-eventos.md).
2. Los tests en la PC: cortes de energía con y sin el `ack` guardado, archivos cortados o dañados, la cola llena y un corte de 1500 eventos.
3. La prueba del broker detenido 10 minutos con la placa de pruebas: en la consola del nodo crece `eventq len=...`; al volver el broker se vacía, y `tools/faults` confirma en Redis que no falta ni se repite ningún `seq`.
4. En la página, los eventos que esperaron en la cola aparecen en la tarjeta de eventos con la hora en que pasaron, y el gráfico de ocupación los ubica en su lugar.

### Cómo reproducirlo

Tests en la PC (ver [docs/testing.md](../testing.md#cola-de-eventos)):

```sh
cmake -S tests/host -B build-host
cmake --build build-host
TMPDIR=/dev/shm ctest --test-dir build-host -R event_queue --output-on-failure
```

Placa de pruebas, con el radar simulado:

```sh
cd firmware/radar-node
idf.py -B build-esp32 -D IDF_TARGET=esp32 -D SDKCONFIG=build-esp32/sdkconfig \
       -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.esp32-pruebas" build flash monitor
```

La prueba del broker detenido, paso a paso, está en [docs/testing.md](../testing.md#broker-detenido-10-minutos).

### Estado

- [x] Componente `event_queue` con 20 tests en la PC (con UBSan; en el CI también con ASan)
- [x] El firmware compila para el ESP32-C3 (61 % del slot) y para la placa de pruebas, sin warnings
- [x] `tools/faults` revisa los eventos guardados en Redis
- [x] Broker detenido 10 minutos con la placa de pruebas, sin eventos perdidos ni repetidos: 48 eventos, 42 esperaron en la cola hasta 631 s (18/12/2026, [resultado](../testing.md#broker-detenido-10-minutos))
- [x] Lo mismo con un corte de energía en el medio: 12 eventos recuperados de la flash, ninguno perdido ni repetido (18/12/2026)

## Configuración remota

Pendiente.

## Aprovisionamiento por BLE

Pendiente.

## Core dump

### Qué mostrar

1. Por qué hace falta: el nodo va a estar en una sala, sin USB. Si se cuelga, ESP-IDF guarda un core dump en la flash y reinicia; ahora el nodo lo manda al servidor apenas se vuelve a conectar, por la misma conexión MQTT con TLS mutuo, y lo borra cuando el broker confirmó todo ([ADR 0006](../decisions/0006-core-dump-por-mqtt.md)).
2. En la página, el botón «Provocar falla de prueba» de la placa de pruebas. El nodo se cuelga escribiendo en una dirección nula, se reinicia y en unos segundos aparece:
   - la alerta «se reinició por una falla: StoreProhibited en la tarea commands»;
   - `último reinicio: panic` en el diagnóstico;
   - el volcado en la tarjeta «Fallas», con la tarea, el `pc`, la dirección, el backtrace y si coincide con un firmware subido.
3. Descargar el volcado y leerlo con el ELF de esa compilación: `idf.py coredump-info` muestra la línea de `commands.c` donde se colgó y la pila de llamadas.

### Cómo reproducirlo

Tests en la PC y del servidor:

```sh
cmake -S tests/host -B build-host && cmake --build build-host
ctest --test-dir build-host -R mqtt_msg --output-on-failure
cd server/backend && pytest -k "coredump or crash"
```

Con la placa de pruebas, que trae el comando `crash` (`CONFIG_RADAR_NODE_TEST_CRASH`), el paso a paso está en [docs/testing.md](../testing.md#core-dump-de-una-falla).

### Estado

- [x] Payloads del resumen y de las partes con tests en la PC (con UBSan; en el CI también con ASan)
- [x] Envío en el firmware con confirmación de cada parte; compila para el ESP32-C3 y para la placa de pruebas, sin warnings
- [x] Ingesta, almacenamiento, API y tarjeta «Fallas» en la página, con tests del servidor
- [x] Prueba de punta a punta con la placa de pruebas el 18/12/2026: volcado de 20.612 bytes entero, leído con el ELF y sin reenvíos ([resultado](../testing.md#core-dump-de-una-falla))
