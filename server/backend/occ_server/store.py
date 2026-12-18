"""Estado del servidor en Redis: dispositivos, telemetría, eventos, logs, comandos, firmware y alertas.

Claves:
  devices                  set con los IDs dados de alta
  device:{id}              hash con el registro y el último estado
  telemetry:{id}           última telemetría (JSON, vence a los 30 s)
  diag:{id}                último diagnóstico (JSON)
  events:{id}, logs:{id}   streams con un campo "json"
  seen:{id}                sorted set de los seq ya recibidos, para descartar duplicados
  alert_state:{id}         hash con las alertas activas, para no repetirlas
  commands:{id}            lista con los IDs de los últimos comandos
  command:{cmd_id}         JSON del comando y su estado
  firmwares, firmware:{sha} firmware subido
  coredumps:{id}           lista con los sha256 de los últimos core dumps, del más nuevo al más viejo
  coredump:{id}:{sha}      hash con el resumen ("meta", JSON) y el volcado ("data", base64)
  coredump_upload:{id}:{sha}, coredump_parts:{id}:{sha}
                           el resumen y las partes de un core dump que se está recibiendo (vencen)
  alerts                   stream con las alertas de toda la flota
  users                    hash usuario -> hash de la contraseña
  setup_code               hash del código para crear el primer usuario
  canal "live"             cambios en vivo para la página (server-sent events)
"""

from __future__ import annotations

import base64
import json
import secrets
from typing import Any

import redis.asyncio as aioredis

Redis = aioredis.Redis
LIVE_CHANNEL = "live"
STREAM_MAX = 1000
SEEN_MAX = 5000
COMMANDS_KEPT = 50
COMMAND_TTL = 30 * 86400
COMMAND_FINAL = ("done", "failed")
COMMAND_ACTIVE_FOR = 600.0
COREDUMPS_KEPT = 5
# Un dispositivo en línea manda `diag` cada 30 s. Si pasa este tiempo sin que mande nada, se lo da
# por desconectado aunque el testamento no haya llegado (ver ingest.expire_silent).
STALE_AFTER = 90.0


def _loads(raw: str | None) -> Any:
    return json.loads(raw) if raw else None


async def publish_live(r: Redis, kind: str, device: str | None, data: Any) -> None:
    message = {"type": kind, "device": device, "data": data}
    await r.publish(LIVE_CHANNEL, json.dumps(message, ensure_ascii=False))


async def add_stream(r: Redis, key: str, item: dict[str, Any]) -> None:
    await r.xadd(key, {"json": json.dumps(item, ensure_ascii=False)}, maxlen=STREAM_MAX, approximate=True)


async def stream_tail(r: Redis, key: str, limit: int = 100) -> list[dict[str, Any]]:
    entries = await r.xrevrange(key, count=max(1, min(limit, STREAM_MAX)))
    return [json.loads(fields["json"]) for _id, fields in entries]


async def add_alert(r: Redis, device: str | None, level: str, message: str, now: float) -> dict[str, Any]:
    alert = {"ts": now, "device": device, "level": level, "message": message}
    await add_stream(r, "alerts", alert)
    await publish_live(r, "alert", device, alert)
    return alert


# --- dispositivos -------------------------------------------------------------------------------


async def is_registered(r: Redis, device_id: str) -> bool:
    return bool(await r.sismember("devices", device_id))


async def get_device(r: Redis, device_id: str) -> dict[str, Any] | None:
    raw = await r.hgetall(f"device:{device_id}")
    if not raw:
        return None
    dev: dict[str, Any] = dict(raw)
    dev["cmds"] = json.loads(raw.get("cmds", "[]"))
    for field in ("created_at", "status_at", "last_seen"):
        if field in dev:
            dev[field] = float(dev[field])
    dev["telemetry"] = _loads(await r.get(f"telemetry:{device_id}"))
    dev["diag"] = _loads(await r.get(f"diag:{device_id}"))
    return dev


