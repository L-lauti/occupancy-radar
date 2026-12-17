"""PKI local: la CA, los certificados del servidor y los de cada dispositivo.

Todas las claves son EC P-256, que el ESP32-C3 maneja con mbedTLS. Dentro del contenedor:

    python -m occ_server.pki init

crea lo que falte y vuelve a emitir los certificados del servidor si cambiaron sus nombres o están por vencer.
"""

from __future__ import annotations

import argparse
import datetime as dt
import io
import ipaddress
import json
import logging
import os
import re
import secrets
import zipfile
from collections.abc import Iterable
from pathlib import Path

from cryptography import x509
from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

from . import config

log = logging.getLogger(__name__)

UID_APP = 1000  # usuario de los contenedores del backend
UID_MOSQUITTO = 1883  # usuario de la imagen eclipse-mosquitto
# Nombres con los que los contenedores se conectan entre sí dentro de la red de Docker.
INTERNAL_NAMES = ("mosquitto", "api", "localhost", "127.0.0.1")

CA_DAYS = 3650
SERVER_DAYS = 825
CLIENT_DAYS = 1825
RENEW_BEFORE = dt.timedelta(days=30)

DEVICE_ID_RE = re.compile(r"^[a-z0-9][a-z0-9-]{2,31}$")
RESERVED_IDS = frozenset({"backend", "broker", "web", "api", "admin", "mosquitto", "ingest", "redis"})

Key = ec.EllipticCurvePrivateKey


def valid_device_id(device_id: str) -> bool:
    return bool(DEVICE_ID_RE.match(device_id)) and device_id not in RESERVED_IDS


def _now() -> dt.datetime:
    return dt.datetime.now(dt.UTC)


def new_key() -> Key:
    return ec.generate_private_key(ec.SECP256R1())


def key_pem(key: Key) -> bytes:
    return key.private_bytes(
        serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()
    )


def cert_pem(cert: x509.Certificate) -> bytes:
    return cert.public_bytes(serialization.Encoding.PEM)


def _key_usage(*, ca: bool) -> x509.KeyUsage:
    return x509.KeyUsage(
        digital_signature=not ca,
        content_commitment=False,
        key_encipherment=False,
        data_encipherment=False,
        key_agreement=False,
        key_cert_sign=ca,
        crl_sign=ca,
        encipher_only=False,
        decipher_only=False,
    )


def create_ca(common_name: str = "occupancy-radar CA") -> tuple[Key, x509.Certificate]:
    key = new_key()
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, common_name)])
    now = _now()
    cert = (
        x509.CertificateBuilder()
        .subject_name(name)
        .issuer_name(name)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - dt.timedelta(minutes=5))
        .not_valid_after(now + dt.timedelta(days=CA_DAYS))
        .add_extension(x509.BasicConstraints(ca=True, path_length=0), critical=True)
        .add_extension(_key_usage(ca=True), critical=True)
        .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), critical=False)
        .sign(key, hashes.SHA256())
    )
    return key, cert


def _san(hosts: Iterable[str]) -> x509.SubjectAlternativeName:
    entries: list[x509.GeneralName] = []
    for host in hosts:
        try:
            entries.append(x509.IPAddress(ipaddress.ip_address(host)))
        except ValueError:
            entries.append(x509.DNSName(host))
    return x509.SubjectAlternativeName(entries)


def san_names(cert: x509.Certificate) -> set[str]:
    try:
        san = cert.extensions.get_extension_for_class(x509.SubjectAlternativeName).value
    except x509.ExtensionNotFound:
        return set()
    return {str(v) for v in san.get_values_for_type(x509.DNSName)} | {
        str(v) for v in san.get_values_for_type(x509.IPAddress)
    }


def issue(
    ca_key: Key,
    ca_cert: x509.Certificate,
    common_name: str,
    *,
    days: int,
    server_hosts: Iterable[str] | None = None,
) -> tuple[Key, x509.Certificate]:
    """Emite un certificado de servidor (si se pasan nombres) o de cliente, firmado por la CA."""
    hosts = list(server_hosts or [])
    key = new_key()
    now = _now()
    usage = ExtendedKeyUsageOID.SERVER_AUTH if hosts else ExtendedKeyUsageOID.CLIENT_AUTH
    builder = (
        x509.CertificateBuilder()
        .subject_name(x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, common_name)]))
        .issuer_name(ca_cert.subject)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - dt.timedelta(minutes=5))
        .not_valid_after(now + dt.timedelta(days=days))
        .add_extension(x509.BasicConstraints(ca=False, path_length=None), critical=True)
        .add_extension(_key_usage(ca=False), critical=True)
        .add_extension(x509.ExtendedKeyUsage([usage]), critical=False)
        .add_extension(x509.SubjectKeyIdentifier.from_public_key(key.public_key()), critical=False)
        .add_extension(
            x509.AuthorityKeyIdentifier.from_issuer_public_key(ca_key.public_key()), critical=False
        )
    )
    if hosts:
        builder = builder.add_extension(_san(hosts), critical=False)
    return key, builder.sign(ca_key, hashes.SHA256())


def load_ca(pki_dir: Path) -> tuple[Key, x509.Certificate]:
    key = serialization.load_pem_private_key((pki_dir / "ca.key").read_bytes(), password=None)
    if not isinstance(key, ec.EllipticCurvePrivateKey):
        raise ValueError("La clave de la CA no es EC.")
    cert = x509.load_pem_x509_certificate((pki_dir / "ca.crt").read_bytes())
    return key, cert


