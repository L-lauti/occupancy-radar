# Servidor

Backend para la Raspberry Pi 4B, levantado con Docker Compose: mosquitto (MQTT sobre mTLS en el puerto 8883), redis, `ingest` y `api` con el dashboard.

Planificado para la fase 4 (ver [ROADMAP.md](../ROADMAP.md)).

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
