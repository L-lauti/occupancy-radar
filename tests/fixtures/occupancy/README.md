# Escenarios grabados para la lógica de ocupación

Cada escenario son dos archivos con el mismo nombre:

- `.bin`: los bytes de la UART del radar, como en `tests/fixtures/ld2450`.
- `.truth`: una línea por trama con el byte del `.bin` donde termina esa trama y cuántas personas hay de verdad, por ejemplo `179777 1`. Las personas se cuentan antes de dañar la trama o de esconder a alguien, y sin los reflejos: es lo que tendría que contar el nodo.

Los lee `tests/host/test_occupancy.c`. La trama `i` llega en `i * 100` ms. Para cada escenario el test mide:

- **Fuera de tiempo:** tramas en las que el conteo no coincide con ninguna verdad de los últimos 3 s. Entrar demora 1,3 s (confirmar y asentar) y salir 2,8 s (sostener y asentar).
- **Parpadeos:** el conteo va y vuelve en menos de 3 s hacia un valor que la verdad no tuvo en ese rato. Si alguien sale y otro entra enseguida, el conteo baja y sube con retraso: eso sigue a la realidad y no cuenta.
- **Eventos:** no puede haber más cambios de conteo que cambios en la verdad.

| Escenario | Comando (`python -m tools.sim ... --out <nombre>.bin --truth <nombre>.truth`) | Qué prueba |
|---|---|---|
| `empty-corrupt` | `--scenario empty --seconds 30 --seed 1 --corrupt 0.05` | Sala vacía con el 5 % de las tramas dañadas: ni un objetivo, ni un evento. |
| `still-corrupt` | `--scenario still --seconds 60 --seed 2 --corrupt 0.05` | 3 personas sentadas: un solo evento, de 0 a 3, a los 1,3 s. |
| `people-dropout` | `--scenario people --seconds 600 --seed 3 --dropout 0.03 --corrupt 0.02` | 10 minutos de 0 a 3 personas que entran y salen; el radar deja de ver a alguien hasta 1,5 s en el 3 % de las tramas. |
| `ghost-corrupt` | `--scenario ghost --seconds 300 --seed 4 --corrupt 0.05` | Personas caminando y un reflejo fijo en (1500, 4200) mm, tapado con `exclude=1300,4000,1700,4400`. |

`tests/tools/test_sim.py` vuelve a generar cada escenario con su comando y lo compara byte a byte: si el simulador cambia y deja de repetirlos, ese test falla. En ese caso hay que regenerarlos con los comandos de la tabla y revisar los números que imprime `test_occupancy`.
