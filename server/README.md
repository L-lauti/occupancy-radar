# Servidor de la flota

Corre en la Raspberry Pi 4B con Docker Compose. Recibe los datos de los dispositivos por MQTT con TLS mutuo, los guarda y los muestra en una página web desde la que se dan de alta dispositivos, se mandan comandos y se actualiza el firmware.

| Servicio | Qué hace |
|---|---|
| `pki-init` | Crea la CA y los certificados del servidor la primera vez, y los renueva cuando hace falta. Corre y termina. |
| `mosquitto` | Broker MQTT, solo en el puerto 8883 con certificado de cliente obligatorio. Las ACL limitan cada dispositivo a sus propios topics. |
| `redis` | Estado de la flota, eventos, logs, comandos, alertas y usuarios. |
| `ingest` | Valida lo que publican los dispositivos, lo guarda en Redis y genera las alertas. |
| `api` | La página (HTTPS en el puerto 443), la API y la descarga de firmware para las OTA. |

El contrato con los dispositivos está en [docs/mqtt-api.md](../docs/mqtt-api.md) y la decisión sobre los certificados en el [ADR 0003](../docs/decisions/0003-alta-de-dispositivos-con-certificado.md). Para probar todo sin hardware está el [dispositivo virtual](../tools/virtual_device/README.md).

## Preparar la Raspberry Pi

1. Grabar Raspberry Pi OS Lite de 64 bits con Raspberry Pi Imager. En la personalización: usuario y contraseña, Wi-Fi (si la Pi no va por cable), zona horaria y SSH activado. Conviene cargar también una clave pública SSH para entrar sin contraseña.
2. Reservar la IP de la Pi en el DHCP del router: los nodos se conectan al broker por esa dirección y el certificado del broker la incluye.
3. En la Pi:

   ```sh
   sudo apt-get update && sudo apt-get install -y git
   git clone https://github.com/L-lauti/occupancy-radar.git
   sudo occupancy-radar/server/pi/setup.sh
   sudo reboot
   ```

[`pi/setup.sh`](pi/setup.sh) se puede correr más de una vez. Hace lo siguiente:

- Instala Docker Engine con Compose (repositorio oficial de Docker), git, los clientes de mosquitto, Python con venv y avahi, para que la Pi responda como `<hostname>.local`.
- Activa las actualizaciones de seguridad automáticas y pone un tope a los logs de Docker para no llenar la SD.
- Apaga el ahorro de energía del Wi-Fi, para que el broker responda siempre sin demoras.
- Deja el SSH solo con clave, si el usuario ya tiene una clave autorizada.
- Libera la UART PL011 de GPIO14 (TX) y GPIO15 (RX) como `/dev/serial0` para el simulador de tramas. Para eso apaga el Bluetooth de la Pi y saca la consola serie de esos pines.

Para comprobar que quedó bien, después de reiniciar:

```sh
docker run --rm hello-world
docker compose version
ls -l /dev/serial0          # tiene que apuntar a ttyAMA0
sudo sshd -T | grep -i passwordauthentication   # passwordauthentication no
```

## Levantar el servidor

```sh
cd occupancy-radar/server
cp .env.example .env
nano .env                  # SERVER_HOSTS: la IP reservada de la Pi y su nombre .local
docker compose up -d --build
docker compose ps          # mosquitto, redis, ingest y api en "running"; pki-init en "exited (0)"
```

El primer nombre de `SERVER_HOSTS` es el que se graba en los dispositivos y el que va en las URLs de firmware, así que conviene que sea la IP reservada. Si se cambia `SERVER_HOSTS`, `pki-init` vuelve a emitir los certificados del broker y de la página en el siguiente `docker compose up -d`.

Para actualizar el servidor: `git pull` y otra vez `docker compose up -d --build`. Los datos quedan en volúmenes de Docker y no se pierden.

## Crear el primer usuario

Mientras no haya usuarios, el servicio `api` escribe en su log un código de un solo uso:

```sh
docker compose logs api | grep código
```

