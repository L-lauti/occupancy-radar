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

El suavizado del punto que se muestra y el filtro de objetivos trabados tienen sus propios tests: una persona sentada que tiembla, una que camina y se para, un objetivo repetido idéntico en cualquier ranura y una persona quieta que nunca se descarta. Con el radar real se comparó la telemetría del ESP32-C3 antes y después del filtro (22/12/2026, una persona sentada a 1 m que después entra y sale): el punto quedó en el mismo lugar entre dos muestras seguidas el 65 % de las veces (antes, el 4 %) y, sentada, la persona tiembla 1 a 2 cm en vez de 5. En esa prueba el radar no se trabó cuando la persona salía, así que el filtro de objetivos trabados todavía no se vio actuar con el radar real (`frozen=0`).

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

Las pruebas de fallas en placas reales se registran aquí.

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

### OTA y rollback en el ESP32-C3 con el radar real

Lo que verifica: que una imagen firmada con otra clave se rechaza, que una buena queda instalada después del autotest, y que una que no pasa el autotest vuelve sola a la anterior y el nodo sigue andando.

Se hace con el ESP32-C3 armado con el LD2450, sin radar simulado. Las imágenes de prueba son la misma compilación con otra versión (`CONFIG_APP_PROJECT_VER_FROM_CONFIG=y` y `CONFIG_APP_PROJECT_VER`), porque el nodo no acepta una OTA de la versión que ya tiene. La que tiene que fallar lleva el RX del radar en un pin libre (`CONFIG_RADAR_NODE_LD2450_RX_GPIO=10`): arranca, se conecta, pero el autotest no ve tramas. Todas se suben a la página y se mandan desde ahí, como una actualización normal.

| Fecha | Placa | De → a | Prueba | Resultado |
|---|---|---|---|---|
| 22/12/2026 | ESP32-C3 rev v0.4 con LD2450 | 0.5.0 → imagen firmada con otra clave | firma inválida | OK: «Secure boot signature verification failed», la OTA queda en `failed` al 90 % y sigue la 0.5.0 |
| 22/12/2026 | ESP32-C3 rev v0.4 con LD2450 | 0.5.0 → prueba 1 | imagen buena | OK: autotest aprobado a los 18,8 s del arranque y OTA en `done` |
| 22/12/2026 | ESP32-C3 rev v0.4 con LD2450 | prueba 1 → prueba 2, sin tramas | autotest que falla | **Falla**: vuelve a la prueba 1 pero queda reiniciándose (ver abajo) |
| 22/12/2026 | ESP32-C3 rev v0.4 con LD2450 | prueba 3 (con el arreglo) → prueba 4, sin tramas | reinicio desde la página durante el autotest | OK: vuelve a la prueba 3, informa `failed` y sigue contando |
| 22/12/2026 | ESP32-C3 rev v0.4 con LD2450 | prueba 3 → prueba 4, sin tramas | autotest que falla | OK: `selftest_failed` («sin tramas del radar») a los 122 s, vuelve a la prueba 3, informa `failed` y sigue contando |
| 22/12/2026 | ESP32-C3 rev v0.4 con LD2450 | prueba 5 → 0.6.0 | versión publicada | OK: autotest aprobado a los 8 s del arranque, arranca en `ota_1` y los eventos siguen sin saltos (`seq` 80 → 81) |

Detalles:

- Con la prueba 2, el autotest falló a los 2 minutos como tenía que fallar, pero al buscar a qué versión volver la tarea del autotest desbordó su pila (4 KB). El bootloader igual volvió a la prueba 1 (en `otadata` la prueba 2 quedó `ABORTED`, no `INVALID`), y desde ahí cada arranque terminaba en «Stack protection fault» en la tarea `main`, unas dos veces por segundo, justo después de `esp_image: Verifying image signature...`.
- La causa: con las imágenes firmadas (`CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT`), `esp_ota_get_last_invalid_partition()` y `esp_ota_check_rollback_is_possible()` verifican la firma RSA de la otra imagen, y eso usa varios KB de pila. `ota_boot()` llama a la primera en la tarea `main` (3,5 KB por defecto) en cada arranque, para informar qué versión falló. La versión 0.5.0 tiene el mismo problema: cualquier rollback deja al nodo reiniciándose hasta que se lo graba por USB.
- Para sacarlo del bucle se dejó el chip en el bootloader de la ROM (`esptool --after no-reset`), se leyeron `otadata` y el core dump, y se grabó por USB la prueba 3, firmada, solo en la partición de la prueba 1 (`ota_1`). La NVS y `otadata` no se tocaron. Arrancó sin falla, informó la OTA pendiente como `failed` («la versión v0.5.1-prueba.2 no arrancó bien») y volvió a conectarse.
- El arreglo: la pila de `main` y la del autotest pasan a 8 KB, como la tarea de la OTA, que también verifica la firma. En el C3, después de verificar la firma de la imagen inválida, a `main` le quedan 4.056 bytes libres (`stack_min_free` en la línea `boot` del log).
- Por qué no lo vio ninguna prueba anterior: el rollback solo se había probado con el dispositivo virtual ([fase 1](demo/phase-1.md)), que no verifica firmas. En la WROOM de pruebas se probaron OTAs buenas, cortes de energía y core dumps, pero nunca un autotest que falla.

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
| 22/12/2026 | ESP32-C3 rev v0.4 con LD2450 | 0.5.1-prueba.5 | Broker detenido 5 min 3 s, con dos cortes de energía (23 s y 11 s) | OK: 15 eventos (seq 64 a 78), 5 recuperados de la flash después del segundo corte, ninguno perdido ni repetido |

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

Detalles de la prueba con el ESP32-C3:

- Con el radar real los eventos salen solo cuando alguien entra o sale: se generaron entrando y saliendo de la habitación mientras el broker estaba detenido.
- El primer corte fue con la cola vacía: el nodo arrancó con `eventq_open recovered=0` y siguió con el `seq` 65. El segundo, con 5 eventos en la cola (65 a 69): los recuperó de la flash y siguió con el 70, sin saltos. El diagnóstico informó `reset_reason` `power_on`.
- Los 4 eventos generados en los primeros 30 s después de cada corte (65, 66, 70 y 71) no traen `ts` porque el nodo todavía no tenía hora, así que la revisión se hizo con `--from-seq 64` en vez de `--since`. Los 7 que traen hora llegaron tarde, hasta 252 s.
- Al volver el broker, el nodo tardó 36 s en reconectarse: sin broker espacia los reintentos, y el último había sido 43 s después del anterior. La ingesta se reconectó 7 s antes que el nodo.
- Después de la prueba: `queue_len` 0, `dropped` 0 y un mínimo de 104 KB de heap libre.
