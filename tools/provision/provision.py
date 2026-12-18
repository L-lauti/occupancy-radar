"""Graba en un nodo las credenciales de su alta y los datos del Wi-Fi.

    python -m tools.provision occ-a1b2c3.zip --ssid MiRed --port COM5
    python -m tools.provision occ-a1b2c3.zip --ssid MiRed            # solo genera el .bin
    python -m tools.provision occ-d4e5f6.zip --ssid MiRed --port COM3 --chip esp32   # placa de pruebas

Lee el .zip que descarga la página al dar de alta el dispositivo, arma la partición NVS `certs` con
esp-idf-nvs-partition-gen y la graba con esptool en su offset (sale de partitions.csv). Antes de grabar
lee la MAC del nodo y verifica que el id del alta sea el de esa placa.

La contraseña del Wi-Fi se pide por teclado o se toma de la variable OCC_WIFI_PASS; nunca va en la línea
de comandos. El .bin generado tiene la clave privada del dispositivo y la contraseña del Wi-Fi: si se
graba directo se borra al terminar, y si se pide guardarlo va a tools/provision/out/ (en el .gitignore).
"""

from __future__ import annotations

import argparse
import csv
import getpass
import json
import os
import re
import secrets
import shutil
import subprocess
import sys
import tempfile
import zipfile
from collections.abc import Callable, Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path

from tools.ci.check_app_size import parse_partitions

REPO_ROOT = Path(__file__).resolve().parents[2]
PARTITIONS_CSV = REPO_ROOT / "firmware" / "radar-node" / "partitions.csv"
OUT_DIR = Path(__file__).resolve().parent / "out"

PARTITION_NAME = "certs"
NAMESPACE = "occ"
# El nodo es un ESP32-C3; el ESP32 clásico es la placa de pruebas (sdkconfig.esp32-pruebas del firmware).
CHIPS = ("esp32c3", "esp32")
EXPECTED_TYPE = "radar-node"
PASSWORD_ENV = "OCC_WIFI_PASS"

# Igual que el servidor (occ_server.pki.DEVICE_ID_RE).
DEVICE_ID_RE = re.compile(r"^[a-z0-9][a-z0-9-]{2,31}$")
MAC_RE = re.compile(r"^MAC:\s*((?:[0-9a-f]{2}:){5}[0-9a-f]{2})\s*$", re.IGNORECASE | re.MULTILINE)
# Tamaños máximos en bytes, sin el NUL: los campos de devcfg_creds_t en el firmware.
MAX_NAME = 64
MAX_TYPE = 32
MAX_HOST = 64
MAX_SSID = 32
# Un string de NVS tiene como máximo 4000 bytes con el NUL.
MAX_PEM = 3999
# Ningún archivo del .zip debería pasar de esto: evita leer un .zip armado para llenar la memoria.
MAX_MEMBER = 16 * 1024

Runner = Callable[..., subprocess.CompletedProcess[str]]


class ProvisionError(Exception):
    """Un problema con los datos o con las herramientas, con un mensaje para mostrar tal cual."""


@dataclass(frozen=True)
class Bundle:
    device_id: str
    name: str
    type: str
    broker_host: str
    broker_port: int
    ca_pem: str
    cert_pem: str
    key_pem: str


def _utf8_len(text: str) -> int:
    return len(text.encode("utf-8"))


def _read_member(z: zipfile.ZipFile, name: str) -> str:
    try:
        info = z.getinfo(name)
    except KeyError:
        raise ProvisionError(
            f"al .zip le falta {name}: ¿es el que descargó la página al dar de alta?"
        ) from None
    if info.file_size > MAX_MEMBER:
        raise ProvisionError(f"{name} es demasiado grande ({info.file_size} bytes)")
    try:
        return z.read(info).decode("utf-8")
    except UnicodeDecodeError:
        raise ProvisionError(f"{name} no es texto UTF-8") from None


def _check_pem(name: str, text: str, kinds: Sequence[str]) -> str:
    if not any(f"-----BEGIN {kind}-----" in text and f"-----END {kind}-----" in text for kind in kinds):
        raise ProvisionError(f"{name} no es un PEM de tipo {' o '.join(kinds)}")
    if _utf8_len(text) > MAX_PEM:
        raise ProvisionError(f"{name} no entra en la NVS ({_utf8_len(text)} bytes, máximo {MAX_PEM})")
    return text


