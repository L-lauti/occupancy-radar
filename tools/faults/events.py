"""Revisar los eventos que guardó el servidor después de una prueba de fallas (broker caído, sin energía).

    ssh pi 'docker exec occupancy-radar-redis-1 redis-cli --json XRANGE events:occ-a1b2c3 - +' > eventos.json
    python -m tools.faults events eventos.json --since 1797600000

Lee el stream `events:{id}` de Redis tal como lo devuelve `redis-cli --json XRANGE`, o la lista que devuelve
la API (`GET /api/devices/{id}/events`), y verifica lo que promete la cola de eventos del nodo
(docs/decisions/0005-cola-de-eventos.md): que no falte ningún `seq`, que ninguno esté dos veces y que estén
guardados en orden. También dice cuántos eventos llegaron tarde, es decir, los que esperaron en la cola.
"""

from __future__ import annotations

import argparse
import json
import math
import sys
from collections import Counter
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path
from typing import Any

# Un evento que tardó más que esto entre el nodo (`ts`) y el servidor (`rx`) esperó en la cola. Deja margen
# para la diferencia entre los relojes, que el SNTP corrige pero no a cero.
DEFAULT_LATE_SECONDS = 5.0


@dataclass
class Report:
    events: int = 0
    first_seq: int | None = None
    last_seq: int | None = None
    duplicates: dict[int, int] = field(default_factory=dict)  # seq -> veces que está
    missing: list[int] = field(default_factory=list)
    out_of_order: list[tuple[int, int]] = field(default_factory=list)  # (seq anterior, seq que vino después)
    without_seq: int = 0
    late: int = 0
    max_delay: float = 0.0
    late_from: float | None = None  # `ts` del primer y del último evento que llegó tarde
    late_to: float | None = None

    @property
    def ok(self) -> bool:
        problems = self.duplicates or self.missing or self.out_of_order or self.without_seq
        return self.events > 0 and not problems


def load_events(data: Any) -> list[dict[str, Any]]:
    """Los eventos en el orden en que se guardaron, desde `redis-cli --json XRANGE` o desde la API."""
    if not isinstance(data, list):
        raise ValueError("se esperaba una lista: la salida de redis-cli --json XRANGE o la de la API")
    events: list[dict[str, Any]] = []
    for item in data:
        if isinstance(item, dict):  # API: un objeto por evento
            events.append(item)
        elif isinstance(item, list) and len(item) == 2 and isinstance(item[1], list):
            # XRANGE: [id del stream, [campo, valor, campo, valor...]]; el evento va en el campo "json"
            fields = dict(zip(item[1][::2], item[1][1::2], strict=True))
            if "json" not in fields:
                raise ValueError(f"la entrada {item[0]} del stream no tiene el campo json")
            events.append(json.loads(fields["json"]))
        else:
            raise ValueError(f"entrada que no se reconoce: {item!r:.80}")
    # La API devuelve primero el más nuevo (XREVRANGE): se la da vuelta, al orden en que se guardaron.
    if data and all(isinstance(item, dict) for item in data):
        events.reverse()
    return events


def _has_seq(e: dict[str, Any]) -> bool:
    seq = e.get("seq")
    return isinstance(seq, int) and not isinstance(seq, bool)


def _has_ts(e: dict[str, Any]) -> bool:
    return isinstance(e.get("ts"), int | float)


