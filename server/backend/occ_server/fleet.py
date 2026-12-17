"""Alta y baja de dispositivos, compartidas por la API y la línea de comandos."""

from __future__ import annotations

import logging
import re
import secrets
import time

import aiomqtt

from . import mqtt, pki, store
from .config import Settings

log = logging.getLogger("occ_server.fleet")

TYPE_RE = re.compile(r"^[a-z0-9][a-z0-9_-]{1,31}$")
DEFAULT_TYPE = "radar-node"


class EnrollError(ValueError):
    """Datos inválidos para dar de alta un dispositivo."""


class DeviceExists(EnrollError):
    """Ya hay un dispositivo con ese ID."""


async def enroll(
    r: store.Redis,
    settings: Settings,
    *,
    name: str,
    device_type: str = DEFAULT_TYPE,
    device_id: str | None = None,
) -> tuple[str, bytes]:
    """Da de alta un dispositivo y devuelve su ID y el .zip con sus credenciales."""
    name = name.strip()
    if not 1 <= len(name) <= 64:
        raise EnrollError("El nombre tiene que tener entre 1 y 64 caracteres.")
    if not TYPE_RE.match(device_type):
        raise EnrollError("El tipo solo puede tener minúsculas, números, '-' y '_' (2 a 32 caracteres).")
    if device_id:
        device_id = device_id.strip().lower()
        if not pki.valid_device_id(device_id):
            raise EnrollError(
                "El ID solo admite minúsculas, números y '-' (3 a 32 caracteres, sin nombres reservados)."
            )
    else:
        device_id = f"occ-{secrets.token_hex(3)}"
        while await store.is_registered(r, device_id):
            device_id = f"occ-{secrets.token_hex(3)}"

    ca_key, ca_cert = pki.load_ca(settings.pki_dir)
    bundle, cert = pki.device_bundle(
        ca_key,
        ca_cert,
        device_id,
        name=name,
        device_type=device_type,
        broker_host=settings.public_host,
        broker_port=settings.mqtt_port,
    )
    # SADD es atómico: si dos altas piden el mismo ID a la vez, solo una gana.
    if not await r.sadd("devices", device_id):
        raise DeviceExists(f"Ya existe un dispositivo con el ID {device_id}.")
    await r.hset(
        f"device:{device_id}",
        mapping={
            "id": device_id,
            "name": name,
            "type": device_type,
            "state": "new",
            "created_at": time.time(),
            "cert_serial": f"{cert.serial_number:x}",
            "cert_expires": cert.not_valid_after_utc.date().isoformat(),
        },
    )
    return device_id, bundle


async def remove(
    r: store.Redis, publisher: mqtt.MessagePublisher, device_id: str, *, by: str | None = None
) -> None:
    """Da de baja un dispositivo. `by` es el usuario de la página, o None desde la línea de comandos."""
    await store.delete_device(r, device_id)
    await store.publish_live(r, "removed", device_id, None)
    try:
        # Borra el estado retenido en el broker para que no quede un "en línea" fantasma.
        await publisher.publish(mqtt.topic(device_id, "status"), None, retain=True)
    except aiomqtt.MqttError:
        log.warning("No se pudo borrar el estado retenido de %s", device_id)
    if by:
        text = f"{by} dio de baja {device_id}."
    else:
        text = f"Se dio de baja {device_id} desde la línea de comandos."
    log.info(text)
    await store.add_alert(r, device_id, "info", text, time.time())
