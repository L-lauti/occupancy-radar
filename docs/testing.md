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

## Python

```sh
python -m venv .venv
. .venv/bin/activate          # Windows: .venv\Scripts\activate
pip install -r requirements-dev.txt
ruff check . && ruff format --check . && pytest
```

## En el hardware

La nota de demo de cada fase, en [`docs/demo/`](demo/), lista lo que hay que verificar en una placa real. Las pruebas de fallas (broker caído, Wi-Fi caído, corte de energía durante una OTA, radar desconectado) se registran aquí a partir de la fase 8.
