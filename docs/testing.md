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

## Python

```sh
python -m venv .venv
. .venv/bin/activate          # Windows: .venv\Scripts\activate
pip install -r requirements-dev.txt
ruff check . && ruff format --check . && pytest
```

## En el hardware

La nota de demo de cada fase, en [`docs/demo/`](demo/), lista lo que hay que verificar en una placa real. Las pruebas de fallas (broker caído, Wi-Fi caído, corte de energía durante una OTA, radar desconectado) se registran aquí a partir de la fase 8.
