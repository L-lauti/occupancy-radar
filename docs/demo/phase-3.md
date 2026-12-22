# Demo de la fase 3: lógica de ocupación

## Qué mostrar

1. Por qué hace falta: en una captura del simulador con un reflejo fijo y una persona que el radar pierde de vista, contar los objetivos de cada trama hace que el conteo salte. La explicación y los resultados están en [design.md](../design.md#lógica-de-ocupación).
2. Los tests en la PC: los cuatro escenarios grabados pasan por la lógica y se comparan con cuántas personas hay de verdad en cada trama. Cada uno imprime sus tramas, eventos, tramas fuera de tiempo y parpadeos (cero en todos).
3. La página con el dispositivo virtual o con el nodo: el conteo es el de la lógica, y lo que el radar ve pero no cuenta aparece como un círculo hueco, con «no» en la tabla de objetivos.
4. Zonas en el menuconfig (`radar-node` → `Ocupacion`): una zona excluida sobre un reflejo, un área con nombre que manda `zone_changed` y una línea de paso que manda `line_crossed`. Los eventos aparecen en la tarjeta de eventos de la página.

## Cómo reproducirlo

Tests en la PC (ver [docs/testing.md](../testing.md)):

```sh
cmake -S tests/host -B build-host
cmake --build build-host
ctest --test-dir build-host -R occupancy --output-on-failure -V | grep "tramas,"
```

Para grabar un escenario nuevo con su verdad, por ejemplo con más pérdidas de las que tienen los grabados:

```sh
python -m tools.sim --scenario people --seconds 300 --seed 7 --dropout 0.1 \
  --out personas.bin --truth personas.truth
```

En el nodo, las zonas se escriben en el menuconfig (`idf.py -C firmware/radar-node menuconfig`), por ejemplo:

```
exclude=1300,4000,1700,4400;area:escritorio=-1000,500,1000,2500;line=-1500,1000,1500,1000
```

Cada 30 s, junto con el diagnóstico, el nodo escribe en la consola los contadores de la lógica (`occupancy count=... rejected=... excluded=... frozen=... confirmed=... handovers=...`), que sirven para ajustar los tiempos y las zonas en el lugar.

## Estado

- [x] Tests de cada regla y de los cuatro escenarios grabados, sin parpadeos
- [x] El firmware compila para el ESP32-C3 con la lógica en la tarea `publisher`
- [x] Página revisada con objetivos contados y sin contar, y con eventos de zona y de línea de paso
- [ ] Probado con el radar real: falta la placa
