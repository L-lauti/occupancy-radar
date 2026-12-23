# occupancy-radar

[![CI](https://github.com/L-lauti/occupancy-radar/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/L-lauti/occupancy-radar/actions/workflows/ci.yml)
[![Versión](https://img.shields.io/github/v/release/L-lauti/occupancy-radar?label=versi%C3%B3n)](https://github.com/L-lauti/occupancy-radar/releases)
[![Licencia: MIT](https://img.shields.io/badge/licencia-MIT-blue)](LICENSE)

Contador de personas con un radar de 24 GHz. Un ESP32-C3 lee el radar HLK-LD2450, calcula cuántas personas hay y lo informa a un servidor propio en una Raspberry Pi. Desde una página web se ven los datos en vivo y se administran los nodos a distancia: alta, diagnóstico, comandos y actualizaciones del firmware.

Está armado como un producto: el nodo queda instalado y se mantiene a distancia, sin volver a tocarlo.

<p align="center">
  <img src="docs/img/nodo-frente.jpg" alt="El nodo de frente, en su caja blanca" width="49%">
  <img src="docs/img/nodo-encendido.jpg" alt="El nodo acostado, con el cable conectado y la luz roja prendida" width="49%">
</p>

El nodo en su caja impresa en 3D: adentro van el ESP32-C3 y el radar LD2450. A la derecha, encendido.

## Qué hace

- **Cuenta personas sin cámaras.** El radar sigue hasta 3 personas a la vez. El nodo descarta los reflejos y confirma cada cambio antes de informarlo, así el número no parpadea.
- **Entradas, salidas y zonas.** Si se configura, cuenta quién cruza una línea de paso y avisa cuando alguien entra o sale de un área.
- **Página web de la flota.** Muestra en vivo dónde está cada persona, el conteo, un gráfico de ocupación y el estado de cada nodo: señal, memoria, temperatura y reinicios.
- **Actualizaciones a distancia.** El firmware nuevo se sube en la página y el nodo solo acepta imágenes firmadas. Si la versión nueva no arranca bien, vuelve sola a la anterior. Abajo, una actualización por OTA de la v0.6.0 a la v0.6.1 mandada desde la página: el historial confirma que el nodo arrancó con la versión nueva.
  <p align="center"><img src="docs/img/ota-desde-la-pagina.png" alt="La tarjeta Comandos de la página: con la v0.6.1 elegida, el historial muestra «Actualizar firmware a v0.6.1», listo, versión v0.6.1 funcionando" width="420"></p>
- **No pierde datos.** Si se cae el servidor o se corta la luz, los eventos quedan guardados en la memoria flash del nodo y salen en orden cuando vuelve la conexión.
- **Diagnóstico de fallas.** Si el nodo se cuelga, al reiniciar manda al servidor un volcado de memoria (core dump) que muestra la línea exacta del código donde falló.
- **Seguridad.** Cada nodo tiene su propio certificado y se conecta con TLS mutuo. Ninguna clave ni certificado entra al repositorio: el CI lo controla en cada cambio.

<p align="center">
  <img src="docs/img/pagina-en-vivo.gif" alt="La página del nodo en vivo: el conteo baja de 1 a 0 cuando la persona sale y vuelve a 1 cuando entra" width="800">
</p>

La página del nodo en vivo: la persona sale del campo del radar, el conteo baja a 0 y vuelve a 1 cuando entra.

## Cómo funciona

```mermaid
flowchart TB
    nodo["Nodo ESP32-C3 con radar LD2450"]
    subgraph pi["Raspberry Pi 4B con Docker"]
        direction LR
        broker["Broker MQTT"] --> ingesta["Ingesta y alertas<br/>(datos en Redis)"] --> web["API y página web"]
    end
    navegador["Navegador"]
    nodo -- "MQTT con TLS mutuo" --> pi
    pi -- "Firmware por HTTPS" --> nodo
    navegador -- HTTPS --> pi
```

1. El nodo lee el radar 10 veces por segundo y calcula cuántas personas hay.
2. Publica el conteo, los eventos y su diagnóstico por MQTT, cifrado y con su certificado.
3. En la Raspberry Pi, la ingesta guarda los datos y genera alertas: nodo desconectado, temperatura alta, poca memoria o una falla.
4. La página muestra todo en vivo, y desde ahí se mandan comandos y actualizaciones.

Más detalle en la [arquitectura](docs/architecture.md) y en las [decisiones de diseño](docs/decisions/).

## Requisitos

**Hardware**

| Componente | Para qué |
|---|---|
| ESP32-C3 Super Mini (4 MB de flash) | El nodo que lee el radar |
| Radar HLK-LD2450 | Detecta hasta 3 personas a 24 GHz |
| Raspberry Pi 4B, con microSD y fuente | El servidor |
| Cables para el radar (5V, GND, TX y RX) y un cable USB-C | Conectar el radar; el USB-C alimenta la placa y sirve para grabarla |

**Software**

| Dónde | Qué |
|---|---|
| Raspberry Pi | Raspberry Pi OS Lite de 64 bits y Docker con Compose, que instala [`setup.sh`](server/pi/setup.sh) |
| PC | ESP-IDF v5.5.7 para compilar el firmware, y Python 3.11 o superior para grabar las credenciales y firmar las versiones |

**Red**

- Wi-Fi de 2,4 GHz: el ESP32-C3 no se conecta a redes de 5 GHz.
- El nodo y la Raspberry Pi en la misma red.

## Puesta en marcha

1. **Servidor.** Se prepara la Raspberry Pi, se levanta con Docker Compose y se crea el usuario en `https://<IP de la Pi>/`. Paso a paso en [server/README.md](server/README.md).
2. **Firmware.** Se compila con ESP-IDF y la primera vez se graba por USB la imagen firmada, así la placa después acepta actualizaciones a distancia. Cómo hacerlo en [tools/firmware](tools/firmware/README.md).
3. **Alta del nodo.** En la página se agrega el dispositivo y se descarga su archivo de credenciales, que se graba en la placa junto con los datos del Wi-Fi ([tools/provision](tools/provision/README.md)). En unos segundos aparece en línea.

Desde ahí, cada versión nueva del firmware se sube en la página, en **Firmware**, y se instala en los nodos sin cables.

## Versiones

| Versión | Qué trajo |
|---|---|
| [v0.6.1](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.6.1) | Fotos del nodo, GIF de la página y el ROADMAP con lo hecho. El firmware no cambia |
| [v0.6.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.6.0) | Radar real: probado en el ESP32-C3 con el LD2450, el punto de la página más quieto y la vuelta atrás arreglada |
| [v0.5.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.5.0) | Confiabilidad: los eventos se guardan en la flash y las fallas llegan con su core dump |
| [v0.4.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.4.0) | Lógica de ocupación: confirmación de cada cambio, zonas y línea de paso |
| [v0.3.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.3.0) | El nodo de punta a punta: lectura del radar, Wi-Fi, MQTT con TLS mutuo y actualizaciones firmadas con vuelta atrás |
| [v0.2.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.2.0) | El servidor y la página de la flota |
| [v0.1.0](https://github.com/L-lauti/occupancy-radar/releases/tag/v0.1.0) | La base: firmware que arranca, CI y estructura del proyecto |

Qué cambió en cada una: [Releases](https://github.com/L-lauti/occupancy-radar/releases) y [CHANGELOG](CHANGELOG.md). Lo hecho, fase por fase, está en el [ROADMAP](ROADMAP.md).

**Estado actual:** el nodo corre en un ESP32-C3 con el radar LD2450, conectado al servidor en la Raspberry Pi. Las pruebas de actualización, vuelta atrás, broker caído y corte de energía están en [Pruebas](docs/testing.md).

## Próximos pasos

- Configurar las zonas y las frecuencias desde la página.
- Cargar el Wi-Fi del nodo por Bluetooth, sin cable.
- Mandar los datos también a AWS IoT Core, sin que un corte de internet afecte al sistema local.
- Arranque seguro y flash cifrada por hardware, en una placa de repuesto.

## Limitaciones

- El LD2450 sigue como máximo 3 personas, así que con más gente el conteo queda por debajo del real.
- El contador de entradas y salidas depende de que el radar siga a la persona de un lado de la línea al otro.

## Documentación

- [ROADMAP](ROADMAP.md): lo hecho en cada fase y cómo se comprobó.
- [Arquitectura](docs/architecture.md): qué está construido y cómo se comunica.
- [Diseño](docs/design.md): el diseño completo, el hardware y las conexiones del radar.
- [Contrato MQTT](docs/mqtt-api.md): los mensajes entre el nodo y el servidor.
- [Decisiones](docs/decisions/): por qué se eligió cada cosa.
- [Pruebas](docs/testing.md): cómo se verifica cada parte.

## Licencia

MIT, ver [LICENSE](LICENSE).
