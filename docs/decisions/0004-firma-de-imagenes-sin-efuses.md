# 0004. Imágenes de la app firmadas, sin secure boot por hardware

- Estado: aceptada
- Fecha: 2026-12-17

## Contexto

El nodo se actualiza por OTA: el servidor le manda la URL y el sha256 de una imagen, y el nodo la descarga por HTTPS verificando el certificado del servidor. El sha256 y el TLS garantizan que la imagen llega entera y que viene de la Pi, pero no quién la hizo. Con eso solo, quien tome control de la Pi controla el firmware de toda la flota.

El ESP32-C3 tiene Secure Boot V2: el bootloader de la ROM verifica una firma RSA-3072 antes de arrancar. Para activarlo hay que quemar en eFuses el resumen de la clave pública. Eso es irreversible, y hoy hay una sola placa.

Requisitos:

- El nodo tiene que rechazar cualquier imagen que no haya firmado el dueño del proyecto, aunque llegue desde la Pi con un sha256 correcto.
- No se quema ningún eFuse en esta etapa. Los experimentos irreversibles quedan para la placa de repuesto, en la fase 6.
- La clave de firma no entra al repositorio, que es público, ni al CI.

## Decisión

**Apps firmadas con el esquema de Secure Boot V2 (RSA-3072), verificadas por la app en cada OTA y sin secure boot por hardware.** En `sdkconfig.defaults`:

- `CONFIG_SECURE_SIGNED_APPS_NO_SECURE_BOOT` y `CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME`: las apps llevan un bloque de firma de Secure Boot V2, pero no se activa secure boot ni se toca ningún eFuse.
- `CONFIG_SECURE_SIGNED_ON_UPDATE_NO_SECURE_BOOT`: `esp_ota_end()` verifica la firma de la imagen nueva antes de dejarla elegir para arrancar. Si no verifica, la OTA termina en `failed` y el nodo sigue con la versión que tiene.
- `CONFIG_SECURE_BOOT_BUILD_SIGNED_BINARIES` apagado: el build sale sin firmar porque la clave no está ni en el repositorio ni en el CI. La firma se hace en la PC con [`tools/firmware`](../../tools/firmware/README.md).

La clave pública de confianza no está en un eFuse: sale del bloque de firma de la app que está corriendo. Una app acepta solo imágenes firmadas con la misma clave que la firmó a ella. Por eso la primera grabación por USB también tiene que ser con una imagen firmada (`python -m tools.firmware flash`). Una app sin firma no tiene contra qué comparar y rechaza todas las OTA.

La clave (RSA-3072) se crea con `python -m tools.firmware keygen` en `~/.occupancy-radar/signing_key.pem`, fuera del repositorio. La herramienta se niega a crearla o a usarla dentro del repositorio, y el `.gitignore` excluye `*signing_key*` y `*.pem`.

## Alternativas descartadas

- **Secure Boot V2 completo ahora.** Protege también el arranque, pero quema eFuses en la única placa. Un error con la clave o con el bootloader la deja inservible. Queda para la fase 6, en la placa de repuesto, con la misma clave: las imágenes que se firman hoy ya tienen el formato que va a pedir el bootloader.
- **Sin firma, solo sha256 y TLS.** Es lo más simple, pero la Pi pasa a ser un punto único: quien la controle puede instalar cualquier firmware en todos los nodos. El [ADR 0003](0003-alta-de-dispositivos-con-certificado.md) ya separa a la CA de los dispositivos, que vive en la Pi, de la clave de firma, que no.
- **Firmar en el CI con la clave en un secreto de GitHub.** Sería cómodo, porque cada release saldría firmado, pero la clave quedaría en un servicio de terceros. La regla del proyecto es que las claves de firma nunca entran al CI.
- **Un manifiesto propio firmado (versión y sha256 con ECDSA), verificado por la app.** Era el plan original de `design.md`. Hace lo mismo con más código propio que mantener y probar. El mecanismo de ESP-IDF es el que después usa Secure Boot V2, así que en la fase 6 solo se agregan los eFuses.

## Consecuencias

- Lo que protege: una imagen que no firmó la clave del proyecto no se instala por OTA, aunque la mande la Pi con un sha256 correcto. El nodo responde `failed` con "la imagen no es válida o no está firmada con la clave del proyecto".
- Lo que no protege:
  - **El acceso físico.** Por USB se puede grabar cualquier cosa: el bootloader no verifica la app al arrancar (con el esquema RSA, ESP-IDF solo verifica en la actualización) y la flash no está cifrada.
  - **Volver a una versión vieja.** Una versión anterior firmada se puede instalar: no hay anti-rollback, que necesita el eFuse `secure_version`. El servidor solo exige que la versión sea distinta de la que tiene el nodo.
  - **El robo de la clave.** Quien la tenga puede firmar imágenes que los nodos aceptan.
- Hay un paso más antes de cada OTA: `python -m tools.firmware sign`, que firma, verifica la firma y muestra el sha256 que después muestra la página. La firma suma un sector de 4 KB a la imagen. El tope del 85 % del CI se mide sobre la imagen sin firmar y deja lugar de sobra.
- `idf.py flash` graba la app sin firmar. Para desarrollar por USB sirve, pero esa placa no va a aceptar OTA hasta que se grabe una imagen firmada con `tools/firmware flash`.
- Si se pierde la clave, los nodos no aceptan más OTA: hay que volver a grabarlos por USB con una imagen firmada con una clave nueva. Hay que guardar una copia fuera de la PC.

## Mejoras planificadas

1. Cambiar de clave por OTA con una imagen firmada con la clave vieja y con la nueva. Secure Boot V2 admite hasta tres bloques de firma; falta probarlo en la placa.
2. Fase 6: Secure Boot V2 y cifrado de la flash en la placa de repuesto, con la misma clave.
3. Que la página pida confirmación antes de instalar una versión más vieja que la que tiene el nodo.
