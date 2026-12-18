"""Usuarios de la página: contraseñas con scrypt y el código para crear el primer usuario."""

from __future__ import annotations

import hashlib
import hmac
import re
import secrets

_N, _R, _P = 2**14, 8, 1
MIN_PASSWORD = 10
USERNAME_RE = re.compile(r"^[A-Za-z0-9._-]{3,32}$")
_CODE_ALPHABET = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789"  # sin 0/O ni 1/I para que se lea sin dudas


def hash_password(password: str) -> str:
    salt = secrets.token_bytes(16)
    digest = hashlib.scrypt(password.encode(), salt=salt, n=_N, r=_R, p=_P, dklen=32)
    return f"scrypt${_N}${_R}${_P}${salt.hex()}${digest.hex()}"


def verify_password(password: str, stored: str) -> bool:
    try:
        algo, n, r, p, salt_hex, digest_hex = stored.split("$")
        expected = bytes.fromhex(digest_hex)
        salt = bytes.fromhex(salt_hex)
        n_, r_, p_ = int(n), int(r), int(p)
    except ValueError:
        return False
    if algo != "scrypt":
        return False
    digest = hashlib.scrypt(password.encode(), salt=salt, n=n_, r=r_, p=p_, dklen=len(expected))
    return hmac.compare_digest(digest, expected)


# Hash de referencia para comparar cuando el usuario no existe: así la respuesta tarda lo mismo
# y no deja adivinar qué usuarios existen.
DUMMY_HASH = hash_password(secrets.token_hex(8))


def new_setup_code() -> str:
    raw = "".join(secrets.choice(_CODE_ALPHABET) for _ in range(8))
    return f"{raw[:4]}-{raw[4:]}"


def hash_code(code: str) -> str:
    normalized = re.sub(r"[\s-]", "", code).upper()
    return hashlib.sha256(normalized.encode()).hexdigest()


def code_matches(code: str, stored_hash: str | None) -> bool:
    return stored_hash is not None and hmac.compare_digest(hash_code(code), stored_hash)