def _write(path: Path, data: bytes, *, uid: int, private: bool) -> None:
    mode = 0o600 if private else 0o644
    fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, mode)
    with os.fdopen(fd, "wb") as f:
        f.write(data)
    os.chmod(path, mode)
    if hasattr(os, "geteuid") and os.geteuid() == 0:
        os.chown(path, uid, uid)


def _still_valid(cert_path: Path, ca_cert: x509.Certificate, names: set[str] | None) -> bool:
    if not cert_path.exists() or not cert_path.with_suffix(".key").exists():
        return False
    cert = x509.load_pem_x509_certificate(cert_path.read_bytes())
    try:
        cert.verify_directly_issued_by(ca_cert)
    except (ValueError, TypeError, InvalidSignature):
        return False
    if cert.not_valid_after_utc - _now() < RENEW_BEFORE:
        return False
    return names is None or san_names(cert) == names


def server_names(hosts: Iterable[str]) -> list[str]:
    names: list[str] = []
    for host in [*hosts, *INTERNAL_NAMES]:
        if host not in names:
            names.append(host)
    return names


def init(pki_dir: Path, hosts: Iterable[str]) -> list[str]:
    """Crea lo que falte en `pki_dir` y devuelve los archivos que generó."""
    pki_dir.mkdir(parents=True, exist_ok=True)
    created: list[str] = []
    if (pki_dir / "ca.key").exists() and (pki_dir / "ca.crt").exists():
        ca_key, ca_cert = load_ca(pki_dir)
    else:
        ca_key, ca_cert = create_ca()
        _write(pki_dir / "ca.key", key_pem(ca_key), uid=UID_APP, private=True)
        _write(pki_dir / "ca.crt", cert_pem(ca_cert), uid=UID_APP, private=False)
        created += ["ca.key", "ca.crt"]

    names = server_names(hosts)
    # broker: certificado de mosquitto. web: el de la página y la descarga de firmware.
    # ingest y api: certificados de cliente de cada servicio del backend. Van separados porque el broker
    # usa el CN como client id, y dos conexiones con el mismo id se echan una a la otra.
    for stem, uid, hosts_for_cert in (
        ("broker", UID_MOSQUITTO, names),
        ("web", UID_APP, names),
        ("ingest", UID_APP, None),
        ("api", UID_APP, None),
    ):
        crt = pki_dir / f"{stem}.crt"
        if _still_valid(crt, ca_cert, set(hosts_for_cert) if hosts_for_cert else None):
            continue
        days = SERVER_DAYS if hosts_for_cert else CLIENT_DAYS
        key, cert = issue(ca_key, ca_cert, stem, days=days, server_hosts=hosts_for_cert)
        _write(crt.with_suffix(".key"), key_pem(key), uid=uid, private=True)
        _write(crt, cert_pem(cert), uid=uid, private=False)
        created += [f"{stem}.key", f"{stem}.crt"]

    session = pki_dir / "session.key"
    if not session.exists():
        _write(session, secrets.token_hex(32).encode(), uid=UID_APP, private=True)
        created.append("session.key")
    return created


def device_bundle(
    ca_key: Key,
    ca_cert: x509.Certificate,
    device_id: str,
    *,
    name: str,
    device_type: str,
    broker_host: str,
    broker_port: int,
) -> tuple[bytes, x509.Certificate]:
    """Emite el certificado de un dispositivo y arma el .zip que se graba en él.

    La clave privada solo viaja en este .zip: el servidor no la guarda.
    """
    if not valid_device_id(device_id):
        raise ValueError(f"ID de dispositivo inválido: {device_id!r}")
    key, cert = issue(ca_key, ca_cert, device_id, days=CLIENT_DAYS)
    info = {
        "device_id": device_id,
        "name": name,
        "type": device_type,
        "broker_host": broker_host,
        "broker_port": broker_port,
        "topic_root": f"occ/v1/{device_id}",
    }
    readme = (
        f"Credenciales del dispositivo {device_id} ({name}).\n\n"
        "device.key es la clave privada: no se puede volver a descargar. Guardá este archivo en un lugar\n"
        "seguro o borralo después de grabarlo en el dispositivo. Nunca lo subas al repositorio.\n"
    )
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as z:
        z.writestr("device.json", json.dumps(info, indent=2, ensure_ascii=False) + "\n")
        z.writestr("ca.crt", cert_pem(ca_cert))
        z.writestr("device.crt", cert_pem(cert))
        z.writestr("device.key", key_pem(key))
        z.writestr("README.txt", readme)
    return buf.getvalue(), cert


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description="PKI del servidor de occupancy-radar.")
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("init", help="Crea la CA y los certificados del servidor que falten.")
    parser.parse_args(argv)
    logging.basicConfig(level=logging.INFO, format="%(message)s")
    settings = config.load()
    created = init(settings.pki_dir, settings.server_hosts)
    names = ", ".join(server_names(settings.server_hosts))
    if created:
        log.info("PKI: se generaron %s (nombres del servidor: %s)", ", ".join(created), names)
    else:
        log.info("PKI: todo al día (nombres del servidor: %s)", names)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
