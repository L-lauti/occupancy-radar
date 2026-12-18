"""Captura de tramas reales del LD2450, para los tests y para comparar con el simulador.

    python -m tools.capture --port COM5 --seconds 30 --out captures/local/sala.bin --note "2 personas"
    python -m tools.capture --summary captures/local/sala.bin

Guarda los bytes tal como llegan de la UART, sin agregar ni sacar nada, así el archivo se puede pasar
directo a cualquiera de los parsers. Al lado deja un .json con el puerto, la velocidad, la fecha, la
nota y un resumen de lo que se leyó.
"""

from __future__ import annotations

import argparse
import json
import math
import sys
import time
from collections import Counter
from collections.abc import Callable
from datetime import UTC, datetime
from pathlib import Path
from typing import Any, BinaryIO

from tools.serial_port import DEFAULT_BAUD, open_serial
from tools.sim.frames import MAX_TARGETS, Report, parse_stream


def record(port: Any, seconds: float, sink: BinaryIO, clock: Callable[[], float] = time.monotonic) -> int:
    """Copia al archivo todo lo que llega del puerto durante `seconds` segundos. Devuelve los bytes."""
    end = clock() + seconds
    total = 0
    while clock() < end:
        chunk = port.read(max(1, port.in_waiting))
        if chunk:
            sink.write(chunk)
            total += len(chunk)
    return total


def summarize(data: bytes) -> dict[str, Any]:
    parsed = parse_stream(data)
    reports = [frame for frame in parsed.frames if isinstance(frame, Report)]
    per_report = Counter(len(r.targets) for r in reports)
    ranges = [math.hypot(t.x, t.y) for r in reports for t in r.targets]
    stats = parsed.stats
    return {
        "bytes": len(data),
        "reports": stats.reports,
        "acks": stats.acks,
        "commands": stats.commands,
        "bad_frames": stats.bad_frames,
        "skipped_bytes": stats.skipped_bytes,
        "pending_bytes": len(parsed.pending),
        "targets_per_report": {str(n): per_report.get(n, 0) for n in range(MAX_TARGETS + 1)},
        "max_range_mm": round(max(ranges)) if ranges else None,
    }


def format_summary(summary: dict[str, Any]) -> str:
    per_report = ", ".join(f"{n}: {count}" for n, count in summary["targets_per_report"].items())
    max_range = summary["max_range_mm"]
    return "\n".join(
        [
            f"bytes: {summary['bytes']}",
            f"tramas de reporte: {summary['reports']}",
            f"ACK: {summary['acks']}  comandos: {summary['commands']}",
            f"tramas inválidas: {summary['bad_frames']}  bytes descartados: {summary['skipped_bytes']}",
            f"bytes sin completar al final: {summary['pending_bytes']}",
            f"reportes por cantidad de objetivos: {per_report}",
            f"alcance máximo: {f'{max_range} mm' if max_range is not None else '-'}",
        ]
    )


def capture(
    port_name: str, baud: int, seconds: float, out: Path, note: str, port: Any = None
) -> dict[str, Any]:
    """Graba el puerto en `out` y escribe el .json al lado. `port` permite pasar un puerto ya abierto."""
    out.parent.mkdir(parents=True, exist_ok=True)
    started_at = datetime.now(UTC).isoformat(timespec="seconds")
    if port is None:
        with open_serial(port_name, baud) as opened, out.open("wb") as sink:
            record(opened, seconds, sink)
    else:
        with out.open("wb") as sink:
            record(port, seconds, sink)
    meta = {
        "port": port_name,
        "baud": baud,
        "started_at": started_at,
        "seconds": seconds,
        "note": note,
        "summary": summarize(out.read_bytes()),
    }
    out.with_suffix(".json").write_text(
        json.dumps(meta, indent=2, ensure_ascii=False) + "\n", encoding="utf-8"
    )
    return meta


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="python -m tools.capture", description=__doc__.splitlines()[0])
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument("--port", help='puerto serie ("COM5", "/dev/ttyUSB0") o URL de pyserial')
    mode.add_argument("--summary", type=Path, metavar="ARCHIVO", help="resumir una captura existente")
    parser.add_argument("--out", type=Path, help="archivo .bin donde guardar la captura")
    parser.add_argument("--seconds", type=float, default=30.0)
    parser.add_argument("--baud", type=int, default=DEFAULT_BAUD)
    parser.add_argument("--note", default="", help="qué había frente al radar")
    return parser


def main(argv: list[str] | None = None) -> int:
    parser = build_parser()
    args = parser.parse_args(argv)
    if args.summary is not None:
        print(format_summary(summarize(args.summary.read_bytes())))
        return 0
    if args.out is None:
        parser.error("con --port hace falta --out")
    print(f"Grabando {args.port} durante {args.seconds:g} s en {args.out}", file=sys.stderr)
    meta = capture(args.port, args.baud, args.seconds, args.out, args.note)
    print(format_summary(meta["summary"]))
    return 0
