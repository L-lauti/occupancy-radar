# Pruebas de fallas

Por ahora una sola herramienta: revisar los eventos que guardó el servidor después de una falla (broker detenido, corte de energía del nodo) y verificar lo que promete la cola de eventos ([ADR 0005](../../docs/decisions/0005-cola-de-eventos.md)):

- que no falte ningún `seq`;
- que ninguno esté dos veces;
- que estén guardados en orden.

También dice cuántos eventos llegaron tarde, es decir, los que esperaron en la cola del nodo, y cuánto tardaron. Detener el broker y cortar la red solos queda para la fase 8.

## Uso

Los eventos se sacan de Redis en la Pi y se revisan en la PC:

```sh
ssh pi 'docker exec occupancy-radar-redis-1 redis-cli --json XRANGE events:occ-a1b2c3 - +' > eventos.json
python -m tools.faults events eventos.json --since 1797600000
```

También acepta lo que devuelve la API (`GET /api/devices/{id}/events?limit=500`) y `-` para leer de stdin.

| Opción | Para qué |
|---|---|
| `--since` | Solo los eventos con `ts` (la hora del nodo, en segundos epoch) desde ese valor. Sirve para no mirar los de pruebas anteriores. |
| `--from-seq` | Solo los eventos desde ese `seq`. |
| `--late` | Desde cuántos segundos entre `ts` y `rx` (la hora en que llegó al servidor) un evento cuenta como tarde. Por defecto 5. |

Sale con 0 si está todo bien, 1 si falta, se repite o está fuera de orden algún evento, o si no hay eventos en el rango, y 2 si el archivo no se entiende. Así se ve la salida (los números son de ejemplo):

```
eventos: 63, seq 1203 a 1265
faltan: 0
repetidos: 0
fuera de orden: 0
llegaron tarde: 40, generados entre las 15:02:11 y las 15:11:41, hasta 598 s después
OK: no se perdió ni se repitió ningún evento
```

El servidor guarda los últimos 1000 eventos de cada dispositivo (`STREAM_MAX`): una prueba más larga hay que revisarla por partes con `--since`. El procedimiento completo de la prueba del broker detenido está en [docs/testing.md](../../docs/testing.md#fallas).