Entrar a `https://<IP de la Pi>/`, cargar ese código y elegir usuario y contraseña (al menos 10 caracteres). Después de 10 intentos fallidos, el login y el código se bloquean 15 minutos para esa IP.

Para agregar otro usuario o cambiar una contraseña, desde la Pi:

```sh
docker compose exec -it api python -m occ_server.cli set-password <usuario>
```

Cambiar la contraseña o borrar el usuario cierra las sesiones que tenga abiertas.

## Confiar en la CA del servidor

La página usa un certificado firmado por la CA propia del servidor, así que el navegador muestra una advertencia hasta que se confía en esa CA. En la Pi:

```sh
docker compose exec api cat /pki/ca.crt > ~/occupancy-radar-ca.crt
```

Copiarla a la PC (por ejemplo con `scp pi@<IP>:occupancy-radar-ca.crt .`) e instalarla:

- **Windows** (Chrome y Edge usan el almacén del sistema): `certutil -user -addstore Root occupancy-radar-ca.crt` y aceptar la advertencia.
- **Firefox**: Ajustes → Privacidad y seguridad → Certificados → Ver certificados → Autoridades → Importar.
- **Android**: Ajustes → Seguridad → Cifrado y credenciales → Instalar un certificado → Certificado de CA.

Es la misma `ca.crt` que viene en el `.zip` de cada dispositivo.

## Dar de alta un dispositivo

Desde la página: **Flota → Agregar dispositivo**, con un nombre y el tipo (`radar-node` para el nodo radar). Se descarga un `.zip` con el certificado y la clave privada del dispositivo. La clave no se guarda en el servidor: si se pierde el `.zip`, hay que darlo de baja y volver a darlo de alta.

Lo mismo desde la Pi:

```sh
docker compose exec -T api python -m occ_server.cli add-device --name "Banco de pruebas" --out - > banco.zip
docker compose exec api python -m occ_server.cli devices
docker compose exec api python -m occ_server.cli remove-device occ-a1b2c3
```

## Actualizar el firmware

1. Compilar y firmar la imagen en la PC con `python -m tools.firmware sign` ([`tools/firmware`](../tools/firmware/README.md)). La clave de firma nunca sale de ahí.
2. En la página, **Firmware → Subir** el `radar-node-signed.bin`. El servidor lee el proyecto, la versión y el chip de la descripción que trae la propia imagen de ESP-IDF, rechaza imágenes más grandes que el slot OTA (1792 KB) y calcula el sha256, que tiene que ser el mismo que mostró `sign`. El servidor no verifica la firma: la verifica el nodo antes de instalar la imagen ([ADR 0004](../docs/decisions/0004-firma-de-imagenes-sin-efuses.md)).
3. En el detalle del dispositivo, **Actualizar firmware** y elegir la versión. El servidor solo ofrece imágenes del mismo proyecto y chip que el dispositivo.
4. El avance se ve en el historial de comandos. Si la versión nueva no pasa la autoverificación, el dispositivo vuelve a la anterior y aparece una alerta.

## Datos y respaldo

| Volumen | Contenido |
|---|---|
| `pki` | La CA, los certificados del servidor y la clave de las sesiones de la página. **Si se pierde la CA, hay que volver a dar de alta todos los dispositivos.** |
| `redis-data` | Registro de dispositivos, eventos, logs, comandos, alertas y usuarios. |
| `firmware` | Las imágenes subidas. |
| `mosquitto-data` | Mensajes retenidos y sesiones persistentes del broker. |

Para respaldar la CA:

```sh
docker run --rm -v occupancy-radar_pki:/pki -v "$PWD":/out alpine tar czf /out/pki-respaldo.tgz -C /pki .
```

Ese archivo tiene claves privadas: no va al repositorio y conviene guardarlo cifrado.

## Comprobar que anda

```sh
curl --cacert ~/occupancy-radar-ca.crt https://<IP de la Pi>/healthz      # {"ok":true}
docker compose logs -f ingest       # cada dispositivo que se conecta y lo que se descarta
```