def load_bundle(path: Path) -> Bundle:
    """Lee y valida el .zip del alta."""
    try:
        z = zipfile.ZipFile(path)
    except (OSError, zipfile.BadZipFile) as exc:
        raise ProvisionError(f"no se pudo abrir {path}: {exc}") from None
    with z:
        try:
            info = json.loads(_read_member(z, "device.json"))
        except json.JSONDecodeError as exc:
            raise ProvisionError(f"device.json no es JSON válido: {exc}") from None
        if not isinstance(info, dict):
            raise ProvisionError("device.json no es un objeto")
        ca = _check_pem("ca.crt", _read_member(z, "ca.crt"), ["CERTIFICATE"])
        crt = _check_pem("device.crt", _read_member(z, "device.crt"), ["CERTIFICATE"])
        key = _check_pem("device.key", _read_member(z, "device.key"), ["PRIVATE KEY", "EC PRIVATE KEY"])

    def text(field: str, max_len: int, *, required: bool = True) -> str:
        value = info.get(field, "")
        if not isinstance(value, str):
            raise ProvisionError(f"device.json: {field} tiene que ser texto")
        if required and not value:
            raise ProvisionError(f"device.json: falta {field}")
        if _utf8_len(value) > max_len:
            raise ProvisionError(f"device.json: {field} es demasiado largo (máximo {max_len} bytes)")
        return value

    device_id = text("device_id", 32)
    if not DEVICE_ID_RE.match(device_id):
        raise ProvisionError(f"device.json: id de dispositivo inválido: {device_id!r}")
    port = info.get("broker_port")
    if not isinstance(port, int) or isinstance(port, bool) or not 1 <= port <= 65535:
        raise ProvisionError(f"device.json: broker_port inválido: {port!r}")
    return Bundle(
        device_id=device_id,
        name=text("name", MAX_NAME, required=False),
        type=text("type", MAX_TYPE, required=False),
        broker_host=text("broker_host", MAX_HOST),
        broker_port=port,
        ca_pem=ca,
        cert_pem=crt,
        key_pem=key,
    )


def validate_wifi(ssid: str, password: str) -> None:
    """Las mismas reglas que net_start() en el firmware."""
    if not 1 <= _utf8_len(ssid) <= MAX_SSID:
        raise ProvisionError(f"el SSID tiene que tener entre 1 y {MAX_SSID} bytes")
    length = _utf8_len(password)
    if length != 0 and not 8 <= length <= 64:
        raise ProvisionError("la contraseña del Wi-Fi tiene que tener entre 8 y 64 caracteres (o ninguno)")


def device_id_from_mac(mac: str) -> str:
    """Como device_id_from_mac() del firmware: "occ-" y los últimos tres bytes de la MAC."""
    parts = mac.lower().split(":")
    if len(parts) != 6 or not all(re.fullmatch(r"[0-9a-f]{2}", p) for p in parts):
        raise ValueError(f"MAC inválida: {mac!r}")
    return "occ-" + "".join(parts[3:])


def certs_partition(partitions_text: str) -> tuple[int, int]:
    """Offset y tamaño de la partición certs."""
    for partition in parse_partitions(partitions_text):
        if partition.name == PARTITION_NAME:
            if partition.offset is None:
                raise ProvisionError(f"la partición {PARTITION_NAME} no tiene offset fijo en partitions.csv")
            return partition.offset, partition.size
    raise ProvisionError(f"partitions.csv no tiene la partición {PARTITION_NAME}")


def write_csv(bundle: Bundle, ssid: str, password: str, prov_id: str, workdir: Path) -> Path:
    """Arma el CSV del generador de NVS.

    Cada texto va en un archivo aparte (tipo `file`): así no hay que escapar comas, comillas ni saltos de
    línea, y la contraseña no queda en el CSV.
    """
    strings = {
        "device_id": bundle.device_id,
        "name": bundle.name,
        "type": bundle.type,
        "broker_host": bundle.broker_host,
        "wifi_ssid": ssid,
        "wifi_pass": password,
        "prov_id": prov_id,
        "ca": bundle.ca_pem,
        "crt": bundle.cert_pem,
        "key": bundle.key_pem,
    }
    rows: list[list[str]] = [["key", "type", "encoding", "value"], [NAMESPACE, "namespace", "", ""]]
    for key, value in strings.items():
        if not value:
            continue  # el firmware toma lo que falta como vacío
        value_path = workdir / f"{key}.txt"
        value_path.write_bytes(value.encode("utf-8"))
        rows.append([key, "file", "string", str(value_path)])
    rows.append(["broker_port", "data", "u16", str(bundle.broker_port)])

    csv_path = workdir / "certs.csv"
    with csv_path.open("w", newline="", encoding="utf-8") as f:
        csv.writer(f).writerows(rows)
    return csv_path


def _run(run: Runner, args: list[str], what: str) -> subprocess.CompletedProcess[str]:
    try:
        result = run(args, capture_output=True, text=True, check=False)
    except FileNotFoundError:
        raise ProvisionError(f"no se encontró {args[0]} para {what}") from None
    if result.returncode != 0:
        detail = (result.stderr or result.stdout or "").strip().splitlines()
        tail = "\n".join(detail[-10:])
        raise ProvisionError(f"falló {what} (código {result.returncode}):\n{tail}")
    return result


def generate_bin(run: Runner, csv_path: Path, out_path: Path, size: int) -> None:
    args = [
        sys.executable,
        "-m",
        "esp_idf_nvs_partition_gen",
        "generate",
        str(csv_path),
        out_path.name,
        hex(size),
        "--version",
        "2",
        "--outdir",
        str(out_path.parent),
    ]
    _run(run, args, "esp-idf-nvs-partition-gen")
    if not out_path.is_file() or out_path.stat().st_size != size:
        raise ProvisionError(f"el generador de NVS no dejó {out_path} con {size} bytes")


