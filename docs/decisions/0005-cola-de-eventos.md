# 0005. Cola de eventos persistente en LittleFS

- Estado: aceptada
- Fecha: 2026-12-18

## Contexto

La fase 4 termina cuando, con el broker detenido 10 minutos, al volver no se pierde ni se duplica ningún evento (`count_changed`, `zone_changed`, `line_crossed`).

Hasta la fase 3 los eventos se publicaban con QoS 1 y, sin conexión, esperaban en el outbox de esp-mqtt: en RAM y con un tope de 16 KB, unos 150 eventos. Un reinicio o un corte de energía se los llevaba, y pasado el tope se descartaban.

Lo que hay para resolverlo:

- La partición `eventq`, de 320 KB, reservada para esto en el [ADR 0002](0002-flash-partition-layout.md): 80 bloques de 4 KB.
- El ESP32-C3 no tiene PSRAM: la cola no entra en RAM.
- El servidor ya descarta los eventos repetidos por `(id, seq)` y recuerda los últimos 5000 de cada dispositivo. Con QoS 1 el broker puede entregar un mensaje más de una vez, así que «no se duplica» es trabajo del servidor y «no se pierde» es trabajo del nodo.
- El radar manda 10 tramas por segundo a 256000 baudios por la UART1: la FIFO de la UART se llena en unos 5 ms. Mientras se borra un sector de la flash (unos 45 ms) la caché está apagada, y las interrupciones que no están en IRAM no corren.

## Decisión

