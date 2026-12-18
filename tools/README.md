# Herramientas

Herramientas en Python para correr en la PC (Python 3.11 o superior). Las dependencias de desarrollo se instalan con `pip install -r requirements-dev.txt` desde la raíz del repositorio.

| Herramienta | Función | Fase | Estado |
|---|---|---|---|
| `ci/check_app_size.py` | Hace fallar el CI cuando la imagen de la app usa más del 85 % de su slot OTA | 0 | lista |
| [`virtual_device/`](virtual_device/README.md) | Nodo radar simulado que se conecta al servidor con su certificado; imágenes sintéticas para probar las OTA | 1 | lista |
| [`sim/`](sim/README.md) | Generador de tramas del LD2450 con escenarios, hacia un puerto serie o un archivo; contesta los comandos como el radar | 2 | lista |
| [`capture/`](capture/README.md) | Grabar tramas reales del radar para reproducirlas en los tests | 2 | lista |
| [`provision/`](provision/README.md) | Grabar en la partición NVS `certs` el `.zip` del alta y la red Wi-Fi; en el primer arranque el nodo apaga el Bluetooth del radar | 2 | lista |
| [`firmware/`](firmware/README.md) | Crear la clave de firma, firmar la imagen del build y grabar la primera app firmada en una placa nueva | 2 | lista |
| [`faults/`](faults/README.md) | Revisar en Redis que, después de una falla, no falte ni se repita ningún evento. Más adelante: detener el broker y cortar la red solos | 4, 8 | revisión de eventos lista |

La CA y los certificados de los dispositivos no los genera una herramienta en la PC: los emite el servidor al dar de alta cada dispositivo ([ADR 0003](../docs/decisions/0003-alta-de-dispositivos-con-certificado.md)).

`sim` y `capture` usan pyserial (`tools/requirements-serial.txt`, incluido en `requirements-dev.txt`) y aceptan cualquier URL de pyserial; con `loop://` se prueban sin hardware.

`provision` usa esptool y el generador de particiones NVS de Espressif, y `firmware` usa esptool y espsecure (los dos en `tools/requirements-provision.txt`, también incluido en `requirements-dev.txt`).

Todo lo que generan estas herramientas y contiene material de claves va a una carpeta `out/`, que está en el `.gitignore`. La clave de firma del firmware es la excepción: va fuera del repositorio, en `~/.occupancy-radar/` ([ADR 0004](../docs/decisions/0004-firma-de-imagenes-sin-efuses.md)). El `.zip` de cada alta también trae una clave privada: va en `tools/virtual_device/out/` o fuera del repositorio.
