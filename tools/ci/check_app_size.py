"""Verifica que la imagen de una app de firmware entre en su slot OTA con margen.

ESP-IDF ya hace fallar el build cuando la app directamente no entra. Este
chequeo falla antes, cuando la imagen supera un tope de ocupación, para poder
revisar el mapa de particiones antes de que un despliegue en campo lo congele.

Uso:
    python tools/ci/check_app_size.py --partitions firmware/radar-node/partitions.csv \
        --bin firmware/radar-node/build/radar-node.bin [--max-fill 0.85]

Códigos de salida: 0 dentro del tope, 1 tope superado, 2 entrada inválida.
Si GITHUB_STEP_SUMMARY está definida, se agrega una tabla en Markdown al resumen del job.
"""

from __future__ import annotations

import argparse
import os
import sys
from dataclasses import dataclass
from pathlib import Path

DEFAULT_MAX_FILL = 0.85
APP_TYPE_NAMES = {"app", "0", "0x0", "0x00"}


@dataclass(frozen=True)
class Partition:
    name: str
    type: str
    subtype: str
    offset: int | None
    size: int

    @property
    def is_app(self) -> bool:
        return self.type.lower() in APP_TYPE_NAMES


@dataclass(frozen=True)
class SizeReport:
    image_bytes: int
    slot: Partition
    max_fill: float

    @property
    def fill(self) -> float:
        return self.image_bytes / self.slot.size

    @property
    def free_bytes(self) -> int:
        return self.slot.size - self.image_bytes

    @property
    def within_budget(self) -> bool:
        return self.fill <= self.max_fill


def parse_size(text: str) -> int:
    """Parsea un número de la tabla de particiones: decimal, hex con 0x o con sufijo K/M.

    Acepta los mismos formatos que gen_esp32part.py.
    """
    value = text.strip()
    if not value:
        raise ValueError("número vacío")
    multiplier = 1
    if value[-1] in "kK":
        multiplier, value = 1024, value[:-1]
    elif value[-1] in "mM":
        multiplier, value = 1024 * 1024, value[:-1]
    try:
        number = int(value, 0)
    except ValueError as exc:
        raise ValueError(f"número inválido: {text!r}") from exc
    if number < 0:
        raise ValueError(f"número negativo: {text!r}")
    return number * multiplier


def parse_partitions(text: str) -> list[Partition]:
    """Parsea el CSV de una tabla de particiones de ESP-IDF."""
    partitions = []
    for lineno, raw in enumerate(text.splitlines(), start=1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split(",")]
        if len(fields) < 5:
            raise ValueError(f"línea {lineno}: se esperaban al menos 5 campos y hay {len(fields)}")
        name, ptype, subtype, offset, size = fields[:5]
        try:
            partitions.append(
                Partition(
                    name=name,
                    type=ptype,
                    subtype=subtype,
                    offset=parse_size(offset) if offset else None,
                    size=parse_size(size),
                )
            )
        except ValueError as exc:
            raise ValueError(f"línea {lineno}: {exc}") from exc
    return partitions


def smallest_app_slot(partitions: list[Partition]) -> Partition:
    apps = [p for p in partitions if p.is_app]
    if not apps:
        raise ValueError("la tabla de particiones no tiene particiones de app")
    return min(apps, key=lambda p: p.size)


def evaluate(image_bytes: int, partitions: list[Partition], max_fill: float) -> SizeReport:
    if not 0 < max_fill <= 1:
        raise ValueError(f"el tope de ocupación tiene que estar en (0, 1] y es {max_fill}")
    return SizeReport(image_bytes=image_bytes, slot=smallest_app_slot(partitions), max_fill=max_fill)


def format_text(report: SizeReport, image_name: str) -> str:
    status = "OK" if report.within_budget else "EXCEDIDO"
    return (
        f"{status}: {image_name} ocupa {report.image_bytes} bytes, "
        f"{report.fill:.1%} del slot '{report.slot.name}' ({report.slot.size} bytes), "
        f"quedan {report.free_bytes} bytes libres, tope {report.max_fill:.0%}"
    )


def format_markdown(report: SizeReport, image_name: str) -> str:
    status = "✅ dentro del tope" if report.within_budget else "❌ tope superado"
    return "\n".join(
        [
            "### Tamaño de la app",
            "",
            "| Imagen | Tamaño (bytes) | Slot | Tamaño del slot (bytes) | Ocupación | Tope | Estado |",
            "|---|---:|---|---:|---:|---:|---|",
            f"| `{image_name}` | {report.image_bytes} | `{report.slot.name}` | {report.slot.size} "
            f"| {report.fill:.1%} | {report.max_fill:.0%} | {status} |",
            "",
        ]
    )


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--partitions", type=Path, required=True, help="CSV de la tabla de particiones")
    parser.add_argument("--bin", type=Path, required=True, help="imagen de la app (.bin)")
    parser.add_argument(
        "--max-fill",
        type=float,
        default=DEFAULT_MAX_FILL,
        help=f"fracción máxima del slot de app más chico que puede ocupar (por defecto {DEFAULT_MAX_FILL})",
    )
    args = parser.parse_args(argv)

    try:
        partitions = parse_partitions(args.partitions.read_text(encoding="utf-8"))
        image_bytes = args.bin.stat().st_size
        report = evaluate(image_bytes, partitions, args.max_fill)
    except (OSError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 2

    print(format_text(report, args.bin.name))
    summary_path = os.environ.get("GITHUB_STEP_SUMMARY")
    if summary_path:
        with open(summary_path, "a", encoding="utf-8") as summary:
            summary.write(format_markdown(report, args.bin.name))
    return 0 if report.within_budget else 1


if __name__ == "__main__":
    sys.exit(main())