def is_responsive(dev: dict[str, Any], now: float) -> bool:
    """En línea y con noticias recientes. `last_seen` solo lo mueven los mensajes en vivo, no los
    retenidos que el broker repite al reconectarse."""
    return dev.get("state") == "online" and now - float(dev.get("last_seen", 0)) <= STALE_AFTER


async def list_devices(r: Redis) -> list[dict[str, Any]]:
    devices = []
    for device_id in sorted(await r.smembers("devices")):
        dev = await get_device(r, device_id)
        if dev is not None:
            devices.append(dev)
    return devices


async def delete_device(r: Redis, device_id: str) -> None:
    command_ids = await r.lrange(f"commands:{device_id}", 0, -1)
    coredumps = await r.lrange(f"coredumps:{device_id}", 0, -1)
    uploads = [k async for k in r.scan_iter(match=f"coredump_*:{device_id}:*")]
    keys = [
        f"device:{device_id}",
        f"telemetry:{device_id}",
        f"diag:{device_id}",
        f"events:{device_id}",
        f"logs:{device_id}",
        f"seen:{device_id}",
        f"alert_state:{device_id}",
        f"commands:{device_id}",
        *(f"command:{c}" for c in command_ids),
        f"coredumps:{device_id}",
        *(f"coredump:{device_id}:{s}" for s in coredumps),
        *uploads,
    ]
    await r.delete(*keys)
    await r.srem("devices", device_id)


# --- comandos -----------------------------------------------------------------------------------


async def create_command(
    r: Redis, device_id: str, cmd: str, args: dict[str, Any], user: str, now: float
) -> dict[str, Any]:
    rec = {
        "id": "c-" + secrets.token_hex(6),
        "device": device_id,
        "cmd": cmd,
        "args": args,
        "status": "sent",
        "progress": None,
        "detail": "",
        "user": user,
        "created_at": now,
        "updated_at": now,
    }
    await r.set(f"command:{rec['id']}", json.dumps(rec, ensure_ascii=False), ex=COMMAND_TTL)
    await r.lpush(f"commands:{device_id}", rec["id"])
    await r.ltrim(f"commands:{device_id}", 0, COMMANDS_KEPT - 1)
    return rec


async def update_command(
    r: Redis,
    cmd_id: str,
    device_id: str,
    status: str,
    progress: int | None,
    detail: str,
    now: float,
) -> dict[str, Any] | None:
    """Actualiza un comando. Devuelve None si no existe o es de otro dispositivo."""
    rec = _loads(await r.get(f"command:{cmd_id}"))
    if rec is None or rec["device"] != device_id:
        return None
    rec.update(status=status, detail=detail, updated_at=now)
    if progress is not None:
        rec["progress"] = progress
    await r.set(f"command:{cmd_id}", json.dumps(rec, ensure_ascii=False), ex=COMMAND_TTL)
    return rec


async def list_commands(r: Redis, device_id: str) -> list[dict[str, Any]]:
    ids = await r.lrange(f"commands:{device_id}", 0, -1)
    if not ids:
        return []
    raws = await r.mget([f"command:{i}" for i in ids])
    return [json.loads(raw) for raw in raws if raw]


def command_in_progress(rec: dict[str, Any], now: float) -> bool:
    """Sin respuesta final y con novedades hace poco. Una OTA pasa hasta unos 3 minutos sin responder
    (reinicio y autotest); un comando que no contesta en COMMAND_ACTIVE_FOR ya no va a contestar."""
    return rec["status"] not in COMMAND_FINAL and now - float(rec["updated_at"]) < COMMAND_ACTIVE_FOR


