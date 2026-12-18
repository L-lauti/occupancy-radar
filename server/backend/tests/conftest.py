"""Fixtures compartidas de los tests del backend."""

from __future__ import annotations

from collections.abc import Iterator
from pathlib import Path
from typing import Any

import fakeredis
import pytest
from fakeredis import FakeAsyncRedis

from occ_server import config, pki


def make_image(
    *,
    project: str = "radar-node",
    version: str = "0.2.0",
    chip_id: int = 0x0005,
    size: int = 4096,
    elf_sha256: bytes = bytes(range(32)),
) -> bytes:
    """Arma una imagen de app de ESP-IDF mínima: encabezado, un segmento y esp_app_desc_t."""
    header = bytearray(24)
    header[0] = 0xE9
    header[1] = 1
    header[12:14] = chip_id.to_bytes(2, "little")
    segment = bytearray(8)
    desc = bytearray(256)
    desc[0:4] = (0xABCD5432).to_bytes(4, "little")

    def put(offset: int, text: str, length: int) -> None:
        raw = text.encode()[: length - 1]
        desc[offset : offset + len(raw)] = raw

    put(16, version, 32)
    put(48, project, 32)
    put(80, "12:00:00", 16)
    put(96, "Dec 17 2026", 16)
    put(112, "v5.5.7", 32)
    desc[144:176] = elf_sha256
    data = bytes(header + segment + desc)
    return data + b"\xff" * (size - len(data))


@pytest.fixture
def settings(tmp_path: Path) -> config.Settings:
    s = config.Settings(
        pki_dir=tmp_path / "pki",
        firmware_dir=tmp_path / "firmware",
        server_hosts=("192.168.1.25", "pi.local"),
    )
    pki.init(s.pki_dir, s.server_hosts)
    return s


@pytest.fixture
def redis_server() -> fakeredis.FakeServer:
    return fakeredis.FakeServer()


@pytest.fixture
def r(redis_server: fakeredis.FakeServer) -> Iterator[FakeAsyncRedis]:
    yield FakeAsyncRedis(server=redis_server, decode_responses=True)


class FakePublisher:
    def __init__(self) -> None:
        self.sent: list[dict[str, Any]] = []

    async def publish(
        self, topic: str, payload: dict[str, Any] | None, *, qos: int = 1, retain: bool = False
    ) -> None:
        self.sent.append({"topic": topic, "payload": payload, "qos": qos, "retain": retain})
