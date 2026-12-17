"""Personas simuladas caminando frente al radar.

Usa las mismas unidades que reporta el LD2450: x e y en mm (y hacia adelante, x a los costados) y la
velocidad en cm/s. Como el sensor real, informa hasta 3 objetivos dentro de ±60° y 6 m. Acá la
velocidad es positiva cuando la persona se aleja; el signo del sensor real se confirma en la Fase 2.
"""

from __future__ import annotations

import math
import random
from dataclasses import dataclass, field

RANGE_MM = 6000
FOV_DEG = 60.0
MAX_TARGETS = 3
# Valor fijo para la simulación. El sensor real informa la resolución de distancia de cada objetivo.
RESOLUTION_MM = 360


def in_view(x: float, y: float) -> bool:
    if y <= 0:
        return False
    return math.hypot(x, y) <= RANGE_MM and abs(math.degrees(math.atan2(x, y))) <= FOV_DEG


def _point(rng: random.Random, min_r: float, max_r: float, max_deg: float) -> tuple[float, float]:
    r = rng.uniform(min_r, max_r)
    a = math.radians(rng.uniform(-max_deg, max_deg))
    return r * math.sin(a), r * math.cos(a)


@dataclass
class Person:
    x: float
    y: float
    goal: tuple[float, float]
    speed_mm_s: float
    pause_s: float = 0.0
    leaving: bool = False
    radial_cm_s: float = 0.0


@dataclass
class Crowd:
    """Gente que entra al campo del radar, camina entre puntos, a veces se queda quieta y se va."""

    seed: int | None = None
    arrivals_per_min: float = 2.0
    people: list[Person] = field(default_factory=list)

    def __post_init__(self) -> None:
        self.rng = random.Random(self.seed)

    def _spawn(self) -> None:
        x, y = _point(self.rng, 6200, 6400, 50)  # entra desde el fondo, apenas fuera de alcance
        self.people.append(
            Person(x, y, goal=_point(self.rng, 800, 5000, 45), speed_mm_s=self.rng.uniform(400, 1200))
        )

    def _new_goal(self, p: Person) -> None:
        if self.rng.random() < 0.4:
            p.leaving = True
            side = self.rng.choice((-1, 1))
            p.goal = (
                (side * 7000.0, self.rng.uniform(1500, 6000)) if self.rng.random() < 0.5 else (0.0, 7500.0)
            )
        else:
            p.goal = _point(self.rng, 800, 5000, 45)
            p.pause_s = self.rng.uniform(2, 15)

    def step(self, dt: float) -> list[dict[str, int]]:
        """Avanza la simulación dt segundos y devuelve los objetivos como los informaría el radar."""
        if len(self.people) < 4 and self.rng.random() < self.arrivals_per_min / 60 * dt:
            self._spawn()
        for p in self.people:
            old_r = math.hypot(p.x, p.y)
            if p.pause_s > 0:
                p.pause_s -= dt
                # Quieto pero respirando: el radar ve un poco de movimiento.
                p.x += self.rng.uniform(-15, 15)
                p.y += self.rng.uniform(-15, 15)
            else:
                dx, dy = p.goal[0] - p.x, p.goal[1] - p.y
                dist = math.hypot(dx, dy)
                move = p.speed_mm_s * dt
                if dist <= move:
                    p.x, p.y = p.goal
                    if not p.leaving:
                        self._new_goal(p)
                else:
                    p.x += dx / dist * move
                    p.y += dy / dist * move
            p.radial_cm_s = (math.hypot(p.x, p.y) - old_r) / dt / 10
        # Los que se iban y llegaron a su punto de salida (fuera del campo) desaparecen.
        self.people = [p for p in self.people if not (p.leaving and (p.x, p.y) == p.goal)]
        return self.targets()

    def targets(self) -> list[dict[str, int]]:
        visible = sorted((p for p in self.people if in_view(p.x, p.y)), key=lambda p: math.hypot(p.x, p.y))
        return [
            {"x": round(p.x), "y": round(p.y), "speed": round(p.radial_cm_s), "res": RESOLUTION_MM}
            for p in visible[:MAX_TARGETS]
        ]

    def clear(self) -> None:
        self.people.clear()
