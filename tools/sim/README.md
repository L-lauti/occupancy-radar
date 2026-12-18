# Simulador del LD2450

Genera tramas del HLK-LD2450 a partir de escenarios y las escribe en un archivo o en un puerto serie. Sirve para probar el parser y el firmware sin el radar, y para tener datos repetibles en los tests.

Por el puerto serie, además, contesta los comandos como el radar: habilitar y terminar la configuración, versión de firmware, modo de seguimiento, baudios, Bluetooth, filtro de zonas y reinicio. Fuera del modo configuración rechaza todos los comandos; falta confirmar con el radar real si se comporta igual.

## Escenarios

| Escenario | Qué hay frente al radar |
|---|---|
| `empty` | Nadie. Todas las tramas llegan sin objetivos. |
| `people` | De 0 a 3 personas que entran, caminan por el campo del radar y salen (el mismo modelo que el dispositivo virtual). |
| `still` | 3 personas sentadas que casi no se mueven. |
| `ghost` | Personas caminando y además un reflejo fijo en (1500, 4200) mm que aparece y desaparece. |

`--corrupt 0.05` daña el 5 % de las tramas: basura antes de la trama, un bit cambiado o la trama cortada. `--dropout 0.03` hace que, en el 3 % de las tramas, el radar deje de ver a una de las personas entre 1 y 15 tramas, como pasa con alguien quieto o tapado por otro.

## Uso

Desde la raíz del repositorio, con `requirements-dev.txt` instalado:

```sh
# 60 s a un archivo, siempre iguales gracias a la semilla
python -m tools.sim --scenario ghost --seconds 60 --seed 42 --corrupt 0.05 --out ghost.bin

# Con cuántas personas hay de verdad en cada trama, para los tests de components/occupancy
python -m tools.sim --scenario people --seconds 600 --seed 3 --dropout 0.03 --corrupt 0.02 \
    --out people.bin --truth people.truth

# Sin fin, a un adaptador USB-UART conectado al ESP32-C3
python -m tools.sim --port COM5 --scenario people -v
```

| Opción | Para qué |
|---|---|
| `--out ARCHIVO` / `--port PUERTO` | Destino: un archivo o un puerto serie (`COM5`, `/dev/ttyUSB0` o una URL de pyserial como `loop://`). Uno de los dos. |
| `--scenario` | Uno de los escenarios de la tabla (por defecto `people`). |
| `--seconds` | Duración. Con `--out` vale 60 si no se indica; con `--port` sigue hasta Ctrl+C. |
| `--baud` | Baudios del puerto (por defecto 256000, como el radar). |
| `--seed` | Semilla del azar: la misma semilla da exactamente los mismos bytes. |
| `--corrupt` | Fracción de tramas dañadas, de 0 a 1. |
| `--dropout` | Probabilidad por trama, de 0 a 1, de que el radar deje de ver a una persona un rato. |
| `--truth ARCHIVO` | Solo con `--out`: una línea por trama con el byte donde termina y cuántas personas hay de verdad, sin los reflejos (formato en `tests/fixtures/occupancy/README.md`). |
| `-v` | Escribe en el log cada comando recibido y su respuesta. |

## Con la Raspberry Pi como radar

`server/pi/setup.sh` deja libre la UART PL011 de GPIO14/15 (`/dev/serial0`). Conexiones con el ESP32-C3 Super Mini, siempre a 3,3 V y con las masas unidas:

| Raspberry Pi | ESP32-C3 Super Mini |
|---|---|
| GPIO14 (TX, pin 8) | GPIO20 (RX de UART1) |
| GPIO15 (RX, pin 10) | GPIO21 (TX de UART1) |
| GND (pin 6) | GND |

```sh
python -m tools.sim --port /dev/serial0 --scenario people -v
```

El protocolo está implementado en `frames.py` (armar y separar tramas, con las mismas reglas de resincronización que el parser en C de `components/ld2450`), los escenarios en `scenarios.py` y las respuestas a los comandos en `radar.py`.
