"""Apertura de puertos serie para las herramientas del LD2450 (simulador y captura)."""

from __future__ import annotations

from typing import Any

# Velocidad de fábrica del LD2450 (docs/design.md).
DEFAULT_BAUD = 256000


def open_serial(port: str, baud: int = DEFAULT_BAUD, timeout: float = 0.05) -> Any:
    """Abre un puerto ("COM5", "/dev/ttyUSB0") o una URL de pyserial, como "loop://" para pruebas."""
    # pyserial se importa acá porque solo hace falta con un puerto real.
    try:
        import serial
    except ImportError as exc:
        raise SystemExit("Falta pyserial: pip install -r tools/requirements-serial.txt") from exc
    return serial.serial_for_url(port, baudrate=baud, timeout=timeout)
