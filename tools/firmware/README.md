# Firma y primera grabación del firmware

El nodo solo acepta por OTA imágenes firmadas con la clave del proyecto (RSA-3072, el esquema de secure boot V2), pero sin secure boot por hardware: no se quema ningún eFuse ([ADR 0004](../../docs/decisions/0004-firma-de-imagenes-sin-efuses.md)). La clave pública de confianza sale de la propia app que corre en la placa. Eso tiene dos consecuencias:

- El build sale sin firmar: la clave no está en el repositorio ni en el CI. Antes de subir una imagen a la página hay que firmarla en la PC.
- La primera grabación por USB también tiene que ser con una imagen firmada. Una app sin firma rechaza todas las OTA, porque no tiene ninguna clave con la que comparar.

Esta herramienta hace las tres cosas: crear la clave, firmar la imagen del build y grabar una placa nueva. Usa `espsecure` y `esptool` (vienen juntos en `tools/requirements-provision.txt`, incluido en `requirements-dev.txt`).

## Uso

```sh
# Una sola vez: crear la clave de firma (queda en ~/.occupancy-radar/signing_key.pem)
python -m tools.firmware keygen

# Después de cada build: firmar y ver los datos de la imagen
idf.py -C firmware/radar-node build
python -m tools.firmware sign

# Placa nueva: grabar bootloader, tabla de particiones y la app firmada
python -m tools.firmware flash --port COM5 --key ~/.occupancy-radar/signing_key.pem
# y después aprovisionarla
python -m tools.provision occ-a1b2c3.zip --ssid MiRed --port COM5
```

| Subcomando | Opción | Para qué |
|---|---|---|
| `keygen` | `--out` | Dónde guardar la clave. Por defecto `~/.occupancy-radar/signing_key.pem`. Se niega a pisar una que ya existe. |
| `sign` | `--key` | Clave de firma. Por defecto la de `keygen`. |
| | `--bin` | Imagen sin firmar. Por defecto `firmware/radar-node/build/radar-node.bin`. |
| | `--out` | Imagen firmada. Por defecto al lado, `radar-node-signed.bin`. |
| `flash` | `--port` | Puerto serie del nodo (`COM5`, `/dev/ttyACM0`). |
| | `--signed` | Imagen firmada para grabar. Por defecto `firmware/radar-node/build/radar-node-signed.bin`. |
| | `--key` | Opcional: verificar además que esté firmada con esta clave y no con otra. |

`sign` muestra el proyecto, la versión, el tamaño, el sha256 y la huella de la clave. Para actualizar los nodos se sube `radar-node-signed.bin` en la página (Firmware), que muestra el mismo sha256. Si la versión termina en `-dirty`, la imagen se compiló con cambios sin commitear: avisa, pero firma igual.

## Qué verifica

- **`keygen` y `sign`** no aceptan una clave dentro del repositorio. Además el `.gitignore` excluye `*signing_key*` y `*.pem`.
- **`sign`**:
  - se niega a firmar una imagen que ya trae un bloque de firma (`espsecure` le agregaría otro sin avisar);
  - después de firmar, verifica la firma con la clave;
  - controla que la imagen firmada entre en el slot OTA más chico de [`partitions.csv`](../../firmware/radar-node/partitions.csv). La firma suma un sector de 4 KB.
- **`flash`**:
  - se niega a grabar una app sin firma válida;
  - con `--key`, también comprueba que la haya firmado esa clave;
  - toma los offsets y las opciones de grabado de `build/flasher_args.json`, que genera el build, y reemplaza la app del build por la firmada;
  - no toca la partición `certs` ni la NVS, así que una placa ya aprovisionada conserva su certificado y su Wi-Fi.

## La clave

- **Guardar una copia en un lugar seguro, fuera del repositorio.** Si se pierde, los nodos no aceptan más OTA: hay que volver a grabar cada uno por USB con una imagen firmada con una clave nueva.
- Si alguien la copia, puede firmar imágenes que los nodos van a aceptar. Lo que protege la firma y lo que no está en el [ADR 0004](../../docs/decisions/0004-firma-de-imagenes-sin-efuses.md).
- Cambiar de clave sin pasar por USB queda para más adelante. La idea es una imagen firmada con la clave vieja y con la nueva (secure boot V2 admite hasta tres bloques de firma), pero antes hay que probarlo en la placa.
