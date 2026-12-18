# Changelog

Todos los cambios relevantes del proyecto se documentan aquí. El formato sigue [Keep a Changelog](https://keepachangelog.com/es-ES/1.1.0/) y las versiones siguen [Versionado Semántico](https://semver.org/lang/es/).

## [Sin publicar]

### Agregado

- App ESP-IDF `radar-node` para el ESP32-C3, que arranca y escribe en el log su identidad y un latido por USB-Serial-JTAG.
- Tabla de particiones de 4 MB con dos slots OTA y particiones para certificados (NVS), core dump y cola de eventos.
- Componente `devcfg` con el id del dispositivo (`occ-` + últimos 3 bytes de la MAC).
- Tests unitarios en la PC con Unity, que en el CI corren con ASan y UBSan.
- CI: build del firmware con ESP-IDF v5.5.7 fijo, tope de tamaño de la app, ruff, pytest, gitleaks.
- Plantillas de issues y de pull requests, Dependabot para Actions y pip.
- Script `server/pi/setup.sh` para preparar la Raspberry Pi como servidor: Docker con Compose, SSH solo con clave, actualizaciones de seguridad automáticas y la UART de GPIO14/15 libre para el simulador de tramas.
- Servidor de la flota en Docker Compose para la Raspberry Pi: mosquitto solo con mTLS y ACL por dispositivo, redis, ingesta y página web.
- CA del servidor y alta de dispositivos con un certificado propio desde la página o la línea de comandos; el `.zip` de credenciales es lo único que tiene la clave privada.
- Página con login, barra lateral y una tarjeta con imagen por dispositivo: flota, detalle con radar y ocupación en vivo, diagnóstico, comandos, historial, logs, eventos, alertas y firmware, en modo claro y oscuro y adaptada al celular.
- OTA desde la página: el servidor valida proyecto, chip y tamaño de la imagen, distribuye el archivo por HTTPS y sigue el avance hasta la confirmación o el rollback.
- Ingesta con deduplicación de eventos por `seq` y alertas por desconexión, temperatura, memoria, cola desbordada y comandos fallidos.
- Dispositivo virtual en Python para probar el servidor sin hardware, incluida una OTA que falla y vuelve atrás.
- Documentación del contrato MQTT (`docs/mqtt-api.md`) y ADR 0003 sobre el alta con certificados.

### Cambiado

- El roadmap pone el servidor de la flota antes que el firmware y suma una fase para AWS IoT Core.
