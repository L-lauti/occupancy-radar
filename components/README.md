# Componentes

Componentes ESP-IDF compartidos, que usan las apps de `firmware/`.

Regla: la lógica pura va en archivos sin headers de ESP-IDF, para que `tests/host` pueda compilarla y probarla en la PC. El código que depende de ESP-IDF (drivers, tareas, NVS, red) queda en archivos aparte.

| Componente | Función | Fase | Estado |
|---|---|---|---|
| `devcfg` | Identidad del dispositivo (`device_id`); configuración en NVS y remota con versión | 0, 3, 5 | identidad lista |
| `ld2450` | Parser de tramas por streaming, armado de comandos, parser de ACK | 1 | planificado |
| `occupancy` | Tiempo de confirmación, histéresis, zonas, eventos de cambio de conteo | 2 | planificado |
| `event_queue` | Cola de eventos persistente en LittleFS, vaciado en orden, descarte del más viejo | 3 | planificado |
| `net` | Wi-Fi, reconexión con backoff, aprovisionamiento | 3 | planificado |
| `mqtt_link` | Cliente esp-mqtt, mTLS, LWT, esquema de topics | 3 | planificado |
| `ota` | OTA por HTTPS, verificación del manifiesto, autotest y rollback | 5 | planificado |
| `diag` | Recolección de diagnóstico | 5 | planificado |
