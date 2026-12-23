# 0002. Mapa de particiones de la flash para el nodo radar de 4 MB

- Estado: aceptada
- Fecha: 2026-12-17

## Contexto

El ESP32-C3 Super Mini tiene 4 MB de flash y no tiene PSRAM. El firmware necesita dos slots OTA y lugar para la configuración, los certificados de cada dispositivo, una cola de eventos persistente y los volcados de fallas (core dumps).

La tabla de particiones y el bootloader **no se pueden actualizar por OTA**. Lo que se flashee en el primer despliegue en campo queda para toda la vida del dispositivo, así que el mapa se decide ahora, dejando lugar para las fases siguientes.

## Decisión

Tabla: [`firmware/radar-node/partitions.csv`](../../firmware/radar-node/partitions.csv). El bootloader está en `0x0` y la tabla de particiones en `0x8000`.

| Nombre | Tipo / subtipo | Offset | Tamaño | Uso |
|---|---|---|---|---|
| `nvs` | data / nvs | 0x9000 | 48 KB | Credenciales Wi-Fi, configuración del dispositivo, contador `seq` de eventos. Las páginas extra reparten el desgaste de las escrituras frecuentes de `seq`. |
| `otadata` | data / ota | 0x15000 | 8 KB | Qué slot OTA arranca y el estado del rollback. |
| `phy_init` | data / phy | 0x17000 | 4 KB | Datos de calibración de RF (estándar). |
| `nvs_keys` | data / nvs_keys | 0x18000 | 4 KB | Reservada para las claves de cifrado del NVS con el esquema basado en el cifrado de la flash. ESP-IDF también tiene un esquema basado en HMAC, para chips con periférico HMAC, que no necesita esta partición; la elección se hace al cifrar la flash, y reservar 4 KB ahora deja abiertas las dos opciones. |
| `certs` | data / nvs | 0x19000 | 28 KB | Certificado de la CA, certificado del dispositivo y clave privada, escritos por `tools/provision`. Hay lugar para dos juegos de certificados durante una rotación. Se cifra junto con la flash. |
| `ota_0` | app / ota_0 | 0x20000 | 1792 KB | Slot A de la app. |
| `ota_1` | app / ota_1 | 0x1E0000 | 1792 KB | Slot B de la app. |
| `coredump` | data / coredump | 0x3A0000 | 64 KB | Core dump en formato ELF de la última falla, que se sube en la fase 4. |
| `eventq` | data / littlefs | 0x3B0000 | 320 KB | Cola de eventos persistente (fase 4). Entran unos 1700 eventos ([ADR 0005](0005-cola-de-eventos.md)). |

Dos slots OTA iguales y **sin partición factory**: una imagen factory ocuparía otros 1,75 MB, y el rollback ya lo resuelven los dos slots junto con el rollback de apps del bootloader (fase 2).

## Controles

- `tests/tools/test_partition_layout.py` verifica que la tabla sea contigua, ocupe exactamente 4 MB, esté bien alineada y tenga dos slots OTA iguales y todas las particiones de datos de arriba.
- El CI corre `tools/ci/check_app_size.py` después de cada build y falla cuando la app usa más del 85 % de su slot, bastante antes del límite propio de ESP-IDF. El tamaño actual aparece en el resumen del job.

## Consecuencias

- Una imagen de la app de más de 1,5 MB aproximadamente (85 % de un slot) hace fallar el CI. Si pasa, primero se mira el archivo de mapa (`radar-node.map`) y después se evalúa aprovisionar por SoftAP en lugar de BLE, o achicar la cola.
- Las opciones del bootloader (rollback de apps, secure boot, cifrado de la flash) también se tienen que definir antes del primer despliegue en campo, por el mismo motivo que la tabla.