def read_mac(run: Runner, port: str, chip: str = CHIPS[0]) -> str:
    result = _run(
        run, [sys.executable, "-m", "esptool", "--chip", chip, "--port", port, "read-mac"], "leer la MAC"
    )
    match = MAC_RE.search(result.stdout)
    if match is None:
        raise ProvisionError("esptool no informó la MAC del nodo")
    return match.group(1).lower()


def flash(run: Runner, port: str, offset: int, bin_path: Path, chip: str = CHIPS[0]) -> None:
    args = [
        sys.executable,
        "-m",
        "esptool",
        "--chip",
        chip,
        "--port",
        port,
        "write-flash",
        hex(offset),
        str(bin_path),
    ]
    _run(run, args, "grabar la partición")


def build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="python -m tools.provision",
        description="Graba en un nodo las credenciales de su alta y los datos del Wi-Fi.",
    )
    parser.add_argument("bundle", type=Path, help=".zip que descargó la página al dar de alta el dispositivo")
    parser.add_argument("--ssid", required=True, help="red Wi-Fi a la que se conecta el nodo")
    parser.add_argument(
        "--port", help="puerto serie del nodo (COM5, /dev/ttyACM0); sin él solo se genera el .bin"
    )
    parser.add_argument(
        "--chip",
        choices=CHIPS,
        default=CHIPS[0],
        help="chip de la placa (por defecto esp32c3; esp32 es la placa de pruebas)",
    )
    parser.add_argument(
        "--force", action="store_true", help="grabar aunque el id del alta no coincida con la MAC del nodo"
    )
    parser.add_argument(
        "--keep", action="store_true", help="guardar el .bin en tools/provision/out/ después de grabar"
    )
    parser.add_argument("--partitions", type=Path, default=PARTITIONS_CSV, help=argparse.SUPPRESS)
    parser.add_argument("--out-dir", type=Path, default=OUT_DIR, help=argparse.SUPPRESS)
    return parser


def main(
    argv: Sequence[str] | None = None,
    *,
    run: Runner = subprocess.run,
    ask_password: Callable[[str], str] = getpass.getpass,
    environ: Mapping[str, str] = os.environ,
) -> int:
    args = build_parser().parse_args(argv)
    try:
        bundle = load_bundle(args.bundle)
        offset, size = certs_partition(args.partitions.read_text(encoding="utf-8"))
        password = environ.get(PASSWORD_ENV)
        if password is None:
            password = ask_password(f"Contraseña del Wi-Fi «{args.ssid}» (vacía si es una red abierta): ")
        validate_wifi(args.ssid, password)
        if not password:
            print("aviso: red abierta, el nodo se conecta sin contraseña", file=sys.stderr)
        if bundle.type and bundle.type != EXPECTED_TYPE:
            print(
                f"aviso: el alta es de tipo {bundle.type!r} y este firmware es {EXPECTED_TYPE!r}",
                file=sys.stderr,
            )

        if args.port:
            mac = read_mac(run, args.port, args.chip)
            board_id = device_id_from_mac(mac)
            if board_id != bundle.device_id:
                if not args.force:
                    raise ProvisionError(
                        f"el .zip es de {bundle.device_id} pero la placa en {args.port} es {board_id} "
                        f"(MAC {mac}). "
                        "Usá el .zip de esta placa, o --force si el alta se hizo a propósito con otro id."
                    )
                print(f"aviso: se graba {bundle.device_id} en la placa {board_id} (--force)", file=sys.stderr)

        prov_id = secrets.token_hex(8)
        with tempfile.TemporaryDirectory(prefix="occ-provision-") as tmp:
            workdir = Path(tmp)
            csv_path = write_csv(bundle, args.ssid, password, prov_id, workdir)
            bin_path = workdir / f"{bundle.device_id}-certs.bin"
            generate_bin(run, csv_path, bin_path, size)

            kept: Path | None = None
            if args.keep or not args.port:
                args.out_dir.mkdir(parents=True, exist_ok=True)
                kept = args.out_dir / bin_path.name
                shutil.copyfile(bin_path, kept)
            if args.port:
                flash(run, args.port, offset, bin_path, args.chip)
                print(f"listo: {bundle.device_id} aprovisionado en {args.port} (prov_id {prov_id})")
                print("al arrancar, el nodo se conecta al Wi-Fi y al broker, y apaga el Bluetooth del radar")
            if kept is not None:
                print(f"partición generada: {kept}")
                if not args.port:
                    print(
                        f"para grabarla: python -m esptool --chip {args.chip} --port PUERTO write-flash "
                        f"{hex(offset)} {kept}"
                    )
                print(
                    "aviso: el .bin tiene la clave privada y la contraseña del Wi-Fi; "
                    "borralo cuando no haga falta"
                )
    except ProvisionError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    except OSError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0
