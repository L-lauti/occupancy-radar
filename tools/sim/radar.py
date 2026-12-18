"""Respuestas del radar simulado a los comandos del nodo.

Responde lo que se sabe del protocolo (docs/design.md). Donde el radar real puede comportarse distinto,
el simulador elige lo más estricto: rechaza con estado 1 cualquier comando fuera del modo configuración,
así el firmware tiene que habilitarla antes. Falta confirmar con el radar real qué hace en ese caso.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field

from tools.sim import frames as f

# Versión de firmware del simulador: "1.02.22041411" con el formato de ld2450_ack_firmware_version().
FIRMWARE = struct.pack("<HHI", 0x0000, 0x0102, 0x22041411)
PROTOCOL_VERSION = 1
BUFFER_SIZE = 0x40
STATUS_OK = 0
STATUS_FAIL = 1
TRACKING_SINGLE = 1
TRACKING_MULTI = 2
ZONES_LEN = 26


@dataclass
class RadarState:
    config_mode: bool = False
    tracking: int = TRACKING_MULTI
    bluetooth: bool = True
    baud_index: int = 7  # 256000
    zones: bytes = bytes(ZONES_LEN)
    restarts: int = 0
    log: list[str] = field(default_factory=list)

    def respond(self, cmd: f.Command) -> bytes:
        """Devuelve el ACK para un comando y actualiza el estado."""
        word, value = cmd.command, cmd.value
        if word == f.CMD_ENABLE_CONFIG:
            self.config_mode = True
            self.log.append("modo configuración habilitado")
            return f.encode_ack(word, STATUS_OK, struct.pack("<HH", PROTOCOL_VERSION, BUFFER_SIZE))
        if not self.config_mode:
            self.log.append(f"comando 0x{word:04X} fuera del modo configuración")
            return f.encode_ack(word, STATUS_FAIL)

        data = b""
        if word == f.CMD_END_CONFIG:
            self.config_mode = False
        elif word == f.CMD_SINGLE_TARGET:
            self.tracking = TRACKING_SINGLE
        elif word == f.CMD_MULTI_TARGET:
            self.tracking = TRACKING_MULTI
        elif word == f.CMD_QUERY_TRACKING:
            data = struct.pack("<H", self.tracking)
        elif word == f.CMD_READ_FIRMWARE:
            data = FIRMWARE
        elif word == f.CMD_SET_BAUD and len(value) == 2:
            self.baud_index = struct.unpack("<H", value)[0]
        elif word == f.CMD_BLUETOOTH and len(value) == 2:
            self.bluetooth = struct.unpack("<H", value)[0] == 1
        elif word == f.CMD_QUERY_ZONES:
            data = self.zones
        elif word == f.CMD_SET_ZONES and len(value) == ZONES_LEN:
            self.zones = value
        elif word == f.CMD_RESTART:
            self.restarts += 1
            self.config_mode = False
        # Restablecer de fábrica y pedir la MAC se aceptan sin datos: el ACK de la MAC no coincide
        # entre las fuentes (ni dentro del PDF V1.03) y falta confirmarlo con el radar real.
        elif word not in (f.CMD_FACTORY_RESET, f.CMD_GET_MAC):
            self.log.append(f"comando 0x{word:04X} desconocido o con valor inválido")
            return f.encode_ack(word, STATUS_FAIL)
        self.log.append(f"comando 0x{word:04X} aceptado")
        return f.encode_ack(word, STATUS_OK, data)
