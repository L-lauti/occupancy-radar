"""Configuración del backend, tomada de variables de entorno."""

from __future__ import annotations

import os
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class Settings:
    pki_dir: Path = Path("/pki")
    firmware_dir: Path = Path("/data/firmware")
    redis_url: str = "redis://redis:6379/0"
    mqtt_host: str = "mosquitto"
    mqtt_port: int = 8883
    # Nombres e IPs con los que los dispositivos y el navegador llegan al servidor. El primero se graba
    # en los dispositivos al darlos de alta y es el que va en las URLs de firmware.
    server_hosts: tuple[str, ...] = ("localhost",)
    https_port: int = 443

    @property
    def public_host(self) -> str:
        return self.server_hosts[0]

    def firmware_url(self, sha256: str) -> str:
        host = f"[{self.public_host}]" if ":" in self.public_host else self.public_host
        port = "" if self.https_port == 443 else f":{self.https_port}"
        return f"https://{host}{port}/fw/{sha256}.bin"


def load() -> Settings:
    hosts = tuple(h.strip() for h in os.environ.get("SERVER_HOSTS", "").split(",") if h.strip())
    return Settings(
        pki_dir=Path(os.environ.get("PKI_DIR", "/pki")),
        firmware_dir=Path(os.environ.get("FIRMWARE_DIR", "/data/firmware")),
        redis_url=os.environ.get("REDIS_URL", "redis://redis:6379/0"),
        mqtt_host=os.environ.get("MQTT_HOST", "mosquitto"),
        mqtt_port=int(os.environ.get("MQTT_PORT", "8883")),
        server_hosts=hosts or ("localhost",),
        https_port=int(os.environ.get("HTTPS_PORT", "443")),
    )
