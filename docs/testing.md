# Tests

## Qué corre y dónde

| Chequeo | Comando | Job del CI |
|---|---|---|
| El firmware compila para el ESP32-C3 | `idf.py -C firmware/radar-node build` | `firmware` |
| La app entra en su slot OTA con un 15 % de margen | `python tools/ci/check_app_size.py ...` | `firmware` |
| Tests unitarios en C de los componentes de lógica pura | `ctest` en `build-host` | `host-tests` (con ASan + UBSan) |
| Lint y formato de Python | `ruff check .` y `ruff format --check .` | `python` |
| Tests de Python, incluidas las invariantes de la tabla de particiones | `pytest` | `python` |
| Ningún secreto en el historial | gitleaks | `secrets` |

## Tests unitarios en la PC (C)

Los componentes de lógica pura (sin headers de ESP-IDF) se compilan para la PC y se prueban con [Unity](https://github.com/ThrowTheSwitch/Unity), que CMake descarga.

```sh
cmake -S tests/host -B build-host -DOCC_SANITIZE=ON   # sanitizers: solo con GCC o Clang
cmake --build build-host
ctest --test-dir build-host --output-on-failure
```

En Windows sirve cualquier CMake con un compilador de C (MSVC, o GCC de MSYS2/WinLibs); con MSVC hay que dejar `OCC_SANITIZE` apagado. El código bajo prueba se compila con `-Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion -Werror`.

Para agregar un test: crear `tests/host/test_<nombre>.c` y registrarlo en `tests/host/CMakeLists.txt` con `occ_add_test(test_<nombre> <biblioteca>)`.

## Tramas del LD2450

El parser en C (`components/ld2450`) se prueba con tramas armadas en el test: válidas, con basura antes, con el cierre mal, cortadas, con un encabezado falso dentro de los datos, pegadas una tras otra y entregadas en trozos de cualquier tamaño. Además lee una captura del simulador ([`tests/fixtures/ld2450/`](../tests/fixtures/ld2450/README.md)) y tiene que encontrar exactamente las mismas tramas que el parser en Python de `tools/sim`. Si los dos se separan, falla.

Para generar más datos sin el radar se usa [`tools/sim`](../tools/sim/README.md); para grabar el radar real, [`tools/capture`](../tools/capture/README.md).

## Lógica de ocupación

`components/occupancy` tiene tests de cada regla con personas armadas en el test (confirmación, espera, relevo, zonas, línea de paso, el texto del menuconfig) y además pasa cuatro escenarios grabados del simulador ([`tests/fixtures/occupancy/`](../tests/fixtures/occupancy/README.md)). Cada escenario trae, junto a las tramas, cuántas personas hay de verdad en cada una. El test mide las tramas con el conteo fuera de tiempo y los parpadeos, y falla si hay un parpadeo o si el conteo se sale de tiempo en más del 1 % de las tramas. Los resultados están en [design.md](design.md#lógica-de-ocupación).

Los escenarios se regeneran con el comando que figura en su README, y un test de Python verifica que el simulador los siga produciendo idénticos: si se cambia el simulador, hay que volver a grabarlos.

## Cola de eventos

`components/event_queue` usa solo stdio de C, así que el test corre en la PC sobre una carpeta temporal (`TMPDIR`). Simula los cortes de energía cerrando el archivo sin guardar el `ack`, y daña los archivos a mano. Cubre:

- el orden;
- los eventos confirmados antes y después de guardar el `ack`;
- el reinicio;
- el anillo que da la vuelta;
- la cola llena;
- el último registro cortado, un archivo truncado, un registro dañado y un `ack` dañado;
- un corte de 1500 eventos;
- la capacidad con el tamaño del nodo (1728 eventos de 100 caracteres).

Escribe cada evento con `fsync`: en una tarjeta SD o un disco lento el test tarda varios segundos, y en un `tmpfs` (`TMPDIR=/dev/shm`) menos de uno.

## Python

```sh
python -m venv .venv
. .venv/bin/activate          # Windows: .venv\Scripts\activate
pip install -r requirements-dev.txt
ruff check . && ruff format --check . && pytest
```

## En el hardware

La nota de demo de cada fase, en [`docs/demo/`](demo/), lista lo que hay que verificar en una placa real.

## Fallas

Las pruebas de fallas se registran aquí. Las que faltan (Wi-Fi caído, corte de energía durante una OTA, radar desconectado) son de la fase 8.

### Core dump de una falla

Lo que verifica: que después de colgarse el nodo manda el core dump entero, el servidor lo guarda y se puede leer con el ELF de la misma compilación ([ADR 0006](decisions/0006-core-dump-por-mqtt.md)).

Hace falta la compilación de pruebas (perfil `sdkconfig.esp32-pruebas`), que trae el comando `crash`, y el servidor con la línea `coredump` en la ACL del broker.

1. Subir a la página el `.bin` de esa compilación y guardar el `radar-node.elf` del mismo build.
2. En la página, en la tarjeta «Fallas», tocar «Provocar falla de prueba». Por la consola del nodo se ve el panic (`StoreProhibited`), el reinicio y, al arrancar, `coredump_found size=...`.
3. Tiene que aparecer la alerta «se reinició por una falla...», el diagnóstico con `último reinicio: panic` y, cuando llegó todo, el volcado en la tarjeta. En el log del nodo: «core dump de la última falla enviado al servidor».
4. Descargar el volcado y leerlo:

   ```sh
   idf.py -B build-esp32 coredump-info --core <archivo>.bin
   ```

   Tiene que mostrar la tarea `commands` y la pila de llamadas hasta `crash_now` en `commands.c`.
5. Reiniciar el nodo: no tiene que volver a mandar nada (la partición quedó borrada).

| Fecha | Placa | Firmware | Resultado |
|---|---|---|---|
| 18/12/2026 | ESP32-WROOM-32 v1.0 (pruebas) | 0.4.0-esp32.3-coredump | OK: volcado de 20.612 bytes en 41 partes, entero a los 12,6 s del arranque, leído con el ELF y sin reenvíos después de reiniciar |

Detalles:

- La placa se actualizó por OTA desde el servidor y pasó el autotest en 8 s. Al arrancar, la partición `coredump` estaba vacía y no mandó nada.
- El comando `crash` (el mismo que manda el botón de la página) colgó la tarea `commands` con `StoreProhibited`. ESP-IDF guardó 20.612 bytes en 0,3 s y la placa arrancó con `reset=panic`. Al segundo del arranque la consola mostró `coredump_found` con el mismo sha256 que guardó después el servidor.
- Al reconectarse llegaron el resumen y la alerta «se reinició por una falla: StoreProhibited en la tarea commands (pc 0x400daba2)». La ingesta no registró partes repetidas: no hizo falta reenviar nada. El sha256 del ELF del volcado coincidió con el del firmware subido.
- El archivo descargado de la API tenía el mismo sha256. `idf.py coredump-info` mostró `crash_now()` en `commands.c:91`, llamada desde `do_crash`, `execute` y `commands_task`, y el estado de las otras tareas.
- Después de `reboot`, la placa arrancó con `reset=sw`, sin `coredump_found`, y el servidor siguió con un solo volcado y sin alertas nuevas.
- La cola de eventos no perdió nada con la falla: 27 eventos (seq 1847 a 1873), ninguno perdido ni repetido. Los 4 que llegaron tarde (hasta 12 s) son los de la falla y el reinicio. La primera revisión con `--since` marcó un hueco falso: los eventos 1706 y 1707, de la prueba con corte de energía, no traen `ts` porque la placa todavía no tenía hora. Desde entonces, `tools/faults` ubica por su `seq` los eventos sin `ts`.

### Broker detenido 10 minutos

Lo que verifica: que los eventos generados sin broker esperan en la cola del nodo y llegan después, sin que falte ni se repita ninguno ([ADR 0005](decisions/0005-cola-de-eventos.md)).

Se hace con la placa de pruebas (perfil `sdkconfig.esp32-pruebas`), que trae el radar simulado: una persona entra y sale cada 30 s, unos 4 eventos por minuto. Durante la prueba la página no recibe datos de ningún dispositivo.

1. Con el nodo conectado, anotar la hora (`date +%s`) y esperar un par de eventos.
2. En la Pi, detener el broker: `cd ~/occupancy-radar/server && docker compose stop mosquitto`.
3. Esperar 10 minutos. Por la consola del nodo se ve cómo crece la cola (`eventq len=...` cada 30 s).
4. Volver a levantar el broker: `docker compose start mosquitto`. El nodo se reconecta y vacía la cola: en el `diag` siguiente `queue_len` vuelve a 0.
5. Revisar los eventos con [`tools/faults`](../tools/faults/README.md), desde la hora del paso 1:

   ```sh
   ssh pi 'docker exec occupancy-radar-redis-1 redis-cli --json XRANGE events:<id> - +' > eventos.json
   python -m tools.faults events eventos.json --since <hora del paso 1>
   ```

   Tiene que decir `OK`, con unos 40 eventos que llegaron tarde.

Variante con corte de energía: desenchufar el nodo durante el paso 3 y volver a enchufarlo. Al arrancar, la consola dice cuántos eventos recuperó de la flash (`eventq_open recovered=...`). El resultado tiene que ser el mismo: los eventos confirmados después del último `ack` guardado se vuelven a mandar y el servidor descarta la copia.

| Fecha | Placa | Firmware | Prueba | Resultado |
|---|---|---|---|---|
| 18/12/2026 | ESP32-WROOM-32 v1.0 (pruebas) | 0.4.0-esp32.1-cola | Broker detenido 10 min 8 s | OK: 48 eventos (seq 1307 a 1354), 42 esperaron en la cola hasta 631 s, ninguno perdido ni repetido |
| 18/12/2026 | ESP32-WROOM-32 v1.0 (pruebas) | 0.4.0-esp32.2-cola | Corte de energía de 19 s con el broker detenido 5 min 14 s | OK: 27 eventos (seq 1694 a 1720), 12 recuperados de la flash después del corte, ninguno perdido ni repetido |

Detalles de la prueba del broker detenido 10 minutos:

- La placa se actualizó por OTA desde el servidor (28 s) y la primera vez formateó la partición `eventq`, que nunca se había usado.
- Al volver el broker, el nodo se reconectó a los 13 s y mandó los 42 eventos de la cola. La ingesta se reconectó 16 s después que el nodo (espera hasta 30 s entre intentos): mientras tanto el broker le guardó los eventos, porque su sesión es persistente (`clean_session=False`) y mosquitto guarda las sesiones en disco. La ingesta no descartó ningún repetido: no hizo falta reenviar nada.
- Después de la prueba: `queue_len` 0, `dropped` 0, sin reinicios y con un mínimo de 124 KB de heap libre.
- En esa versión, la consola solo mostraba `eventq len=...` con el broker conectado; desde la 0.4.0-esp32.2, el largo de la cola también se muestra sin broker.

Detalles de la prueba con corte de energía:

- Antes, la placa se actualizó por OTA a la 0.4.0-esp32.2-cola. Al arrancar recuperó 2 eventos que el broker ya había confirmado pero cuyo `ack` todavía no estaba guardado: los volvió a mandar y la ingesta descartó las dos copias (`duplicate` en su log). Es el caso que cubre el `seq`.
- Con el broker detenido, la cola llegó a 12 eventos y se desenchufó la placa 19 s. Arrancó con `reset=power_on`, `eventq_open recovered=12` y siguió con el `seq` siguiente (1706), sin saltos.
- Al volver el broker, el nodo se reconectó a los 25 s y mandó los 21 eventos de la cola. Esta vez la ingesta se reconectó antes que el nodo.
- Después de la prueba: `queue_len` 0, `dropped` 0 y un mínimo de 129 KB de heap libre. En Redis, los 421 eventos de toda la jornada (seq 1300 a 1720, con dos OTA, dos cortes del broker y el corte de energía) están completos y sin repetidos.
