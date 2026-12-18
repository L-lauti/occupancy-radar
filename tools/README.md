# Herramientas

Herramientas en Python para correr en la PC (Python 3.11 o superior). Las dependencias de desarrollo se instalan con `pip install -r requirements-dev.txt` desde la raíz del repositorio.

| Herramienta | Función | Fase | Estado |
|---|---|---|---|
| `ci/check_app_size.py` | Hace fallar el CI cuando la imagen de la app usa más del 85 % de su slot OTA | 0 | lista |
| `sim/` | Generador de tramas del LD2450 con escenarios, hacia un puerto serie o un archivo | 1 | planificada |
| `capture/` | Grabar tramas reales del radar para reproducirlas en los tests | 1 | planificada |
| `pki/` | Crear la CA y los certificados de cada dispositivo | 5 | planificada |
| `provision/` | Armar y flashear la partición NVS de certificados, registrar el dispositivo | 5 | planificada |
| `faults/` | Inyección de fallas: detener el broker, cortar la red | 8 | planificada |

Todo lo que generan estas herramientas y contiene material de claves va a una carpeta `out/`, que está en el `.gitignore`.
