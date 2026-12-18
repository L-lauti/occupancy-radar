# Componentes

Componentes ESP-IDF compartidos, que usan las apps de `firmware/`.

Regla: la lógica pura va en archivos sin headers de ESP-IDF, para que `tests/host` pueda compilarla y probarla en la PC. El código que depende de ESP-IDF (drivers, tareas, NVS, red) queda en archivos aparte.

| Componente | Función | Fase | Estado |
|---|---|---|---|
| `devcfg` | Identidad del dispositivo (`device_id`); configuración en NVS y remota con versión | 0, 2, 4 | identidad lista |
| `ld2450` | Parser de tramas por streaming, armado de comandos, parser de ACK | 2 | listo, falta probarlo con el radar real |
| `occupancy` | Tiempo de confirmación, histéresis, zonas, eventos de cambio de conteo | 3 | planificado |
| `event_queue` | Cola de eventos persistente en LittleFS, vaciado en orden, descarte del más viejo | 4 | planificado |
| `net` | Wi-Fi, reconexión con backoff; aprovisionamiento por BLE | 2, 4 | planificado |
| `mqtt_link` | Cliente esp-mqtt, mTLS, LWT, esquema de topics | 2 | planificado |
| `ota` | OTA por HTTPS, verificación de la firma, autotest y rollback | 2 | planificado |
| `diag` | Recolección de diagnóstico; core dump de la última falla | 2, 4 | planificado |

La tarea que lee el radar por la UART1 y alimenta el parser está en la app (`firmware/radar-node/main/radar.c`), no en el componente: así `ld2450` no depende del driver de la UART y se prueba entero en la PC.
