# Herramientas

Herramientas en Python para correr en la PC (Python 3.11 o superior). Las dependencias de desarrollo se instalan con `pip install -r requirements-dev.txt` desde la raíz del repositorio.

| Herramienta | Función | Fase | Estado |
|---|---|---|---|
| `ci/check_app_size.py` | Hace fallar el CI cuando la imagen de la app usa más del 85 % de su slot OTA | 0 | lista |
| [`virtual_device/`](virtual_device/README.md) | Nodo radar simulado que se conecta al servidor con su certificado; imágenes sintéticas para probar las OTA | 1 | lista |
| `sim/` | Generador de tramas del LD2450 con escenarios, hacia un puerto serie o un archivo | 2 | planificada |
| `capture/` | Grabar tramas reales del radar para reproducirlas en los tests | 2 | planificada |
| `provision/` | Grabar en la partición NVS de certificados el `.zip` del alta y apagar el Bluetooth del radar | 2 | planificada |
| `faults/` | Inyección de fallas: detener el broker, cortar la red | 8 | planificada |

La CA y los certificados de los dispositivos no los genera una herramienta en la PC: los emite el servidor al dar de alta cada dispositivo ([ADR 0003](../docs/decisions/0003-alta-de-dispositivos-con-certificado.md)).

Todo lo que generan estas herramientas y contiene material de claves va a una carpeta `out/`, que está en el `.gitignore`. El `.zip` de cada alta también trae una clave privada: va en `tools/virtual_device/out/` o fuera del repositorio.
