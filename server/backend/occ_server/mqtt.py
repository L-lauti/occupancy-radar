"""Conexión del backend al broker con TLS mutuo.

Cada servicio tiene su propio certificado de cliente (`ingest` o `api`). El broker usa su CN como usuario
para el ACL y como client id, así que el id de cada conexión es el nombre del certificado.
"""

from __future__ import annotations

import asyncio
import json
import ssl
from typing import Any, Protocol

import aiomqtt

from .config import Settings

TOPIC_ROOT = "occ/v1"


def tls_context(settings: Settings, identity: str) -> ssl.SSLContext:
    pki = settings.pki_dir
    ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=str(pki / "ca.crt"))
    ctx.load_cert_chain(str(pki / f"{identity}.crt"), str(pki / f"{identity}.key"))
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    return ctx


def client(settings: Settings, identity: str, **kwargs: Any) -> aiomqtt.Client:
    """Cliente con el certificado `identity`. Se manda el mismo client id que el broker le va a asignar."""
    return aiomqtt.Client(
        settings.mqtt_host,
        settings.mqtt_port,
        identifier=identity,
        tls_context=tls_context(settings, identity),
        **kwargs,
    )


def topic(device_id: str, kind: str) -> str:
    return f"{TOPIC_ROOT}/{device_id}/{kind}"


class MessagePublisher(Protocol):
    async def publish(
        self, topic: str, payload: dict[str, Any] | None, *, qos: int = 1, retain: bool = False
    ) -> None: ...


class Publisher:
    """Publica mensajes del backend (comandos, limpieza de retenidos) con una conexión corta por mensaje.

    Los comandos son pocos y los dispara una persona desde la página, así que no hace falta mantener
    una conexión abierta, y así un reinicio del broker no deja a la API con una conexión rota.

    Todas las conexiones usan el certificado `api` y por lo tanto el mismo client id: si se abrieran dos
    a la vez, el broker cerraría la primera. Por eso se publica de a un mensaje.
    """

    def __init__(self, settings: Settings) -> None:
        self.settings = settings
        self._lock = asyncio.Lock()

    async def publish(
        self, topic: str, payload: dict[str, Any] | None, *, qos: int = 1, retain: bool = False
    ) -> None:
        data = json.dumps(payload, ensure_ascii=False) if payload is not None else None
        async with self._lock, client(self.settings, "api", timeout=10) as c:
            await c.publish(topic, data, qos=qos, retain=retain)
