# Componentes

Componentes ESP-IDF compartidos, que usan las apps de `firmware/`.

Regla: la lógica pura va en archivos sin headers de ESP-IDF, para que `tests/host` pueda compilarla y probarla en la PC. El código que depende de ESP-IDF (drivers, tareas, NVS, red) queda en archivos aparte.

| Componente | Función | Fase | Estado |
|---|---|---|---|
| `devcfg` | Identidad del dispositivo (`device_id`); credenciales y Wi-Fi de la partición `certs` | 0, 2 | listo, probado en el ESP32-C3 |
| `ld2450` | Parser de tramas por streaming, armado de comandos, parser de ACK | 2 | listo, probado con el radar real |
| `occupancy` | Seguimiento entre tramas, tiempo de confirmación y de espera, zonas excluidas y áreas con histéresis, línea de paso, eventos de cambio de conteo, objetivos trabados y suavizado del punto que se muestra. Probado en la PC con escenarios grabados del simulador | 3, 5 | listo, probado con el radar real |
| `event_queue` | Cola de eventos persistente en archivos en anillo con CRC por registro, vaciado en orden, descarte del archivo más viejo, recuperación después de un corte de energía ([ADR 0005](../docs/decisions/0005-cola-de-eventos.md)). Solo stdio: tiene tests en la PC | 4 | lista; probada con el broker detenido y cortes de energía, en la placa de pruebas y en el ESP32-C3 |
| `net` | Wi-Fi en modo estación con potencia configurable, reconexión con backoff y jitter | 2 | listo, probado en el ESP32-C3 |
| `mqtt_link` | Cliente esp-mqtt con mTLS, LWT y reconexión con backoff; aviso de cada PUBACK para la cola de eventos y el core dump; armado de los payloads del contrato (`mqtt_msg.c`, con tests en la PC) | 2, 4 | listo, probado en el ESP32-C3 |
| `ota` | OTA por HTTPS con control del encabezado, sha256 y firma; autotest y rollback; respuesta guardada entre reinicios. La lógica pura (`ota_check.c`) tiene tests en la PC | 2, 5 | listo; OTA, firma inválida y vuelta atrás probadas en el ESP32-C3 |

La tarea que lee el radar por la UART1 y alimenta el parser está en la app (`firmware/radar-node/main/radar.c`), no en el componente: así `ld2450` no depende del driver de la UART y se prueba entero en la PC.

El diagnóstico periódico, el log remoto, los comandos y el envío del core dump también viven en la app (`publisher.c`, `remote_log.c`, `commands.c`, `coredump.c`): juntan datos de varios componentes y del radar, así que no tiene sentido que sean un componente aparte. Los payloads del core dump se arman en `mqtt_msg.c`, con tests en la PC ([ADR 0006](../docs/decisions/0006-core-dump-por-mqtt.md)).
