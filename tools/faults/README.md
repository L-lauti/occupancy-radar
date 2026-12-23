# Pruebas de fallas

Por ahora una sola herramienta: revisar los eventos que guardó el servidor después de una falla (broker detenido, corte de energía del nodo) y verificar lo que promete la cola de eventos ([ADR 0005](../../docs/decisions/0005-cola-de-eventos.md)):

- que no falte ningún `seq`;
- que ninguno esté dos veces;
- que estén guardados en orden.

También dice cuántos eventos llegaron tarde, es decir, los que esperaron en la cola del nodo, y cuánto tardaron. El broker se detiene a mano; los pasos están en [Pruebas](../../docs/testing.md#broker-detenido-10-minutos).

## Uso

Los eventos se sacan de Redis en la Pi y se revisan en la PC:

```sh
ssh pi 'docker exec occupancy-radar-redis-1 redis-cli --json XRANGE events:occ-a1b2c3 - +' > eventos.json
python -m tools.faults events eventos.json --since 1797600000
```

También acepta lo que devuelve la API (`GET /api/devices/{id}/events?limit=500`) y `-` para leer de stdin.

| Opción | Para qué |
|---|---|
| `--since` | Solo los eventos con `ts` (la hora del nodo, en segundos epoch) desde ese valor. Sirve para no mirar los de pruebas anteriores. Los que el nodo generó antes de tener hora no traen `ts`: entran si su `seq` es posterior al primer evento del rango. |
| `--from-seq` | Solo los eventos desde ese `seq`. |
| `--late` | Desde cuántos segundos entre `ts` y `rx` (la hora en que llegó al servidor) un evento cuenta como tarde. Por defecto 5. |

Sale con 0 si está todo bien, 1 si falta, se repite o está fuera de orden algún evento, o si no hay eventos en el rango, y 2 si el archivo no se entiende. Esta es la salida de la prueba del broker detenido 10 minutos del 18/12/2026, con `--since` en la hora en que se detuvo el broker:

```
eventos: 48, seq 1307 a 1354
faltan: 0
repetidos: 0
fuera de orden: 0
llegaron tarde: 42, generados entre las 16:44:46 y las 16:54:54, hasta 631 s después
OK: no se perdió ni se repitió ningún evento
```

El servidor guarda los últimos 1000 eventos de cada dispositivo (`STREAM_MAX`): una prueba más larga hay que revisarla por partes con `--since`. El procedimiento completo de la prueba del broker detenido está en [docs/testing.md](../../docs/testing.md#fallas).
