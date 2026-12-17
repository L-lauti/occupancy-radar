# Demo de la fase 1: servidor y gestión de la flota

## Qué mostrar

1. La página de la flota en `https://<IP de la Pi>/`, con login: resumen arriba y una tarjeta por dispositivo con su estado, personas, firmware y último dato.
2. **Agregar dispositivo**: se descarga el `.zip` con el certificado y la clave. Abrirlo y mostrar que no hay contraseñas, solo `device.crt`, `device.key` y `ca.crt`.
3. El dispositivo virtual conectado con ese `.zip`: aparece en línea y el detalle muestra el radar con las personas moviéndose, el conteo, el gráfico de ocupación de los últimos 5 minutos y el diagnóstico.
4. **Identificar** y **Reiniciar** desde la página, con su avance en el historial de comandos.
5. **Firmware**: subir una imagen, actualizar el dispositivo y ver el avance hasta "versión 0.2.0 funcionando".
6. Rollback: con `--fail-ota`, la versión 0.3.0 no pasa la autoverificación, el dispositivo vuelve a la 0.2.0 solo y aparece la alerta.
7. Aislamiento: el broker rechaza una conexión sin certificado, las ACL no dejan que un dispositivo publique en los topics de otro, y un dispositivo no puede usar el client id de otro (por ejemplo `ingest`) para echarlo del broker.

## Cómo reproducirlo

En la Pi, con Docker (ver [server/README.md](../../server/README.md)):

```sh
cd occupancy-radar/server
cp .env.example .env            # SERVER_HOSTS=<IP de la Pi>,<nombre>.local
docker compose up -d --build
docker compose logs api | grep código
```

Crear el usuario en la página con ese código y dar de alta un dispositivo. En la PC, desde la raíz del repositorio:

```sh
pip install -r requirements-dev.txt
python -m tools.virtual_device --bundle tools/virtual_device/out/occ-xxxxxx.zip
python -m tools.virtual_device.image --version 0.2.0
python -m tools.virtual_device.image --version 0.3.0
```

Subir `radar-node-0.2.0.bin` (queda en `tools/virtual_device/out/`) y actualizar. Para el rollback, cortar el dispositivo con Ctrl+C, arrancarlo de nuevo con `--fail-ota` y actualizar a la 0.3.0.

Para el aislamiento, desde la PC (con `mosquitto_pub` instalado):

```sh
# Sin certificado de cliente: el broker corta la conexión durante el handshake TLS.
mosquitto_pub -h <IP de la Pi> -p 8883 --cafile ca.crt -t occ/v1/occ-xxxxxx/status -m x

# Con el certificado de un dispositivo, en el topic de otro: el broker lo acepta pero lo descarta
# por la ACL, y en la página no aparece nada.
mosquitto_pub -h <IP de la Pi> -p 8883 --cafile ca.crt --cert device.crt --key device.key \
  -t occ/v1/occ-otro123/status -m '{"v":1,"state":"online"}'
```

## Estado

- [x] Stack levantado en la Raspberry Pi 4B con `docker compose up -d --build`
- [x] Dispositivo virtual dado de alta desde la línea de comandos, conectado con mTLS
- [x] Identificar, reiniciar y OTA a la 0.2.0 confirmada
- [x] OTA a la 0.3.0 con `--fail-ota`: rollback a la 0.2.0 y alerta
- [x] Página revisada en escritorio y en el celular, en modo claro y oscuro
- [x] CI en verde en el pull request de la fase 1 (#7)
- [x] Aislamiento probado en la Pi: sin certificado se corta en el handshake TLS; la publicación en el topic de otro dispositivo la descarta el ACL y no llega a la ingesta; un dispositivo que pide el client id `ingest` recibe el suyo y la ingesta sigue conectada
