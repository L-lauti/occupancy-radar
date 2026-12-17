"""Línea de comandos para administrar el servidor desde la Pi.

docker compose exec -T api python -m occ_server.cli add-device --name "Banco de pruebas" --out - > banco.zip
docker compose exec api python -m occ_server.cli devices
docker compose exec api python -m occ_server.cli remove-device occ-a1b2c3
docker compose exec -it api python -m occ_server.cli set-password lauti
"""

from __future__ import annotations

import argparse
import asyncio
import getpass
import sys

import redis.asyncio as aioredis

from . import auth, config, fleet, mqtt, store


async def _add_device(args: argparse.Namespace, settings: config.Settings, r: store.Redis) -> int:
    try:
        device_id, bundle = await fleet.enroll(
            r, settings, name=args.name, device_type=args.type, device_id=args.id
        )
    except fleet.EnrollError as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    if args.out == "-":
        sys.stdout.buffer.write(bundle)
        sys.stdout.buffer.flush()
    else:
        with open(args.out or f"{device_id}.zip", "xb") as f:
            f.write(bundle)
    print(f"Alta de {device_id}. El .zip tiene su clave privada: guardalo bien.", file=sys.stderr)
    return 0


async def _devices(args: argparse.Namespace, settings: config.Settings, r: store.Redis) -> int:
    for dev in await store.list_devices(r):
        print(f"{dev['id']:<14} {dev.get('state', ''):<8} {dev.get('fw') or '-':<16} {dev.get('name', '')}")
    return 0


async def _remove_device(args: argparse.Namespace, settings: config.Settings, r: store.Redis) -> int:
    if not await store.is_registered(r, args.id):
        print(f"error: no existe {args.id}", file=sys.stderr)
        return 1
    await fleet.remove(r, mqtt.Publisher(settings), args.id)
    print(f"Baja de {args.id}.", file=sys.stderr)
    return 0


async def _set_password(args: argparse.Namespace, settings: config.Settings, r: store.Redis) -> int:
    if not auth.USERNAME_RE.match(args.user):
        print("error: usuario inválido", file=sys.stderr)
        return 1
    password = getpass.getpass("Contraseña nueva: ")
    if len(password) < auth.MIN_PASSWORD:
        print(f"error: tiene que tener al menos {auth.MIN_PASSWORD} caracteres", file=sys.stderr)
        return 1
    if getpass.getpass("Repetila: ") != password:
        print("error: no coinciden", file=sys.stderr)
        return 1
    await r.hset("users", args.user, auth.hash_password(password))
    await r.delete("setup_code")
    print(f"Contraseña de {args.user} guardada.", file=sys.stderr)
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="occ_server.cli", description="Administración del servidor.")
    sub = parser.add_subparsers(dest="command", required=True)

    add = sub.add_parser("add-device", help="Da de alta un dispositivo y genera su .zip de credenciales.")
    add.add_argument("--name", required=True)
    add.add_argument("--type", default=fleet.DEFAULT_TYPE)
    add.add_argument("--id", help="ID del dispositivo (por defecto se genera uno occ-xxxxxx).")
    add.add_argument("--out", help="Archivo de salida, o '-' para la salida estándar.")
    add.set_defaults(func=_add_device)

    sub.add_parser("devices", help="Lista los dispositivos.").set_defaults(func=_devices)

    rm = sub.add_parser("remove-device", help="Da de baja un dispositivo.")
    rm.add_argument("id")
    rm.set_defaults(func=_remove_device)

    pw = sub.add_parser("set-password", help="Crea un usuario de la página o le cambia la contraseña.")
    pw.add_argument("user")
    pw.set_defaults(func=_set_password)

    args = parser.parse_args(argv)
    settings = config.load()

    async def run() -> int:
        r = aioredis.from_url(settings.redis_url, decode_responses=True)
        try:
            return await args.func(args, settings, r)
        finally:
            await r.aclose()

    return asyncio.run(run())


if __name__ == "__main__":
    raise SystemExit(main())
