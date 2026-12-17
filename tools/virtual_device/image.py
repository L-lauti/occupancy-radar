"""Imágenes de app de ESP-IDF sintéticas, para probar las actualizaciones sin un ESP32.

Arma un .bin con el encabezado de imagen y la descripción de app (esp_app_desc_t) que lee el servidor:
proyecto, versión y chip. No es un programa que corra en un ESP32.

    python -m tools.virtual_device.image --version 0.2.0
    python -m tools.virtual_device.image --version 0.3.0 --project radar-node --out mi.bin
"""

from __future__ import annotations

import argparse
from pathlib import Path

IMAGE_MAGIC = 0xE9
APP_DESC_MAGIC = 0xABCD5432
APP_DESC_OFFSET = 32  # esp_image_header_t (24 bytes) + el primer esp_image_segment_header_t (8 bytes)
CHIPS = {"esp32": 0x0000, "esp32s2": 0x0002, "esp32c3": 0x0005, "esp32s3": 0x0009, "esp32c6": 0x000D}
DEFAULT_OUT = Path(__file__).parent / "out"


def build_image(
    *, project: str = "radar-node", version: str = "0.2.0", chip: str = "esp32c3", size: int = 64 * 1024
) -> bytes:
    if chip not in CHIPS:
        raise ValueError(f"Chip desconocido: {chip}. Opciones: {', '.join(CHIPS)}.")
    header = bytearray(24)
    header[0] = IMAGE_MAGIC
    header[1] = 1  # cantidad de segmentos
    header[12:14] = CHIPS[chip].to_bytes(2, "little")
    segment = bytearray(8)
    desc = bytearray(256)
    desc[0:4] = APP_DESC_MAGIC.to_bytes(4, "little")

    def put(offset: int, text: str, length: int) -> None:
        raw = text.encode()[: length - 1]
        desc[offset : offset + len(raw)] = raw

    put(16, version, 32)
    put(48, project, 32)
    put(80, "12:00:00", 16)
    put(96, "Dec 17 2026", 16)
    put(112, "virtual", 32)
    data = bytes(header + segment + desc)
    if size < len(data):
        raise ValueError(f"El tamaño mínimo es {len(data)} bytes.")
    return data + b"\xff" * (size - len(data))


def read_image(data: bytes) -> tuple[str, str]:
    """Devuelve (proyecto, versión) de una imagen de app. ValueError si no lo es."""
    if len(data) < APP_DESC_OFFSET + 256 or data[0] != IMAGE_MAGIC:
        raise ValueError("no es una imagen de app de ESP-IDF")
    desc = APP_DESC_OFFSET
    if int.from_bytes(data[desc : desc + 4], "little") != APP_DESC_MAGIC:
        raise ValueError("la imagen no tiene esp_app_desc_t")

    def cstr(offset: int, length: int) -> str:
        return data[desc + offset : desc + offset + length].split(b"\0", 1)[0].decode("utf-8", "replace")

    return cstr(48, 32), cstr(16, 32)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="Arma una imagen de app sintética para probar las OTA.")
    parser.add_argument("--version", required=True)
    parser.add_argument("--project", default="radar-node")
    parser.add_argument("--chip", default="esp32c3", choices=sorted(CHIPS))
    parser.add_argument("--size", type=int, default=64 * 1024, help="bytes (por defecto 64 KB)")
    parser.add_argument("--out", type=Path, help=f"archivo de salida (por defecto en {DEFAULT_OUT})")
    args = parser.parse_args(argv)
    out = args.out or DEFAULT_OUT / f"{args.project}-{args.version}.bin"
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_bytes(build_image(project=args.project, version=args.version, chip=args.chip, size=args.size))
    print(f"Listo: {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