**Cada evento se guarda en la flash antes de publicarse, y sale de la cola recién cuando el broker lo confirma.** La cola es el componente [`components/event_queue`](../../components/event_queue/include/event_queue.h), que usa solo stdio de C sobre LittleFS ([joltwallet/littlefs](https://components.espressif.com/components/joltwallet/littlefs) 1.23.4, fijo en `dependencies.lock`).

### Formato

- Un anillo de 48 archivos (`q00` a `q47`) de hasta 4 KB, un bloque de LittleFS cada uno.
- Cada registro: largo del texto (u16), `seq` (u32), CRC-32 del encabezado y el texto (u32), el texto JSON y un NUL. Son 11 bytes más el evento.
- El archivo `ack` guarda el último `seq` confirmado y su CRC-32.
- Cada evento se escribe con `fsync`: si se corta la energía justo después, el evento ya está en la flash.

### Publicación y confirmación

- La tarea `publisher` publica los eventos de la cola de a 8, con QoS 1, sin esperar la confirmación de cada uno.
- Cuando llega el PUBACK (`MQTT_EVENT_PUBLISHED` de esp-mqtt, con el `msg_id`), saca de la cola los confirmados, siempre desde el más viejo.
- Si el nodo se reconecta, o pasan 30 s sin ninguna confirmación, vuelve a publicar desde el primero sin confirmar. Algunos pueden llegar dos veces: el servidor descarta la copia por el `seq`.
- Sin conexión no publica nada: los eventos se acumulan en la cola y salen en orden al volver.

### El archivo `ack`, cada 30 s

El último `seq` confirmado se guarda cada 30 s, no con cada confirmación, para no duplicar las escrituras. Después de un corte de energía se vuelven a mandar los confirmados de los últimos 30 s, y el servidor los descarta.

### Cola llena

Se descarta el archivo más viejo entero (unos 36 eventos) y los eventos perdidos se cuentan en `dropped` del `diag`. El servidor ya genera la alerta de cola desbordada.

### Recuperación al arrancar

- Cada registro se verifica con su CRC. Un archivo con el último registro cortado (corte de energía durante la escritura) o con un registro dañado se lee hasta el último registro bueno.
- Los archivos vacíos, rotos o ya confirmados se borran.
- Si el `ack` está dañado, se vuelve a mandar todo lo que quedó y el servidor descarta lo que ya tenía.
- Si la partición no se puede montar, se formatea: se pierden los eventos guardados, pero el nodo sigue con cola. Si tampoco así se puede, los eventos se publican sin guardarlos y el nodo manda un log de error.

### `seq` sin saltos

- Antes de usar un `seq`, se guarda el siguiente en la NVS. Antes se reservaban bloques de 100 y, después de cada reinicio, se saltaba al bloque siguiente. Ahora un hueco en los `seq` que guardó el servidor quiere decir que se perdió un evento.
- Al arrancar se sigue desde el mayor entre la NVS y el último `seq` de la cola.
- La clave en la NVS sigue siendo `seq_blk`: si una OTA vuelve a la versión anterior, esta la lee como el comienzo de su próximo bloque y no repite ningún `seq`.
- La primera vez que arranca esta versión hay un hueco de menos de 100: la NVS tiene el comienzo del bloque siguiente al que se estaba usando.

### La UART del radar en IRAM

`CONFIG_UART_ISR_IN_IRAM=y`: la interrupción de la UART sigue sacando bytes de la FIFO mientras se borra un sector para guardar un evento.

### Tamaño

48 de los 80 bloques. LittleFS necesita bloques libres: cada escritura copia el último bloque del archivo, y los metadatos se mueven para repartir el desgaste. Con el sistema de archivos casi lleno, buscar un bloque libre se hace lento y una escritura puede fallar a mitad de camino. Al abrir la cola el nodo escribe en la consola el espacio ocupado (`eventq_open ... fs_used fs_total`).

## Capacidad y desgaste

| | Valor | De dónde sale |
|---|---|---|
| Eventos que entran | 1728 de 100 caracteres | 36 registros de 111 bytes por archivo; medido en `tests/host/test_event_queue.c` |
| Un `count_changed` real | unos 80 caracteres | entran unos 2000 |
| 10 minutos sin broker | unos 40 eventos | el radar simulado de la placa de pruebas genera 4 por minuto |
| Borrados de bloque por evento | 1 | LittleFS copia el último bloque del archivo a uno nuevo en cada escritura con `fsync` (`lfs_ctz_extend`) |
| Vida de la partición | unos 8 millones de eventos | 80 bloques × 100.000 ciclos de una flash NOR típica, con el desgaste repartido entre todos |

Con 3000 eventos por día, una sala con mucho movimiento, son más de 7 años. La NVS no es el límite: cada `seq` es una entrada de 32 bytes, y una página de 4 KB se borra cada 126 entradas, repartidas entre las 12 páginas de la partición.

## Alternativas descartadas

- **Seguir con el outbox de esp-mqtt.** Está en RAM: no sobrevive a un reinicio, y 1728 eventos son unos 190 KB, más de la RAM libre del C3.
- **La NVS como cola.** No está pensada para miles de entradas que se escriben y se borran en orden, y descartar el evento más viejo no es barato.
- **Un solo archivo de LittleFS con el puntero de lectura aparte.** Para sacar lo confirmado habría que reescribir el archivo. Con varios archivos en anillo, alcanza con borrar el más viejo.
- **Escribir la partición directamente (`esp_partition`) con un anillo de sectores propio.** Desgasta menos: no copia el bloque en cada escritura. Pero el manejo de los cortes de energía y el reparto del desgaste habría que hacerlos y probarlos desde cero, y LittleFS ya los resuelve. Queda como mejora si algún día el desgaste importa.
- **No guardar el evento si el broker lo confirma enseguida.** Ahorraría casi todas las escrituras con conexión, pero un corte de energía en esos milisegundos perdería el evento.
- **Guardar el `ack` con cada confirmación.** Duplica las escrituras, y el reenvío después de un corte ya lo absorbe el servidor.

## Consecuencias

- La deduplicación del servidor tiene que recordar más `seq` (5000) que los que entran en la cola (1728). Si la cola crece, hay que subir `SEEN_MAX` en el servidor.
- Los eventos que esperaron en la cola llegan tarde: la página ubica los cambios de conteo en el gráfico por `ts`, la hora del nodo, y no por la hora en que llegaron.
- Después de un corte de energía llegan al servidor algunos eventos repetidos, que descarta.
- Con la cola llena se pierden de a 36 eventos, contados en `dropped`.
- La primera vez que arranca esta versión, el servidor ve un hueco de menos de 100 en los `seq`.

## Controles

- `tests/host/test_event_queue.c`, en el CI con ASan y UBSan:
  - orden;
  - cortes de energía antes y después de guardar el `ack`;
  - reinicios;
  - anillo que da la vuelta;
  - cola llena;
  - último registro cortado, archivo truncado, registro y `ack` dañados;
  - un corte de 1500 eventos;
  - la capacidad con el tamaño del nodo.
- La prueba del broker detenido con la placa de pruebas y [`tools/faults`](../../tools/faults/README.md), que revisa en Redis que no falte ni se repita ningún `seq`. El procedimiento está en [docs/testing.md](../testing.md#fallas) y el resultado en [docs/demo/phase-4.md](../demo/phase-4.md).
