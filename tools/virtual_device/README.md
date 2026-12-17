# Dispositivo virtual

Un nodo radar simulado en Python que habla con el servidor igual que el ESP32-C3: MQTT con TLS mutuo, el mismo certificado por dispositivo y el mismo [contrato](../../docs/mqtt-api.md). Sirve para desarrollar y mostrar el servidor sin hardware, y después para probar el servidor con varios nodos a la vez.

Qué hace:

- Publica `status` (con testamento), telemetría 2 veces por segundo con hasta 3 personas que caminan por el campo del radar, eventos de cambio de conteo con `seq` persistente, diagnóstico cada 30 s y algún log.
- Responde a `identify`, `radar_reset`, `reboot` y `ota`.
- En la OTA descarga la imagen por HTTPS verificando el servidor con `ca.crt`, comprueba tamaño, sha256 y proyecto, "reinicia" con la versión nueva y la confirma. Con `--fail-ota` la versión nueva no pasa la autoverificación y vuelve a la anterior, como haría el bootloader del ESP32.
- Guarda su estado (versión, `seq`, comando pendiente) en `tools/virtual_device/out/`, así que sobrevive a los reinicios.

## Uso

Desde la raíz del repositorio, con las dependencias de `requirements-dev.txt` instaladas:

1. Dar de alta un dispositivo en la página (**Flota → Agregar dispositivo**) y guardar el `.zip` en `tools/virtual_device/out/`, que está en el `.gitignore`.
2. Arrancarlo:

   ```sh
   python -m tools.virtual_device --bundle tools/virtual_device/out/occ-a1b2c3.zip
   ```

3. En la página aparece en línea a los pocos segundos.

| Opción | Para qué |
|---|---|
| `--host` | Usar otro broker que el que trae el `.zip` (por ejemplo `pi.local`). |
| `--fw 0.1.0` | Versión de firmware con la que arranca la primera vez. |
| `--fail-ota` | La próxima actualización falla en la autoverificación y vuelve a la versión anterior. |
| `--temp 80` | Temperatura del chip; 75 °C o más dispara la alerta de temperatura alta. |
| `--seed 6` | Repite siempre la misma simulación. |
| `-v` | Log detallado. |

Ctrl+C lo apaga como un apagado normal: publica `status` offline con `reason: "shutdown"`.

## Imágenes de prueba para la OTA

El servidor solo acepta imágenes de app de ESP-IDF, porque de ahí lee el proyecto, la versión y el chip. Para probar las OTA sin compilar firmware, `image.py` arma una imagen sintética con un encabezado y una descripción de app válidos:

```sh
python -m tools.virtual_device.image --version 0.2.0
```

Deja `tools/virtual_device/out/radar-node-0.2.0.bin`, que se sube en **Firmware** y se manda desde el detalle del dispositivo. No es firmware ejecutable: solo sirve para el dispositivo virtual.

## Probar el rollback

1. Arrancar con `--fail-ota`.
2. Subir otra versión con `image.py` y mandar la actualización.
3. El dispositivo descarga la imagen, se reinicia, "falla" la autoverificación y vuelve a la versión anterior. En la página, el comando queda como fallido con el motivo y aparece una alerta de atención.
