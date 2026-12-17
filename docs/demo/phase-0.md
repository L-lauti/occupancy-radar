# Demo de la fase 0: base

## Qué mostrar

1. Un pull request con todos los jobs del CI en verde: build del firmware, tope de tamaño de la app, tests en la PC con sanitizers, ruff + pytest, gitleaks.
2. El resumen del job del build del firmware, con el tamaño de la app frente a su slot OTA.
3. Una placa flasheada desde un clon limpio, que escribe en el log su identidad y el latido.

## Cómo reproducirlo

```sh
git clone <repo> && cd occupancy-radar/firmware/radar-node
idf.py build
idf.py -p <PUERTO> flash monitor
```

Salida esperada:

```
I (...) radar-node: boot device_id=occ-xxxxxx fw=v0.1.0 idf=v5.5.7 reset=... partition=ota_0
I (...) radar-node: chip esp32c3 rev v0.x, 1 core(s), wifi ble emb_flash, flash 4 MB
I (...) radar-node: heap free=... min_free=...
I (...) radar-node: alive uptime_s=10 heap_free=... heap_min_free=...
```

Después, apretar el botón RST de la placa y anotar el `reset=` del arranque siguiente. Los valores de `reset=` que se ven en la placa real se registran en la issue de la fase 0.

## Estado

- [ ] CI en verde en el pull request de la fase 0
- [ ] Flasheada y escribiendo en el log en un ESP32-C3 Super Mini real (pendiente: la placa todavía no llegó)
