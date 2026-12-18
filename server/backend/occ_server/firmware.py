"""Lectura de imágenes de app de ESP-IDF (.bin): proyecto, versión y chip, sacados del propio archivo."""

from __future__ import annotations

import hashlib
from dataclasses import asdict, dataclass

IMAGE_MAGIC = 0xE9
APP_DESC_MAGIC = 0xABCD5432
# esp_image_header_t (24 bytes) + esp_image_segment_header_t (8 bytes): ahí empieza esp_app_desc_t.
APP_DESC_OFFSET = 32
# Valores de esp_chip_id_t en el encabezado de la imagen.
CHIP_IDS = {
    0x0000: "esp32",
    0x0002: "esp32s2",
    0x0005: "esp32c3",
    0x0009: "esp32s3",
    0x000C: "esp32c2",
    0x000D: "esp32c6",
    0x0010: "esp32h2",
    0x0012: "esp32p4",
}


class InvalidImage(ValueError):
    """El archivo no es una imagen de app de ESP-IDF."""


@dataclass(frozen=True)
class AppImage:
    project: str
    version: str
    chip: str
    idf_version: str
    built: str
    size: int
    sha256: str
    # El sha256 del ELF de esa compilación. Un core dump trae su comienzo: así se sabe con qué ELF
    # se lee.
    elf_sha256: str

    def as_dict(self) -> dict[str, object]:
        return asdict(self)


def _cstr(data: bytes, offset: int, length: int) -> str:
    return data[offset : offset + length].split(b"\0", 1)[0].decode("utf-8", "replace").strip()


def parse_app_image(data: bytes) -> AppImage:
    if len(data) < APP_DESC_OFFSET + 256:
        raise InvalidImage("El archivo es demasiado chico para ser una imagen de ESP-IDF.")
    if data[0] != IMAGE_MAGIC:
        raise InvalidImage("No es una imagen de app de ESP-IDF: no empieza con 0xE9.")
    desc = APP_DESC_OFFSET
    if int.from_bytes(data[desc : desc + 4], "little") != APP_DESC_MAGIC:
        raise InvalidImage("La imagen no tiene la descripción de app de ESP-IDF (esp_app_desc_t).")
    chip_id = int.from_bytes(data[12:14], "little")
    version = _cstr(data, desc + 16, 32)
    project = _cstr(data, desc + 48, 32)
    if not version or not project:
        raise InvalidImage("La imagen no dice su versión o su proyecto.")
    built = f"{_cstr(data, desc + 96, 16)} {_cstr(data, desc + 80, 16)}".strip()
    return AppImage(
        project=project,
        version=version,
        chip=CHIP_IDS.get(chip_id, f"0x{chip_id:04x}"),
        idf_version=_cstr(data, desc + 112, 32),
        built=built,
        size=len(data),
        sha256=hashlib.sha256(data).hexdigest(),
        elf_sha256=elf_sha256(data),
    )


def elf_sha256(data: bytes) -> str:
    """El sha256 del ELF que guarda esp_app_desc_t. Alcanza con el comienzo de la imagen."""
    return data[APP_DESC_OFFSET + 144 : APP_DESC_OFFSET + 176].hex()