async def clear_commands(r: Redis, device_id: str, now: float) -> tuple[int, list[dict[str, Any]]]:
    """Borra el historial de comandos de un dispositivo, salvo los que siguen en curso: la respuesta de
    un comando borrado se descarta, y se perdería, por ejemplo, el resultado de una OTA.

    Devuelve cuántos se borraron y los que quedan, del más nuevo al más viejo.
    """
    key = f"commands:{device_id}"
    ids = await r.lrange(key, 0, -1)
    raws = await r.mget([f"command:{i}" for i in ids]) if ids else []
    kept_ids: list[str] = []
    kept: list[dict[str, Any]] = []
    deleted = 0
    for cmd_id, raw in zip(ids, raws, strict=True):
        rec = _loads(raw)
        if rec is not None and command_in_progress(rec, now):
            kept_ids.append(cmd_id)
            kept.append(rec)
        elif rec is not None:
            deleted += 1
    async with r.pipeline(transaction=True) as pipe:
        pipe.delete(key, *(f"command:{i}" for i in ids if i not in kept_ids))
        if kept_ids:
            pipe.rpush(key, *kept_ids)
        await pipe.execute()
    return deleted, kept


# --- firmware -----------------------------------------------------------------------------------


async def save_firmware(r: Redis, rec: dict[str, Any]) -> None:
    await r.set(f"firmware:{rec['sha256']}", json.dumps(rec, ensure_ascii=False))
    await r.sadd("firmwares", rec["sha256"])


async def get_firmware(r: Redis, sha256: str) -> dict[str, Any] | None:
    return _loads(await r.get(f"firmware:{sha256}"))


async def list_firmware(r: Redis) -> list[dict[str, Any]]:
    shas = sorted(await r.smembers("firmwares"))
    raws = await r.mget([f"firmware:{s}" for s in shas]) if shas else []
    items = [json.loads(raw) for raw in raws if raw]
    return sorted(items, key=lambda f: f.get("uploaded_at", 0), reverse=True)


async def delete_firmware(r: Redis, sha256: str) -> None:
    await r.delete(f"firmware:{sha256}")
    await r.srem("firmwares", sha256)


# --- core dumps ---------------------------------------------------------------------------------


async def coredump_exists(r: Redis, device_id: str, sha256: str) -> bool:
    return bool(await r.exists(f"coredump:{device_id}:{sha256}"))


async def save_coredump(r: Redis, device_id: str, meta: dict[str, Any], data: bytes) -> None:
    """Guarda un core dump completo. Se quedan los últimos COREDUMPS_KEPT de cada dispositivo."""
    key = f"coredumps:{device_id}"
    await r.hset(
        f"coredump:{device_id}:{meta['sha256']}",
        mapping={"meta": json.dumps(meta, ensure_ascii=False), "data": base64.b64encode(data).decode()},
    )
    await r.lpush(key, meta["sha256"])
    old = await r.lrange(key, COREDUMPS_KEPT, -1)
    if old:
        await r.ltrim(key, 0, COREDUMPS_KEPT - 1)
        await r.delete(*(f"coredump:{device_id}:{s}" for s in old))


async def list_coredumps(r: Redis, device_id: str) -> list[dict[str, Any]]:
    """Los resúmenes, del más nuevo al más viejo, sin los volcados."""
    items = []
    for sha in await r.lrange(f"coredumps:{device_id}", 0, -1):
        meta = _loads(await r.hget(f"coredump:{device_id}:{sha}", "meta"))
        if meta is not None:
            items.append(meta)
    return items


async def get_coredump(r: Redis, device_id: str, sha256: str) -> tuple[dict[str, Any], bytes] | None:
    meta, data = await r.hmget(f"coredump:{device_id}:{sha256}", ["meta", "data"])
    if meta is None or data is None:
        return None
    return json.loads(meta), base64.b64decode(data)


async def delete_coredump(r: Redis, device_id: str, sha256: str) -> bool:
    await r.lrem(f"coredumps:{device_id}", 0, sha256)
    return bool(await r.delete(f"coredump:{device_id}:{sha256}"))


# --- usuarios -----------------------------------------------------------------------------------


async def has_users(r: Redis) -> bool:
    return bool(await r.hlen("users"))


async def get_user_hash(r: Redis, username: str) -> str | None:
    return await r.hget("users", username)


async def create_user(r: Redis, username: str, password_hash: str) -> bool:
    return bool(await r.hsetnx("users", username, password_hash))
