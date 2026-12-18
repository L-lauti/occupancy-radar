# Captura de tramas

Graba los bytes que manda el LD2450 por la UART, tal como llegan, para reproducirlos después en los tests. Junto a cada captura escribe un `.json` con el puerto, los baudios, la fecha, la nota y un resumen: tramas válidas e inválidas, bytes descartados, cuántas tramas traían 0, 1, 2 o 3 objetivos y el alcance máximo visto.

## Uso

Con un adaptador USB-UART de 3,3 V conectado al radar (TX del radar al RX del adaptador, masas unidas) y `requirements-dev.txt` instalado:

```sh
# 30 s con una persona caminando
python -m tools.capture --port COM5 --seconds 30 --out captures/local/una-persona.bin --note "una persona camina de frente a 2 m"

# Volver a ver el resumen de una captura
python -m tools.capture --summary captures/local/una-persona.bin
```

| Opción | Para qué |
|---|---|
| `--port PUERTO` / `--summary ARCHIVO` | Grabar desde un puerto serie, o resumir una captura que ya existe. |
| `--out` | Archivo `.bin` de salida (obligatorio con `--port`). El `.json` se escribe al lado. |
| `--seconds` | Duración de la grabación (por defecto 30). |
| `--baud` | Baudios (por defecto 256000). |
| `--note` | Qué había frente al radar: se guarda en el `.json`. |

Las capturas van a `captures/local/`, que está en el `.gitignore`. Solo las que se usan en los tests se copian, con su `.json`, a [`tests/fixtures/ld2450/`](../../tests/fixtures/ld2450/README.md).

El resumen usa el mismo parser en Python que el simulador (`tools/sim/frames.py`), así que una captura con muchas tramas inválidas o bytes descartados avisa de un problema de cableado o de baudios antes de usarla en un test.
