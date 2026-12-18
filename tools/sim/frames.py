"""Tramas del protocolo serie del HLK-LD2450, para las herramientas de la PC.

Mismo formato que `components/ld2450` (ver docs/design.md, "Notas sobre el protocolo del LD2450"):

- Reporte: `AA FF 03 00`, 3 objetivos de 8 bytes (x, y, velocidad, resolución; u16 little-endian) y
  `55 CC`. En x, y y velocidad el bit 15 en 1 significa positivo y en 0 negativo; la magnitud son los
  15 bits de abajo. Una ranura con x = y = 0 está vacía.
- Comando y ACK: `FD FC FB FA`, largo u16, palabra de comando u16, valor y `04 03 02 01`. El ACK
  repite la palabra con el bit 0x0100 en 1 y empieza el valor con un estado u16 (0 = aceptado).

El parser de acá sigue el mismo criterio que el del firmware: ante una trama inválida descarta un
byte y vuelve a buscar, así que una trama buena dentro de una rota no se pierde. Además reconoce los
comandos que manda el nodo, para que el simulador pueda responderlos.
"""

from __future__ import annotations

import struct
from collections.abc import Sequence
from dataclasses import dataclass, field

REPORT_HEADER = bytes.fromhex("AAFF0300")
REPORT_TAIL = bytes.fromhex("55CC")
CMD_HEADER = bytes.fromhex("FDFCFBFA")
CMD_TAIL = bytes.fromhex("04030201")
REPORT_LEN = 30
MAX_TARGETS = 3
ACK_BIT = 0x0100
MAX_MAGNITUDE = 0x7FFF
# Largo del contenido (palabra de comando + valor) que se acepta: el ACK más largo trae 36 bytes.
MIN_PAYLOAD = 2
MAX_PAYLOAD = 36

# Palabras de comando (las mismas que components/ld2450/include/ld2450.h).
CMD_ENABLE_CONFIG = 0x00FF
CMD_END_CONFIG = 0x00FE
CMD_SINGLE_TARGET = 0x0080
CMD_MULTI_TARGET = 0x0090
CMD_QUERY_TRACKING = 0x0091
CMD_READ_FIRMWARE = 0x00A0
CMD_SET_BAUD = 0x00A1
CMD_FACTORY_RESET = 0x00A2
CMD_RESTART = 0x00A3
CMD_BLUETOOTH = 0x00A4
CMD_GET_MAC = 0x00A5
CMD_QUERY_ZONES = 0x00C1
CMD_SET_ZONES = 0x00C2


@dataclass(frozen=True)
class Target:
    """Un objetivo en las unidades del radar: posición en mm y velocidad en cm/s."""

    x: int
    y: int
    speed: int = 0
    res: int = 360
    # Solo lo sabe el simulador: es un reflejo y no una persona. No va en la trama.
    ghost: bool = field(default=False, compare=False, repr=False)


@dataclass(frozen=True)
class Report:
    targets: tuple[Target, ...]


@dataclass(frozen=True)
class Ack:
    command: int
    status: int
    data: bytes


@dataclass(frozen=True)
class Command:
    command: int
    value: bytes


Frame = Report | Ack | Command


@dataclass
class ParseStats:
    reports: int = 0
    acks: int = 0
    commands: int = 0
    bad_frames: int = 0
    skipped_bytes: int = 0


@dataclass
class ParseResult:
    frames: list[Frame] = field(default_factory=list)
    stats: ParseStats = field(default_factory=ParseStats)
    # Bytes del final que pueden ser el comienzo de una trama que no llegó a completarse.
    pending: bytes = b""


def encode_value(value: int) -> int:
    """Codifica x, y o velocidad con la particularidad del signo del LD2450."""
    if not -MAX_MAGNITUDE <= value <= MAX_MAGNITUDE:
        raise ValueError(f"{value} no entra en 15 bits con signo aparte")
    return 0x8000 | value if value >= 0 else -value


def decode_value(raw: int) -> int:
    magnitude = raw & MAX_MAGNITUDE
    return magnitude if raw & 0x8000 else -magnitude


def encode_report(targets: Sequence[Target]) -> bytes:
    """Arma una trama de reporte. Un objetivo en (0, 0) se va a leer como ranura vacía."""
    if len(targets) > MAX_TARGETS:
        raise ValueError(f"el radar informa hasta {MAX_TARGETS} objetivos")
    body = b"".join(
        struct.pack("<HHHH", encode_value(t.x), encode_value(t.y), encode_value(t.speed), t.res)
        for t in targets
    )
    return REPORT_HEADER + body + bytes(8 * (MAX_TARGETS - len(targets))) + REPORT_TAIL


def decode_report(frame: bytes) -> Report:
    if len(frame) != REPORT_LEN or frame[:4] != REPORT_HEADER or frame[-2:] != REPORT_TAIL:
        raise ValueError("no es una trama de reporte")
    targets = []
    for i in range(MAX_TARGETS):
        x, y, speed, res = struct.unpack_from("<HHHH", frame, 4 + 8 * i)
        target = Target(decode_value(x), decode_value(y), decode_value(speed), res)
        if target.x or target.y:
            targets.append(target)
    return Report(tuple(targets))


def encode_command(command: int, value: bytes = b"") -> bytes:
    payload = struct.pack("<H", command) + value
    return CMD_HEADER + struct.pack("<H", len(payload)) + payload + CMD_TAIL


def encode_ack(command: int, status: int = 0, data: bytes = b"") -> bytes:
    return encode_command(command | ACK_BIT, struct.pack("<H", status) + data)


def _could_start_frame(rest: bytes) -> bool:
    return REPORT_HEADER.startswith(rest) or CMD_HEADER.startswith(rest)


def parse_stream(data: bytes) -> ParseResult:
    """Separa un stream de bytes del radar (o hacia el radar) en tramas."""
    result = ParseResult()
    stats = result.stats
    i, n = 0, len(data)
    while i < n:
        if data.startswith(REPORT_HEADER, i):
            end = i + REPORT_LEN
            if end > n:
                break
            if data[end - 2 : end] == REPORT_TAIL:
                result.frames.append(decode_report(data[i:end]))
                stats.reports += 1
                i = end
                continue
        elif data.startswith(CMD_HEADER, i):
            if i + 6 > n:
                break
            (length,) = struct.unpack_from("<H", data, i + 4)
            end = i + 6 + length + 4
            if MIN_PAYLOAD <= length <= MAX_PAYLOAD:
                if end > n:
                    break
                frame = _decode_command_frame(data[i:end])
                if frame is not None:
                    result.frames.append(frame)
                    if isinstance(frame, Ack):
                        stats.acks += 1
                    else:
                        stats.commands += 1
                    i = end
                    continue
        elif n - i < 4 and _could_start_frame(data[i:]):
            break
        else:
            stats.skipped_bytes += 1
            i += 1
            continue
        # Encabezado válido con un largo o un cierre inválidos.
        stats.bad_frames += 1
        i += 1
    result.pending = data[i:]
    return result


def _decode_command_frame(frame: bytes) -> Ack | Command | None:
    if frame[-4:] != CMD_TAIL:
        return None
    (word,) = struct.unpack_from("<H", frame, 6)
    body = frame[8:-4]
    if not word & ACK_BIT:
        return Command(word, body)
    if len(body) < 2:
        return None
    (status,) = struct.unpack_from("<H", body)
    return Ack(word & ~ACK_BIT & 0xFFFF, status, body[2:])
