"""Simulador del LD2450: genera tramas de un escenario hacia un archivo o un puerto serie.

    python -m tools.sim --scenario people --seconds 60 --out captures/local/people.bin
    python -m tools.sim --scenario ghost --port COM5

Con un archivo escribe de una vez las tramas de `--seconds` segundos. Con un puerto las manda en tiempo
real, unas 10 por segundo, y contesta los comandos del nodo como el radar.
"""

from __future__ import annotations

import argparse
import itertools
import logging
import random
import time
from collections.abc import Callable, Iterator
from pathlib import Path
from typing import Any

from tools.serial_port import DEFAULT_BAUD, open_serial
from tools.sim.frames import Command, parse_stream
from tools.sim.radar import RadarState
from tools.sim.scenarios import FRAME_PERIOD_S, SCENARIOS, damage, frames_for, report_stream

log = logging.getLogger("sim")


def generate(scenario: str, seed: int | None, corrupt: float) -> Iterator[bytes]:
    """Stream infinito de tramas del escenario, dañadas con probabilidad `corrupt`."""
    rng = random.Random(seed)
    return damage(report_stream(SCENARIOS[scenario], rng), rng, corrupt)


def write_file(path: Path, chunks: Iterator[bytes], frames: int) -> int:
    path.parent.mkdir(parents=True, exist_ok=True)
    data = b"".join(itertools.islice(chunks, frames))
    path.write_bytes(data)
    return len(data)


def serve(
    port: Any,
    chunks: Iterator[bytes],
    radar: RadarState,
    frames: int | None = None,
    sleep: Callable[[float], None] = time.sleep,
    clock: Callable[[], float] = time.monotonic,
) -> int:
    """Manda una trama por período y contesta los comandos que lleguen. Devuelve las tramas mandadas."""
    pending = b""
    sent = 0
    deadline = clock()
    while frames is None or sent < frames:
        waiting = port.in_waiting
        if waiting:
            parsed = parse_stream(pending + port.read(waiting))
            pending = parsed.pending
            for frame in parsed.frames:
                if isinstance(frame, Command):
                    ack = radar.respond(frame)
                    port.write(ack)
                    log.info(radar.log[-1])
                    log.debug(
                        "comando 0x%04X valor %s -> %s", frame.command, frame.value.hex(" "), ack.hex(" ")
                    )
        port.write(next(chunks))
        sent += 1
        deadline += FRAME_PERIOD_S
        sleep(max(0.0, deadline - clock()))
    return sent


def fraction(text: str) -> float:
    value = float(text)
    if not 0.0 <= value <= 1.0:
        raise argparse.ArgumentTypeError("tiene que estar entre 0 y 1")
    return value


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="python -m tools.sim", description=__doc__.splitlines()[0])
    out = parser.add_mutually_exclusive_group(required=True)
    out.add_argument("--out", type=Path, help="archivo donde escribir las tramas")
    out.add_argument("--port", help='puerto serie ("COM5", "/dev/ttyUSB0") o URL de pyserial')
    parser.add_argument("--scenario", choices=sorted(SCENARIOS), default="people")
    parser.add_argument("--seconds", type=float, help="duración; con --out vale 60 si no se indica")
    parser.add_argument("--baud", type=int, default=DEFAULT_BAUD)
    parser.add_argument("--seed", type=int, help="repite siempre la misma simulación")
    parser.add_argument(
        "--corrupt",
        type=fraction,
        default=0.0,
        help="fracción de tramas dañadas, de 0 a 1 (por ejemplo 0.05)",
    )
    parser.add_argument("-v", "--verbose", action="store_true")
    return parser


def main(argv: list[str] | None = None) -> int:
    args = build_parser().parse_args(argv)
    logging.basicConfig(level=logging.DEBUG if args.verbose else logging.INFO, format="%(message)s")
    chunks = generate(args.scenario, args.seed, args.corrupt)

    if args.out is not None:
        frames = frames_for(args.seconds if args.seconds is not None else 60.0)
        size = write_file(args.out, chunks, frames)
        log.info("%d tramas (%d bytes) del escenario %s en %s", frames, size, args.scenario, args.out)
        return 0

    frames = frames_for(args.seconds) if args.seconds is not None else None
    with open_serial(args.port, args.baud) as port:
        log.info("Simulando %s en %s a %d baudios (Ctrl+C para cortar)", args.scenario, args.port, args.baud)
        try:
            sent = serve(port, chunks, RadarState(), frames)
        except KeyboardInterrupt:
            return 0
    log.info("%d tramas mandadas", sent)
    return 0