def check(
    events: list[dict[str, Any]],
    since: float | None = None,
    from_seq: int | None = None,
    late_seconds: float = DEFAULT_LATE_SECONDS,
) -> Report:
    """Revisa los eventos con `ts >= since` y `seq >= from_seq`; los anteriores son de otras pruebas.

    Los que el nodo generó antes de tener hora no traen `ts`: con `since` se ubican por su seq, y entran
    desde el primer seq con `ts >= since`. Si no, uno sin `ts` de una prueba anterior abriría un hueco
    falso hasta el corte.
    """
    rep = Report()
    seqs: list[int] = []
    since_seq: float | None = None
    if since is not None:
        # Sin ningún evento con hora en el rango, el corte queda después de todos.
        since_seq = min(
            (e["seq"] for e in events if _has_seq(e) and _has_ts(e) and e["ts"] >= since),
            default=math.inf,
        )
    for e in events:
        ts = e.get("ts")
        if since is not None and _has_ts(e) and ts < since:
            continue
        if not _has_seq(e):
            rep.without_seq += 1
            continue
        seq = e["seq"]
        if from_seq is not None and seq < from_seq:
            continue
        if since_seq is not None and not _has_ts(e) and seq < since_seq:
            continue
        rep.events += 1
        if seqs and seq <= seqs[-1] and seq not in seqs:
            rep.out_of_order.append((seqs[-1], seq))
        seqs.append(seq)
        rx = e.get("rx")
        if isinstance(ts, int | float) and isinstance(rx, int | float):
            delay = rx - ts
            if delay > late_seconds:
                rep.late += 1
                rep.max_delay = max(rep.max_delay, delay)
                rep.late_from = ts if rep.late_from is None else min(rep.late_from, ts)
                rep.late_to = ts if rep.late_to is None else max(rep.late_to, ts)
    if not seqs:
        return rep
    counts = Counter(seqs)
    rep.duplicates = {s: n for s, n in sorted(counts.items()) if n > 1}
    rep.first_seq, rep.last_seq = min(seqs), max(seqs)
    rep.missing = sorted(set(range(rep.first_seq, rep.last_seq + 1)) - counts.keys())
    return rep


def _ranges(values: list[int]) -> str:
    """[3, 4, 5, 9] -> "3-5, 9"."""
    parts: list[str] = []
    start = prev = None
    for v in [*values, None]:
        if start is not None and v is not None and prev is not None and v == prev + 1:
            prev = v
            continue
        if start is not None:
            parts.append(str(start) if start == prev else f"{start}-{prev}")
        start = prev = v
    return ", ".join(parts)


def _time(ts: float) -> str:
    return datetime.fromtimestamp(ts).strftime("%H:%M:%S")


def format_report(rep: Report) -> str:
    if rep.events == 0:
        return "No hay eventos en el rango pedido."
    lines = [f"eventos: {rep.events}, seq {rep.first_seq} a {rep.last_seq}"]
    lines.append(f"faltan: {len(rep.missing)}" + (f" ({_ranges(rep.missing)})" if rep.missing else ""))
    dup = ", ".join(f"{s} ({n} veces)" for s, n in rep.duplicates.items())
    lines.append(f"repetidos: {len(rep.duplicates)}" + (f" ({dup})" if dup else ""))
    lines.append(f"fuera de orden: {len(rep.out_of_order)}")
    lines.extend(f"  {b} llegó después de {a}" for a, b in rep.out_of_order[:10])
    if rep.without_seq:
        lines.append(f"sin seq: {rep.without_seq}")
    if rep.late and rep.late_from is not None and rep.late_to is not None:
        lines.append(
            f"llegaron tarde: {rep.late}, generados entre las {_time(rep.late_from)} y las "
            f"{_time(rep.late_to)}, hasta {rep.max_delay:.0f} s después"
        )
    else:
        lines.append("llegaron tarde: 0")
    lines.append("OK: no se perdió ni se repitió ningún evento" if rep.ok else "FALLA")
    return "\n".join(lines)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="python -m tools.faults", description=__doc__.split("\n\n")[0])
    sub = parser.add_subparsers(dest="command", required=True)
    ev = sub.add_parser("events", help="revisar los eventos que guardó el servidor")
    ev.add_argument("dump", help="salida de redis-cli --json XRANGE events:<id> - + o de la API (- = stdin)")
    ev.add_argument(
        "--since",
        type=float,
        help="solo eventos con ts (hora del nodo, epoch) desde este valor; los que no traen ts, "
        "desde el primer seq del rango",
    )
    ev.add_argument("--from-seq", type=int, help="solo eventos desde este seq")
    ev.add_argument(
        "--late", type=float, default=DEFAULT_LATE_SECONDS, help="segundos de demora para contar como tarde"
    )
    args = parser.parse_args(argv)

    text = sys.stdin.read() if args.dump == "-" else Path(args.dump).read_text(encoding="utf-8")
    try:
        events = load_events(json.loads(text))
    except (ValueError, json.JSONDecodeError) as err:
        print(f"error: {err}", file=sys.stderr)
        return 2
    rep = check(events, since=args.since, from_seq=args.from_seq, late_seconds=args.late)
    print(format_report(rep))
    return 0 if rep.ok else 1
