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
