# 0003. Alta de dispositivos con un certificado propio emitido por el servidor

- Estado: aceptada
- Fecha: 2026-12-17

## Contexto

La página de la flota tiene un botón "Agregar dispositivo". Hace falta decidir con qué credencial se conecta cada dispositivo al broker y quién la emite.

Requisitos:

- Cada dispositivo tiene que poder publicar solo sus propios datos y recibir solo sus propios comandos.
- Dar de alta un dispositivo tiene que ser una operación de un minuto, desde la página o desde la Pi, sin herramientas en la PC.
- Ningún secreto puede terminar en el repositorio, que es público.

## Decisión

**Un certificado X.509 por dispositivo, firmado por una CA que vive en el servidor.** El broker acepta solo conexiones con TLS mutuo y usa el CN del certificado como usuario (`require_certificate` y `use_identity_as_username` en mosquitto). Las ACL usan ese usuario (`%u`) para limitar cada dispositivo a `occ/v1/{su id}/`.

- La CA (EC P-256, 10 años) la crea el servicio `pki-init` de Docker Compose la primera vez que se levanta el stack y queda en el volumen `pki` de la Pi. El mismo servicio emite los certificados del broker, de la página, de la ingesta y de la API, y los renueva cuando cambian los nombres de `SERVER_HOSTS` o faltan menos de 30 días para que venzan.
- Al dar de alta un dispositivo, el servidor genera una clave EC P-256 y un certificado con CN igual al ID del dispositivo, válido por 5 años, y devuelve un `.zip` con `device.json` (ID, nombre, tipo y dirección del broker), `ca.crt`, `device.crt`, `device.key` y un `README.txt`.
- **La clave privada del dispositivo existe solo en ese `.zip`.** El servidor no la guarda. Si se pierde, se da de baja el dispositivo y se da de alta de nuevo.
- La CA de los dispositivos es independiente de la clave de firma del firmware. Esa clave se queda en la PC del dueño del proyecto: el servidor distribuye imágenes, pero no puede firmarlas.

## Alternativas descartadas

- **Usuario y contraseña en el broker.** Es lo más simple de explicar, pero la contraseña viaja en cada conexión, se puede probar por fuerza bruta contra el broker y hay que guardarla en algún lado para cargarla en el dispositivo. Con certificados no hay nada que adivinar y el mismo mecanismo autentica también al servidor ante el dispositivo.
- **Un certificado compartido por todos los dispositivos.** Si se filtra uno, se filtran todos, y las ACL no pueden distinguir un dispositivo de otro.
- **La CA en la PC (`tools/pki`, como estaba planificado en `design.md`).** Es más seguro para la clave de la CA, pero obliga a tener la PC a mano para cada alta. Para un banco de pruebas con pocos dispositivos pesa más poder dar de alta desde la página.
- **Que el dispositivo genere su clave y mande un CSR.** Es lo correcto a largo plazo, porque la clave nunca sale del chip, pero necesita firmware que todavía no existe. Queda como mejora (ver abajo).

## Consecuencias

- Quien tenga el `.zip` de un dispositivo puede hacerse pasar por él. El `.zip` se descarga por HTTPS con sesión iniciada, está en el `.gitignore` y el `README.txt` que trae lo advierte.
- Quien tome control de la Pi puede emitir certificados válidos con la CA. Se mitiga con SSH solo con clave y las actualizaciones de seguridad automáticas de `server/pi/setup.sh`. Además, la clave de la CA tiene permisos 600 y dentro de los contenedores solo la lee el usuario sin privilegios del backend; mosquitto no puede leerla.
- **Todavía no hay revocación.** Dar de baja un dispositivo lo saca del registro y borra su estado retenido, y desde ese momento el servidor descarta todo lo que publique; pero el broker todavía acepta su conexión TLS hasta que el certificado vence. Para cerrarlo hace falta una CRL (`crlfile` en mosquitto) que se regenere con cada baja.
- Para usar la página sin advertencias, el navegador tiene que confiar en `ca.crt` (ver `server/README.md`).

## Mejoras planificadas

1. CRL en el broker, actualizada al dar de baja un dispositivo.
2. Alta por CSR: el nodo genera la clave en el ESP32-C3 y solo manda la parte pública. Con el cifrado del NVS (fase 6 del roadmap) la clave queda protegida en la flash.
3. Para AWS IoT Core (fase 5), la misma idea con la CA registrada en AWS o con certificados emitidos por AWS.
