"""Escenarios del simulador: qué ve el radar en cada trama.

Cada escenario es un generador infinito que devuelve, trama a trama, los objetivos de ese momento.
`damage()` agrega a cualquier escenario las fallas de una línea serie real: basura entre tramas, bytes
cambiados y tramas cortadas.
"""

from __future__ import annotations

import math
import random
from collections.abc import Callable, Iterable, Iterator

from tools.sim.frames import MAX_TARGETS, Target, encode_report
from tools.virtual_device.crowd import Crowd

# El LD2450 manda unas 10 tramas por segundo (docs/design.md; falta medirlo con el radar real).
FRAME_PERIOD_S = 0.1

Scenario = Callable[[random.Random], Iterator[list[Target]]]


def empty(rng: random.Random) -> Iterator[list[Target]]:
    """Nadie frente al radar."""
    while True:
        yield []


def people(rng: random.Random) -> Iterator[list[Target]]:
    """De 0 a 3 personas que entran, caminan, se quedan quietas un rato y se van."""
    crowd = Crowd(seed=rng.getrandbits(32), arrivals_per_min=3.0)
    while True:
        yield [Target(**t) for t in crowd.step(FRAME_PERIOD_S)]


def still(rng: random.Random) -> Iterator[list[Target]]:
    """Tres personas sentadas: casi no se mueven y la velocidad está en cero la mayor parte del tiempo."""
    seats = [(-900.0, 1800.0), (300.0, 2600.0), (1400.0, 3400.0)]
    while True:
        targets = []
        for x, y in seats:
            dx, dy = rng.gauss(0, 20), rng.gauss(0, 20)
            speed = rng.choice((0, 0, 0, 1, -1))
            targets.append(Target(round(x + dx), round(y + dy), speed))
        yield targets


def ghost(rng: random.Random) -> Iterator[list[Target]]:
    """Personas caminando y un reflejo quieto que aparece y desaparece (un ventilador, algo de metal)."""
    walkers = people(rng)
    ghost_x, ghost_y = 1500, 4200
    visible = False
    for targets in walkers:
        # Cambia de estado de a ratos, no en cada trama, como un reflejo real.
        if rng.random() < 0.05:
            visible = not visible
        if visible and len(targets) < MAX_TARGETS:
            jitter = round(rng.gauss(0, 40))
            targets = [*targets, Target(ghost_x + jitter, ghost_y - jitter, 0, ghost=True)]
        yield targets


SCENARIOS: dict[str, Scenario] = {
    "empty": empty,
    "people": people,
    "still": still,
    "ghost": ghost,
}


def people_in(targets: Iterable[Target]) -> int:
    """Personas de verdad entre los objetivos: lo que tendría que contar el nodo."""
    return sum(1 for t in targets if not t.ghost)


class Dropout:
    """El radar deja de ver a una persona unas tramas, como pasa con alguien quieto o tapado por otro.

    En cada trama, con probabilidad `rate`, esconde uno de los objetivos entre 1 y `max_frames` tramas.
    Mientras dura, lo sigue por cercanía: si la persona camina, se esconde la misma.
    """

    def __init__(self, rng: random.Random, rate: float, max_frames: int = 15) -> None:
        if not 0.0 <= rate <= 1.0:
            raise ValueError("rate tiene que estar entre 0 y 1")
        self.rng = rng
        self.rate = rate
        self.max_frames = max_frames
        self.hidden: list[tuple[int, int, int]] = []  # x, y, tramas que faltan

    def __call__(self, targets: list[Target]) -> list[Target]:
        visible = list(targets)
        still_hidden = []
        for x, y, left in self.hidden:
            near = [t for t in visible if math.hypot(t.x - x, t.y - y) < 500]
            if not near:
                continue  # se fue del campo: no hay nada que esconder
            target = min(near, key=lambda t: math.hypot(t.x - x, t.y - y))
            visible.remove(target)
            if left > 1:
                still_hidden.append((target.x, target.y, left - 1))
        self.hidden = still_hidden
        if visible and self.rng.random() < self.rate:
            target = self.rng.choice(visible)
            visible.remove(target)
            frames = self.rng.randint(1, self.max_frames)
            if frames > 1:
                self.hidden.append((target.x, target.y, frames - 1))
        return visible


def report_stream(scenario: Scenario, rng: random.Random) -> Iterator[bytes]:
    """Tramas de reporte del escenario, una por cada período."""
    for targets in scenario(rng):
        yield encode_report(targets)


def damage_frame(frame: bytes, rng: random.Random, rate: float) -> bytes:
    """Daña la trama con probabilidad `rate`: basura antes, un byte cambiado o la trama cortada."""
    if rng.random() >= rate:
        return frame
    kind = rng.randrange(3)
    if kind == 0:
        return rng.randbytes(rng.randint(1, 20)) + frame
    if kind == 1:
        pos = rng.randrange(len(frame))
        return frame[:pos] + bytes([frame[pos] ^ (1 << rng.randrange(8))]) + frame[pos + 1 :]
    return frame[: rng.randint(1, len(frame) - 1)]


def damage(frames: Iterable[bytes], rng: random.Random, rate: float) -> Iterator[bytes]:
    """Daña cada trama con probabilidad `rate` (ver `damage_frame`)."""
    if not 0.0 <= rate <= 1.0:
        raise ValueError("rate tiene que estar entre 0 y 1")
    for frame in frames:
        yield damage_frame(frame, rng, rate)


def frames_for(seconds: float) -> int:
    return math.ceil(seconds / FRAME_PERIOD_S)
