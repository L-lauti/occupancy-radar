"""Firma la imagen de radar-node y la graba en un nodo por USB.

    python -m tools.firmware keygen                      # una sola vez: crea la clave de firma
    python -m tools.firmware sign --key ~/.occupancy-radar/signing_key.pem
    python -m tools.firmware flash --port COM5           # primera grabación de una placa

El firmware exige imágenes firmadas para actualizarse por OTA, pero sin secure boot por hardware: no se
quema ningún eFuse (docs/decisions/0004-firma-de-imagenes-sin-efuses.md). La app que corre en la placa
acepta solo imágenes firmadas con su misma clave. Por eso la primera imagen que se graba por USB también
tiene que estar firmada: una app sin firma rechaza todas las OTA.

El build sale sin firmar (la clave no está en el repo ni en el CI). Esta herramienta firma con espsecure
(viene con esptool) y verifica la firma antes de mostrar los datos para subir la imagen a la página.
La clave nunca va dentro del repositorio: la herramienta se niega a crearla o a usarla ahí.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from collections.abc import Callable, Sequence
from dataclasses import dataclass
from pathlib import Path

from tools.ci.check_app_size import parse_partitions, smallest_app_slot
from tools.virtual_device.image import CHIPS, read_image

REPO_ROOT = Path(__file__).resolve().parents[2]
FIRMWARE_DIR = REPO_ROOT / "firmware" / "radar-node"
BUILD_DIR = FIRMWARE_DIR / "build"
PARTITIONS_CSV = FIRMWARE_DIR / "partitions.csv"
DEFAULT_KEY = Path.home() / ".occupancy-radar" / "signing_key.pem"
APP_BIN = "radar-node.bin"
SIGNED_SUFFIX = "-signed"
CHIP = "esp32c3"
# Firma de apps de secure boot V2 con RSA-3072: la única que el ESP32-C3 verifica en una OTA sin secure boot.
SCHEME = "rsa3072"
SECTOR = 4096

SIGNATURE_OK_RE = re.compile(r"^Signature block 0 is valid", re.MULTILINE)
DIGEST_RE = re.compile(
    r"^Public key digest for block 0:\s*((?:[0-9a-f]{2}\s*){32})$", re.IGNORECASE | re.MULTILINE
)

Runner = Callable[..., subprocess.CompletedProcess[str]]


class FirmwareError(Exception):
    """Un problema con los archivos o con las herramientas, con un mensaje para mostrar tal cual."""


@dataclass(frozen=True)
class SignedImage:
    path: Path
    project: str
    version: str
    chip: str
    size: int
    sha256: str
    key_digest: str


def _run(run: Runner, args: list[str], what: str) -> subprocess.CompletedProcess[str]:
    try:
        result = run(args, capture_output=True, text=True, check=False)
    except FileNotFoundError:
        raise FirmwareError(f"no se encontró {args[0]} para {what}") from None
    if result.returncode != 0:
        detail = (result.stderr or result.stdout or "").strip().splitlines()
        tail = "\n".join(detail[-10:])
        raise FirmwareError(f"falló {what} (código {result.returncode}):\n{tail}")
    return result


def _espsecure(*args: str) -> list[str]:
    return [sys.executable, "-m", "espsecure", *args]


def inside_repo(path: Path) -> bool:
    return path.expanduser().resolve().is_relative_to(REPO_ROOT)


def _check_key_location(key: Path) -> None:
    if inside_repo(key):
        raise FirmwareError(
            f"{key} está dentro del repositorio: la clave de firma tiene que quedar afuera "
            f"(por ejemplo en {DEFAULT_KEY})"
        )


def chip_name(chip_id: int) -> str:
    for name, value in CHIPS.items():
        if value == chip_id:
            return name
    return f"0x{chip_id:04x}"


def describe_image(data: bytes) -> tuple[str, str, str]:
    """Devuelve (proyecto, versión, chip) de una imagen de app; FirmwareError si no lo es."""
    try:
        project, version = read_image(data)
    except ValueError as exc:
        raise FirmwareError(str(exc)) from None
    return project, version, chip_name(int.from_bytes(data[12:14], "little"))


def signature_digest(run: Runner, image: Path) -> str | None:
    """Huella de la clave que firmó la imagen (hex), o None si no tiene firma."""
    if image.stat().st_size % SECTOR != 0:
        return None  # espsecure solo lee archivos de sectores enteros; uno sin firma puede no serlo.
    output = _run(run, _espsecure("signature-info-v2", str(image)), "leer la firma").stdout
    if not SIGNATURE_OK_RE.search(output):
        return None
    match = DIGEST_RE.search(output)
    return re.sub(r"\s+", "", match.group(1)).lower() if match else ""


def slot_size(partitions_csv: Path) -> int:
    return smallest_app_slot(parse_partitions(partitions_csv.read_text(encoding="utf-8"))).size


# --- keygen -----------------------------------------------------------------


def keygen(run: Runner, out: Path) -> Path:
    out = out.expanduser()
    _check_key_location(out)
    if out.exists():
        raise FirmwareError(
            f"{out} ya existe: no se pisa una clave (los nodos firmados con ella dejarían de aceptar OTA)"
        )
    out.parent.mkdir(parents=True, exist_ok=True)
    _run(
        run,
        _espsecure("generate-signing-key", "--version", "2", "--scheme", SCHEME, str(out)),
        "generar la clave",
    )
    if not out.is_file():
        raise FirmwareError(f"espsecure no dejó la clave en {out}")
    os.chmod(out, 0o600)
    return out


# --- sign -------------------------------------------------------------------


def signed_path(unsigned: Path) -> Path:
    return unsigned.with_name(f"{unsigned.stem}{SIGNED_SUFFIX}{unsigned.suffix}")


def sign(run: Runner, key: Path, unsigned: Path, out: Path, partitions_csv: Path) -> SignedImage:
    key = key.expanduser()
    _check_key_location(key)
    if not key.is_file():
        raise FirmwareError(
            f"no existe la clave {key} (se crea una vez con: python -m tools.firmware keygen)"
        )
    if not unsigned.is_file():
        raise FirmwareError(f"no existe {unsigned}: compilar antes con idf.py -C firmware/radar-node build")
    describe_image(unsigned.read_bytes())
    if signature_digest(run, unsigned) is not None:
        raise FirmwareError(f"{unsigned} ya está firmada: firmar la imagen que sale del build")

    _run(
        run,
        _espsecure("sign-data", "--version", "2", "--keyfile", str(key), "--output", str(out), str(unsigned)),
        "firmar la imagen",
    )
    _run(
        run,
        _espsecure("verify-signature", "--version", "2", "--keyfile", str(key), str(out)),
        "verificar la firma",
    )
    digest = signature_digest(run, out)
    if digest is None:
        raise FirmwareError(f"{out} quedó sin un bloque de firma válido")

    data = out.read_bytes()
    project, version, chip = describe_image(data)
    limit = slot_size(partitions_csv)
    if len(data) > limit:
        raise FirmwareError(f"la imagen firmada ocupa {len(data)} bytes y el slot OTA tiene {limit}")
    return SignedImage(
        path=out,
        project=project,
        version=version,
        chip=chip,
        size=len(data),
        sha256=hashlib.sha256(data).hexdigest(),
        key_digest=digest,
    )


# --- flash ------------------------------------------------------------------


def _dashes(value: str) -> str:
    return value.replace("_", "-")


def flash_args(build_dir: Path, signed: Path, port: str) -> list[str]:
    """Arma el comando de esptool con flasher_args.json, cambiando la app del build por la firmada."""
    try:
        info = json.loads((build_dir / "flasher_args.json").read_text(encoding="utf-8"))
        files: dict[str, str] = info["flash_files"]
        app_offset: str = info["app"]["offset"]
        write_args: list[str] = info.get("write_flash_args", [])
        extra: dict[str, object] = info.get("extra_esptool_args", {})
    except (OSError, ValueError, KeyError, TypeError) as exc:
        raise FirmwareError(f"no se pudo leer {build_dir / 'flasher_args.json'}: {exc}") from None
    if extra.get("chip", CHIP) != CHIP:
        raise FirmwareError(f"el build es para {extra.get('chip')}, no para {CHIP}")
    if app_offset not in files:
        raise FirmwareError("flasher_args.json no tiene la app entre los archivos para grabar")

    args = [sys.executable, "-m", "esptool", "--chip", CHIP, "--port", port]
    for option in ("before", "after"):
        if isinstance(extra.get(option), str):
            args += [f"--{option}", _dashes(str(extra[option]))]
    args.append("write-flash")
    args += [_dashes(a) if a.startswith("--") else a for a in write_args]
    for offset in sorted(files, key=lambda o: int(o, 16)):
        path = signed if offset == app_offset else build_dir / files[offset]
        if not path.is_file():
            raise FirmwareError(f"falta {path}: compilar antes con idf.py -C firmware/radar-node build")
        args += [offset, str(path)]
    return args


def flash(run: Runner, port: str, signed: Path, build_dir: Path, key: Path | None) -> str:
    if not signed.is_file():
        raise FirmwareError(f"no existe {signed}: firmar antes con python -m tools.firmware sign")
    describe_image(signed.read_bytes())
    digest = signature_digest(run, signed)
    if digest is None:
        raise FirmwareError(
            f"{signed} no está firmada: con una app sin firma el nodo rechazaría todas las OTA"
        )
    if key is not None:
        _run(
            run,
            _espsecure("verify-signature", "--version", "2", "--keyfile", str(key.expanduser()), str(signed)),
            "verificar la firma con la clave",
        )
    _run(run, flash_args(build_dir, signed, port), "grabar la placa")
    return digest


# --- CLI --------------------------------------------------------------------


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="python -m tools.firmware",
        description="Firma la imagen de radar-node y la graba en un nodo por USB.",
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_key = sub.add_parser("keygen", help="crear la clave de firma (RSA-3072), una sola vez")
    p_key.add_argument(
        "--out", type=Path, default=DEFAULT_KEY, help=f"dónde guardarla (por defecto {DEFAULT_KEY})"
    )

    p_sign = sub.add_parser("sign", help="firmar la imagen del build y mostrar los datos para subirla")
    p_sign.add_argument(
        "--key", type=Path, default=DEFAULT_KEY, help=f"clave de firma (por defecto {DEFAULT_KEY})"
    )
    p_sign.add_argument(
        "--bin", type=Path, default=BUILD_DIR / APP_BIN, help="imagen sin firmar (la del build)"
    )
    p_sign.add_argument("--out", type=Path, help=f"imagen firmada (por defecto, al lado con {SIGNED_SUFFIX})")
    p_sign.add_argument("--partitions", type=Path, default=PARTITIONS_CSV, help=argparse.SUPPRESS)

    p_flash = sub.add_parser(
        "flash", help="grabar por USB el bootloader, la tabla de particiones y la app firmada"
    )
    p_flash.add_argument("--port", required=True, help="puerto serie del nodo (COM5, /dev/ttyACM0)")
    p_flash.add_argument(
        "--signed", type=Path, default=signed_path(BUILD_DIR / APP_BIN), help="imagen firmada para grabar"
    )
    p_flash.add_argument("--key", type=Path, help="verificar además que esté firmada con esta clave")
    p_flash.add_argument("--build-dir", type=Path, default=BUILD_DIR, help=argparse.SUPPRESS)
    return parser


def main(argv: Sequence[str] | None = None, *, run: Runner = subprocess.run) -> int:
    args = build_parser().parse_args(argv)
    try:
        if args.command == "keygen":
            out = keygen(run, args.out)
            print(f"listo: clave de firma en {out}")
            print(
                "aviso: guardá una copia en un lugar seguro y fuera del repositorio. Sin esta clave los nodos"
            )
            print(
                "no aceptan más OTA: habría que volver a grabarlos por USB con una imagen firmada con otra."
            )
        elif args.command == "sign":
            image = sign(run, args.key, args.bin, args.out or signed_path(args.bin), args.partitions)
            print(f"listo: {image.path}")
            print(f"  proyecto  {image.project}")
            print(f"  versión   {image.version}")
            print(f"  chip      {image.chip}")
            print(f"  tamaño    {image.size} bytes")
            print(f"  sha256    {image.sha256}")
            print(f"  clave     {image.key_digest}")
            if image.version.endswith("-dirty"):
                print(
                    "aviso: la versión termina en -dirty: se compiló con cambios sin commitear",
                    file=sys.stderr,
                )
            print(
                "para actualizar los nodos: subir esta imagen en la página (Firmware) y elegir los destinos"
            )
        else:
            digest = flash(run, args.port, args.signed, args.build_dir, args.key)
            print(f"listo: {args.signed} grabada en {args.port} (clave {digest[:16]}…)")
            print("de acá en adelante el nodo solo acepta por OTA imágenes firmadas con esa clave")
    except FirmwareError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0
