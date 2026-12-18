# 0006. Core dump por MQTT, en partes

- Estado: aceptada
- Fecha: 2026-12-18

## Contexto

Cuando el nodo se cuelga (una excepción, un `abort()`, un `assert` o el watchdog de tareas, que está configurado para provocar un panic), ESP-IDF guarda un core dump en formato ELF en la partición `coredump` de 64 KB ([ADR 0002](0002-flash-partition-layout.md)) y reinicia. El volcado tiene los registros y las pilas de todas las tareas. Con el ELF de la misma compilación, `idf.py coredump-info` muestra en qué línea del código se colgó y por qué camino llegó ahí.

El nodo va a estar instalado en una sala, sin nadie que le conecte un USB. Si el volcado no llega solo al servidor, nadie lo va a ver.

Lo que hay:

- La conexión MQTT con TLS mutuo: el broker sabe qué dispositivo publica por el CN de su certificado, y la ACL no deja que uno publique como otro.
- El servidor web (uvicorn) usa TLS solo del lado del servidor, para los navegadores. No pide certificado de cliente.
- El ESP32-C3 no tiene PSRAM: el volcado entero no entra cómodo en la RAM.
- La ingesta tiene una sesión persistente en el broker: si se reinicia, el broker le guarda hasta 1000 mensajes.

## Decisión

**El nodo manda el volcado por su conexión MQTT, en el topic `coredump`: primero un resumen y después partes de 512 bytes en base64.** Borra la partición recién cuando el broker confirmó todo. El formato está en [docs/mqtt-api.md](../mqtt-api.md#coredump) y el código en `firmware/radar-node/main/coredump.c`.

### En el nodo

- Al arrancar mira la primera palabra de la partición: si está en blanco, no hay nada que hacer. Si hay un volcado, lo verifica con `esp_core_dump_image_check()`, calcula su sha256 leyendo la flash de a 512 bytes y arma el resumen con `esp_core_dump_get_summary()`.
- El resumen trae la tarea, el `pc`, el motivo, la dirección que causó la excepción, el backtrace (en los chips Xtensa) y el comienzo del sha256 del ELF. Busca entre los slots OTA cuál tiene ese ELF, para informar la versión.
- La tarea `publisher` lo manda de a poco, con QoS 1 y hasta 4 mensajes sin confirmar, junto con la telemetría y los eventos. Cada parte se lee de la flash recién cuando se va a mandar: la RAM que usa es un buffer de 512 bytes, una marca por parte y el resumen.
- Cuando llega el PUBACK del resumen y de todas las partes, borra la partición. Si se reconecta o pasan 30 s sin confirmaciones, vuelve a mandar lo que falta. Si se reinicia antes, empieza otra vez.
- Un volcado dañado no se manda: se avisa con un `log` y se borra, para que no ocupe la partición para siempre.

### En el servidor

- La ingesta junta las partes en Redis en cualquier orden, ignora las repetidas, arma el volcado cuando llegó todo y controla el sha256. Lo que queda a medio llegar dura 24 h.
- La alerta sale con el resumen, sin esperar el volcado: dice qué tarea se colgó, dónde y por qué.
- Se guardan los últimos 5 volcados de cada dispositivo. La página los lista, los descarga y los borra, y avisa si el ELF coincide con un firmware subido.

### La ACL tiene que permitir el topic

El nodo usa MQTT 3.1.1. En esa versión el protocolo no tiene forma de rechazar un `PUBLISH`, y mosquitto confirma también lo que la ACL no deja pasar: lo descarta en silencio. Si la ACL no tuviera `coredump`, el nodo recibiría todas las confirmaciones y borraría el volcado sin que llegara nada. Por eso la línea de la ACL tiene un comentario, y la prueba de punta a punta controla que el volcado esté en Redis.

## Alternativas descartadas

- **Subirlo por HTTPS.** El servidor web no autentica dispositivos: habría que pedir certificado de cliente en uvicorn (y afectaría a los navegadores) o inventar un token por dispositivo. Por MQTT la identidad ya está resuelta.
- **Un solo mensaje MQTT con todo.** Son hasta 64 KB (87 KB en base64) en la RAM de un chip sin PSRAM, más la copia del outbox de esp-mqtt.
- **Mandarlo como `log`.** El log remoto está limitado a un mensaje cada 6 s y a 512 caracteres: un volcado de 20 KB tardaría casi 7 minutos y no hay forma de saber si llegó entero.
- **Mandar solo el resumen.** Alcanza para la alerta, pero sin las pilas no se puede ver por qué camino se llegó a la falla. El resumen igual va primero, para que la alerta no espere.
- **Decodificarlo en el servidor.** Haría falta guardar el ELF de cada compilación y tener las herramientas de ESP-IDF en la Pi. Lo decodifica quien lo descarga, con su build.

## Consecuencias

- Redis guarda hasta 5 volcados de unos 87 KB en base64 por dispositivo: menos de 5 MB para 10 dispositivos.
- Un volcado de 64 KB son 129 mensajes. Si la ingesta está caída, el broker los guarda en su sesión (el límite es 1000); si se pierde alguno, el sha256 no coincide y el servidor genera una alerta.
- Si el nodo se cuelga otra vez antes de terminar de mandar, el volcado nuevo reemplaza al anterior en la partición.
- Para leerlo hace falta el ELF de la misma compilación: hay que guardarlo junto con cada `.bin` que se sube.
- La compilación de pruebas trae el comando `crash` (`CONFIG_RADAR_NODE_TEST_CRASH`) para provocar una falla a propósito. La compilación normal no lo tiene.

## Controles

- `tests/host/test_mqtt_msg.c`: el resumen con y sin los campos opcionales, los límites y el base64 de las partes con los vectores del RFC 4648.
- `server/backend/tests`: partes en orden y desordenadas, antes y después del resumen, repetidas, un volcado dañado, mensajes que no entran, los últimos 5 y la baja del dispositivo; la API para listar, descargar y borrar.
- La prueba de punta a punta con la placa de pruebas, en [docs/testing.md](../testing.md#core-dump-de-una-falla).
