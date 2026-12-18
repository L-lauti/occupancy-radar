# 0001. ESP-IDF en lugar de Arduino para el firmware

- Estado: aceptada
- Fecha: 2026-12-17

## Contexto

El nodo radar tiene que soportar actualizaciones OTA firmadas con rollback automático, Secure Boot V2, cifrado de la flash y del NVS, una tabla de particiones propia, TLS mutuo, un watchdog de tareas y componentes que se puedan probar con tests unitarios en una PC. El build tiene que ser reproducible en el CI con un toolchain de versión fija.

## Decisión

Escribir el firmware en C11 sobre **ESP-IDF v5.5.7**, compilado con `idf.py` y CMake. El CI compila dentro del contenedor oficial `espressif/idf:v5.5.7`.

La lógica pura (parser del radar, ocupación, política de la cola, id del dispositivo) vive en componentes sin dependencias de ESP-IDF, así `tests/host` puede compilarla y probarla en la PC.

## Alternativas evaluadas

- **Arduino core para ESP32.** Arranca más rápido, pero oculta justo lo que este proyecto necesita mostrar y controlar: el mapa de particiones, las opciones del bootloader, el rollback de la app, el secure boot y el cifrado del NVS. Además sigue las versiones de ESP-IDF con atraso.
- **PlatformIO.** Puede usar ESP-IDF, pero agrega una capa entre el proyecto y el toolchain del fabricante, y fija las versiones por separado de ESP-IDF.
- **Zephyr.** Soporta el ESP32-C3 y tiene buenas herramientas, pero ESP-IDF tiene el soporte más completo, mantenido por el fabricante, para la OTA, las funciones de seguridad y los stacks Wi-Fi/BLE del chip.
- **ESP-IDF v6.x.** Versión mayor más nueva. El plan fijó la v5.x; la v5.5 es una línea madura, muy documentada y todavía mantenida. Se revisa cuando alguna fase necesite algo que solo tenga la v6.

## Consecuencias

- Más código que con Arduino para la misma funcionalidad, a cambio de control total sobre el arranque, la seguridad y la memoria.
- La versión de ESP-IDF es parte de las entradas del build: está fijada en el CI, en el README y en `docs/design.md`, y se cambia en un solo PR.
