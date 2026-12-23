# Aprovisionamiento de un nodo

Graba en la partición NVS `certs` del ESP32-C3 lo que el nodo necesita para conectarse: el id, el nombre y el broker del alta, la CA, su certificado y su clave privada, y la red Wi-Fi. Toma todo del `.zip` que descarga la página al dar de alta el dispositivo ([ADR 0003](../../docs/decisions/0003-alta-de-dispositivos-con-certificado.md)); la herramienta no emite certificados.

## Uso

Con `requirements-dev.txt` instalado, o solo `pip install -r tools/requirements-provision.txt` (esptool y el generador de particiones NVS de Espressif), y el nodo conectado por USB:

```sh
# Generar la partición y grabarla en la placa
python -m tools.provision occ-a1b2c3.zip --ssid MiRed --port COM5

# Solo generar el .bin, para grabarlo después
python -m tools.provision occ-a1b2c3.zip --ssid MiRed

# Placa de pruebas (ESP32 clásico)
python -m tools.provision occ-d4e5f6.zip --ssid MiRed --port COM3 --chip esp32
```

La contraseña del Wi-Fi se pide por teclado. Para usarla en un script se puede pasar en la variable `OCC_WIFI_PASS`; nunca va en la línea de comandos, ni en la de esta herramienta ni en la que arma para esptool. Si la red es abierta se deja vacía.

| Opción | Para qué |
|---|---|
| `bundle` | El `.zip` del alta. |
| `--ssid` | Red Wi-Fi del nodo (2,4 GHz; 1 a 32 bytes). |
| `--port` | Puerto serie del nodo (`COM5`, `/dev/ttyACM0`). Sin él solo se genera el `.bin` en `tools/provision/out/` y se muestra el comando para grabarlo. |
| `--chip` | Chip de la placa: `esp32c3` (el nodo, por defecto) o `esp32` (la [placa de pruebas](../../docs/design.md#placa-de-pruebas-esp32-sin-radar)). |
| `--force` | Grabar aunque el id del alta no sea el que sale de la MAC de la placa. |
| `--keep` | Después de grabar, guardar una copia del `.bin` en `tools/provision/out/`. |

## Qué verifica antes de grabar

- Que el `.zip` tenga `device.json`, `ca.crt`, `device.crt` y `device.key`, que los PEM sean del tipo esperado y entren en una entrada de la NVS, y que el id, el nombre, el tipo y el broker respeten los mismos límites que el servidor y el firmware.
- Que la contraseña tenga entre 8 y 64 caracteres (o esté vacía para una red abierta).
- Con `--port`, lee la MAC de la placa con esptool y compara el id del alta con el que calcula el firmware (`occ-` y los últimos 3 bytes de la MAC). Si no coinciden, no graba: lo más probable es que el `.zip` sea de otra placa. Si el id se eligió a mano al dar de alta, `--force` graba igual y el firmware usa el id del alta (lo avisa en el log de arranque).

El offset y el tamaño de la partición salen de [`firmware/radar-node/partitions.csv`](../../firmware/radar-node/partitions.csv), así que no hay que copiarlos a mano.

## Qué queda en la placa

Todo va en el namespace `occ` de la partición `certs`:

| Clave | Contenido |
|---|---|
| `device_id`, `name`, `type` | Datos del alta. |
| `broker_host`, `broker_port` | Dónde está el broker MQTT (puerto 8883 con mTLS). |
| `ca`, `crt`, `key` | CA del servidor, certificado y clave privada del nodo, en PEM. |
| `wifi_ssid`, `wifi_pass` | Red Wi-Fi (`wifi_pass` no se graba si la red es abierta). |
| `prov_id` | Id aleatorio de este aprovisionamiento. |

En el primer arranque después de aprovisionar, el nodo se conecta al Wi-Fi y al broker y apaga el Bluetooth del radar. Lo hace una sola vez por `prov_id`: volver a aprovisionar la placa lo repite, y el resultado aparece en el log de arranque que llega a la página.

Volver a correr la herramienta reemplaza la partición entera. Sirve para cambiar de red Wi-Fi o para grabar el `.zip` nuevo después de volver a emitir el certificado desde la página.

## Cuidado con el `.bin`

El `.bin` tiene la clave privada del nodo y la contraseña del Wi-Fi en texto plano.

- Al grabar directo con `--port`, se genera en una carpeta temporal y se borra al terminar.
- Con `--keep` o sin `--port`, queda en `tools/provision/out/`, que está en el `.gitignore`. Conviene borrarlo cuando ya no haga falta.
- El `.zip` del alta también trae la clave privada: guardalo fuera del repositorio.

La partición `certs` no está cifrada en la placa: el cifrado de la flash y del NVS quema eFuses, así que se hace solo en una placa de repuesto.
