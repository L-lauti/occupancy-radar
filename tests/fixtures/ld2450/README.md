# Capturas del LD2450 para los tests

Cada `.bin` son bytes tal como salen de la UART del radar, sin nada agregado. Los leen los tests del parser en C (`tests/host/test_ld2450.c`) y se pueden resumir con:

```sh
python -m tools.capture --summary tests/fixtures/ld2450/<archivo>.bin
```

| Archivo | Origen | Contenido |
|---|---|---|
| `sim-ghost-corrupt.bin` | `python -m tools.sim --scenario ghost --seconds 60 --seed 42 --corrupt 0.05 --out ...` | 60 s del escenario con un reflejo, con el 5 % de las tramas dañadas: basura entre tramas, un bit cambiado o la trama cortada |

Si se regenera un archivo, hay que actualizar los valores esperados del test con lo que da `--summary`: los dos parsers tienen que coincidir.

Las capturas del radar real se graban con `tools/capture` en `captures/local/` (está en el `.gitignore`) y se copian acá solo las que se usan en un test, con su `.json` al lado.
