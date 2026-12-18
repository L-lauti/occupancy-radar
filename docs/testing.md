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

| Fecha | Placa | Firmware | Resultado |
|---|---|---|---|
| | ESP32-WROOM-32 v1.0 (pruebas) | | pendiente |
