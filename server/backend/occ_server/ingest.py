"""Ingesta: recibe lo que publican los dispositivos, lo valida, lo guarda en Redis y levanta alertas.

    python -m occ_server.ingest

La sesión con el broker es persistente (clean_session=False): si la ingesta se reinicia, el broker le
guarda los eventos y las respuestas a comandos (QoS 1) y se los entrega al volver.

El testamento (LWT) avisa cuando se corta la conexión de un dispositivo, pero no alcanza: si se
reinicia el broker (por ejemplo, porque se apagó la Pi) mientras un dispositivo estaba conectado y ese
dispositivo no vuelve, nadie publica el testamento y el broker sigue guardando el `status` online
retenido. Por eso un retenido no cuenta como señal de vida, y una vigilancia da por desconectado al
dispositivo que no manda nada en `store.STALE_AFTER` segundos.
"""

from __future__ import annotations

import asyncio
import base64
import binascii
import hashlib
import json
import logging
import re
import time
from collections.abc import Awaitable, Callable
from typing import Any

import aiomqtt
import redis.asyncio as aioredis
from redis.exceptions import ConnectionError as RedisConnectionError

from . import config, mqtt, store

log = logging.getLogger("occ_server.ingest")

SUBSCRIPTIONS = ("status", "telemetry", "events", "diag", "log", "cmd/ack", "coredump")
TOPIC_RE = re.compile(
    r"^occ/v1/([a-z0-9][a-z0-9-]{2,31})/(status|telemetry|events|diag|log|cmd/ack|coredump)$"
)

TELEMETRY_TTL = 30
UNKNOWN_ALERT_EVERY = 600
WATCH_EVERY = 10.0
# Umbrales de alerta con histéresis, para que un valor que oscila en el borde no genere una alerta
# por mensaje.
TEMP_HIGH, TEMP_OK = 75.0, 70.0
HEAP_LOW, HEAP_OK = 20_000, 30_000

DIAG_FIELDS = ("fw", "uptime_s", "reset_reason", "rssi", "heap_min", "temp_c", "queue_len", "dropped")
LOG_LEVELS = ("debug", "info", "warning", "error")
# Motivos de desconexión que manda el dispositivo en status (y el del testamento, "conn_lost").
OFFLINE_REASONS = {
    "reboot": "se reinicia",
    "ota": "se reinicia para actualizarse",
    "shutdown": "se apagó",
    "conn_lost": "se cortó la conexión sin aviso",
    "timeout": "dejó de responder (no manda nada hace más de un minuto y medio)",
}
# El motivo que pone la vigilancia del servidor; no lo manda el dispositivo.
SILENT_REASON = "timeout"
# Reinicios que pidió alguien desde la página: se registran como información, no como alerta.
PLANNED_OFFLINE = ("reboot", "ota")
# Cómo se nombra cada comando en los mensajes ("no pudo ...").
COMMAND_ACTIONS = {
    "reboot": "reiniciar",
    "identify": "identificarse",
    "radar_reset": "reiniciar el radar",
    "ota": "actualizar el firmware",
    "crash": "provocar la falla de prueba",
}
ACK_STATUSES = ("accepted", "in_progress", "done", "failed")
# Core dump: el volcado entero no puede pasar de COREDUMP_MAX (la partición del nodo tiene 64 KB) ni
# cada parte de COREDUMP_CHUNK_MAX bytes. Las partes de un volcado incompleto vencen a COREDUMP_TTL.
COREDUMP_MAX = 128 * 1024
COREDUMP_CHUNK_MAX = 1024
COREDUMP_TTL = 86400
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
HEX_PREFIX_RE = re.compile(r"^[0-9a-f]{1,64}$")
ADDR_RE = re.compile(r"^0x[0-9a-f]{1,8}$")

Handler = Callable[[store.Redis, str, dict[str, Any], float], Awaitable[str]]


def _text(value: Any, limit: int) -> str:
    return str(value)[:limit] if value is not None else ""


def _number(value: Any) -> int | float | None:
    if isinstance(value, bool) or not isinstance(value, int | float):
        return None
    return value


def _int(value: Any) -> int | None:
    return value if isinstance(value, int) and not isinstance(value, bool) else None


class Liveness:
    """Cuándo llegó el último mensaje en vivo de cada dispositivo, en el reloj monotónico del proceso.

    No usa la hora del sistema: la Pi no tiene reloj propio, y al arrancar la hora salta cuando llega
    la de internet. De un dispositivo del que no se supo nada desde `restart()` se cuenta el silencio
    desde ese momento, así que cada dispositivo tiene `STALE_AFTER` segundos para hablar después de
    que la ingesta se conecta al broker.
    """

    def __init__(self, clock: Callable[[], float] = time.monotonic) -> None:
        self._clock = clock
        self._since = clock()
        self._heard: dict[str, float] = {}

    def restart(self) -> None:
        self._since = self._clock()
        self._heard.clear()

    def heard(self, device_id: str) -> None:
        self._heard[device_id] = self._clock()

    def silent_for(self, device_id: str) -> float:
        return self._clock() - self._heard.get(device_id, self._since)


async def handle(
    r: store.Redis,
    topic: str,
    payload: bytes,
    now: float,
    *,
    retained: bool = False,
    liveness: Liveness | None = None,
) -> str:
    """Procesa un mensaje y devuelve qué se hizo con él (para los logs y los tests).

    `retained` es el flag del mensaje: el broker lo pone en los retenidos que entrega al suscribirse,
    que son lo último que publicó el dispositivo y no prueban que siga conectado.
    """
    match = TOPIC_RE.match(topic)
    if not match:
        return "ignored:topic"
    device_id, kind = match.groups()
    if not payload:
        return "ignored:empty"  # un retenido borrado
    try:
        msg = json.loads(payload)
    except (ValueError, UnicodeDecodeError):
        return "ignored:json"
    if not isinstance(msg, dict) or msg.get("v") != 1:
        return "ignored:version"
    if not await store.is_registered(r, device_id):
        if await r.set(f"unknown_alert:{device_id}", 1, nx=True, ex=UNKNOWN_ALERT_EVERY):
            await store.add_alert(
                r,
                device_id,
                "warning",
                f"Llegan mensajes de {device_id}, que no está dado de alta. Se descartan.",
                now,
            )
        return "ignored:unknown"
    key = f"device:{device_id}"
    if retained:
        # Solo sirve para arrancar con algo si todavía no se sabe nada del dispositivo. Lo demás lo
        # traen los mensajes en vivo: la sesión persistente guarda los que llegan mientras la
        # ingesta no está.
        if kind != "status" or await r.hget(key, "state") != "new":
            return "ignored:retained"
        return await HANDLERS[kind](r, device_id, msg, now)
    if liveness is not None:
        liveness.heard(device_id)
    await r.hset(key, "last_seen", now)
    if kind != "status":
        await _revive(r, device_id, now)
    return await HANDLERS[kind](r, device_id, msg, now)


async def _revive(r: store.Redis, device_id: str, now: float) -> None:
    """Si la vigilancia lo había dado por desconectado y vuelve a hablar sin haberse reconectado (la
    conexión siguió abierta), vuelve a estar en línea. Solo deshace lo que hizo la vigilancia: después
    de un `offline` del propio dispositivo, el `online` lo manda él al reconectarse."""
    key = f"device:{device_id}"
    state, reason = await r.hmget(key, ["state", "reason"])
    if state != "offline" or reason != SILENT_REASON:
        return
    await r.hset(key, mapping={"state": "online", "status_at": now, "reason": ""})
    await store.add_alert(r, device_id, "info", f"{device_id} volvió a responder.", now)
    await store.publish_live(r, "status", device_id, await store.get_device(r, device_id))


async def expire_silent(r: store.Redis, liveness: Liveness, now: float) -> list[str]:
    """Da por desconectados a los dispositivos en línea que no mandan nada hace más de STALE_AFTER."""
    expired = []
    for device_id in sorted(await r.smembers("devices")):
        if liveness.silent_for(device_id) <= store.STALE_AFTER:
            continue
        key = f"device:{device_id}"
        if await r.hget(key, "state") != "online":
            continue
        await r.hset(key, mapping={"state": "offline", "status_at": now, "reason": SILENT_REASON})
        text = OFFLINE_REASONS[SILENT_REASON]
        await store.add_alert(r, device_id, "warning", f"{device_id} se desconectó: {text}.", now)
        await store.publish_live(r, "status", device_id, await store.get_device(r, device_id))
        expired.append(device_id)
    return expired


async def _status(r: store.Redis, device_id: str, msg: dict[str, Any], now: float) -> str:
    state = msg.get("state")
    if state not in ("online", "offline"):
        return "ignored:state"
    key = f"device:{device_id}"
    prev_state, registered_type = await r.hmget(key, ["state", "type"])
    fields: dict[str, str | float] = {
        "state": state,
        "status_at": now,
        "reason": _text(msg.get("reason"), 64),
    }
    if state == "online":
        for field in ("fw", "hw", "sensor"):
            fields[field] = _text(msg.get(field), 64)
        cmds = msg.get("cmds")
        cmds = [c for c in cmds if isinstance(c, str)][:16] if isinstance(cmds, list) else []
        fields["cmds"] = json.dumps(cmds)
        announced = msg.get("type")
        if isinstance(announced, str) and announced != registered_type:
            await store.add_alert(
                r,
                device_id,
                "warning",
                f"{device_id} dice ser de tipo {announced[:32]}, pero se dio de alta como {registered_type}.",
                now,
            )
    await r.hset(key, mapping=fields)

    if state != prev_state:
        if state == "offline" and prev_state == "online":
            text = OFFLINE_REASONS.get(str(fields["reason"]), fields["reason"])
            reason = f": {text}" if text else ""
            level = "info" if fields["reason"] in PLANNED_OFFLINE else "warning"
            await store.add_alert(r, device_id, level, f"{device_id} se desconectó{reason}.", now)
        elif state == "online" and prev_state == "offline":
            await store.add_alert(r, device_id, "info", f"{device_id} volvió a conectarse.", now)
        elif state == "online":
            await store.add_alert(r, device_id, "info", f"{device_id} se conectó por primera vez.", now)
    await store.publish_live(r, "status", device_id, await store.get_device(r, device_id))
    return f"status:{state}"


def _target(t: dict[str, Any]) -> dict[str, Any]:
    target: dict[str, Any] = {k: _number(t.get(k)) for k in ("x", "y", "speed", "res")}
    # Si la lógica de ocupación cuenta al objetivo como persona. El firmware anterior a la fase 3 no
    # lo manda: None es "no se sabe", y la página lo dibuja como contado.
    counted = t.get("counted")
    target["counted"] = counted if isinstance(counted, bool) else None
    return target


async def _telemetry(r: store.Redis, device_id: str, msg: dict[str, Any], now: float) -> str:
    raw_targets = msg.get("targets")
    targets = []
    if isinstance(raw_targets, list):
        for t in raw_targets[:3]:
            if isinstance(t, dict):
                targets.append(_target(t))
    count = _int(msg.get("count"))
    data = {
        "ts": _number(msg.get("ts")),
        "rx": now,
        "count": count if count is not None else len(targets),
        "targets": targets,
    }
    await r.set(f"telemetry:{device_id}", json.dumps(data), ex=TELEMETRY_TTL)
    await store.publish_live(r, "telemetry", device_id, data)
    return "telemetry"


async def _events(r: store.Redis, device_id: str, msg: dict[str, Any], now: float) -> str:
    seq = _int(msg.get("seq"))
    if seq is None or seq < 0:
        return "ignored:seq"
    seen = f"seen:{device_id}"
    # El dispositivo reintenta los eventos que no le confirmaron (QoS 1): el seq permite descartar
    # los repetidos. Se recuerdan los últimos SEEN_MAX.
    if not await r.zadd(seen, {str(seq): seq}, nx=True):
        return "duplicate"
    await r.zremrangebyrank(seen, 0, -(store.SEEN_MAX + 1))
    event = {k: v for k, v in msg.items() if k != "v"}
    event["type"] = _text(event.get("type"), 32)
    event["rx"] = now
    await store.add_stream(r, f"events:{device_id}", event)
    await store.publish_live(r, "event", device_id, event)
    return "event"


async def _check_diag(r: store.Redis, device_id: str, diag: dict[str, Any], now: float) -> None:
    key = f"alert_state:{device_id}"
    active = await r.hgetall(key)

    temp = _number(diag.get("temp_c"))
    if temp is not None:
        if temp >= TEMP_HIGH and "temp" not in active:
            await r.hset(key, "temp", 1)
            await store.add_alert(
                r, device_id, "warning", f"Temperatura alta en {device_id}: {temp:.0f} °C.", now
            )
        elif temp <= TEMP_OK and "temp" in active:
            await r.hdel(key, "temp")
            await store.add_alert(
                r, device_id, "info", f"La temperatura de {device_id} volvió a lo normal: {temp:.0f} °C.", now
            )

    heap = _int(diag.get("heap_min"))
    if heap is not None:
        if heap < HEAP_LOW and "heap" not in active:
            await r.hset(key, "heap", 1)
            await store.add_alert(
                r, device_id, "warning", f"Poca memoria libre en {device_id}: mínimo {heap} bytes.", now
            )
        elif heap >= HEAP_OK and "heap" in active:
            await r.hdel(key, "heap")

    dropped = _int(diag.get("dropped"))
    if dropped is not None:
        prev = int(active.get("dropped", 0))
        # Si el contador bajó, el dispositivo se reinició y empezó de cero.
        new = dropped if dropped < prev else dropped - prev
        await r.hset(key, "dropped", dropped)
        if new > 0:
            await store.add_alert(
                r,
                device_id,
                "warning",
                f"{device_id} descartó {new} eventos porque se le llenó la cola.",
                now,
            )


async def _diag(r: store.Redis, device_id: str, msg: dict[str, Any], now: float) -> str:
    diag = {k: msg.get(k) for k in DIAG_FIELDS}
    diag["rx"] = now
    await r.set(f"diag:{device_id}", json.dumps(diag, ensure_ascii=False))
    await _check_diag(r, device_id, diag, now)
    await store.publish_live(r, "diag", device_id, diag)
    return "diag"


async def _log(r: store.Redis, device_id: str, msg: dict[str, Any], now: float) -> str:
    level = msg.get("level") if msg.get("level") in LOG_LEVELS else "info"
    entry = {
        "ts": _number(msg.get("ts")),
        "rx": now,
        "level": level,
        "tag": _text(msg.get("tag"), 32),
        "msg": _text(msg.get("msg"), 512),
    }
    await store.add_stream(r, f"logs:{device_id}", entry)
    await store.publish_live(r, "log", device_id, entry)
    return "log"


async def _ack(r: store.Redis, device_id: str, msg: dict[str, Any], now: float) -> str:
    status = msg.get("status")
    if status not in ACK_STATUSES or not isinstance(msg.get("id"), str):
        return "ignored:ack"
    progress = _int(msg.get("progress"))
    if progress is not None:
        progress = max(0, min(100, progress))
    detail = _text(msg.get("detail"), 200)
    rec = await store.update_command(r, msg["id"], device_id, status, progress, detail, now)
    if rec is None:
        return "ignored:cmd"
    await store.publish_live(r, "command", device_id, rec)
    if status == "failed":
        action = COMMAND_ACTIONS.get(rec["cmd"], f"ejecutar {rec['cmd']}")
        await store.add_alert(r, device_id, "warning", f"{device_id} no pudo {action}: {detail}", now)
    elif status == "done" and rec["cmd"] == "ota":
        await store.add_alert(r, device_id, "info", f"{device_id} terminó la actualización: {detail}", now)
    return f"ack:{status}"


def _addr(value: Any) -> str | None:
    return value if isinstance(value, str) and ADDR_RE.match(value) else None


def _coredump_info(msg: dict[str, Any]) -> dict[str, Any] | None:
    """El resumen de la falla que manda el nodo antes del volcado, o None si no sirve."""
    size = _int(msg.get("size"))
    if size is None or not 0 < size <= COREDUMP_MAX:
        return None
    elf = msg.get("elf_sha256")
    backtrace = msg.get("backtrace")
    corrupted = msg.get("backtrace_corrupted")
    return {
        "size": size,
        "fw": _text(msg.get("fw"), 32) or None,
        "elf_sha256": elf if isinstance(elf, str) and HEX_PREFIX_RE.match(elf) else "",
        "task": _text(msg.get("task"), 16),
        "pc": _addr(msg.get("pc")),
        "addr": _addr(msg.get("addr")),
        "reason": _text(msg.get("reason"), 128) or None,
        "backtrace": [a for a in backtrace[:16] if _addr(a)] if isinstance(backtrace, list) else [],
        "backtrace_corrupted": corrupted if isinstance(corrupted, bool) else None,
    }


def _crash_text(device_id: str, info: dict[str, Any]) -> str:
    where = f" en la tarea {info['task']}" if info["task"] else ""
    pc = f" (pc {info['pc']})" if info["pc"] else ""
    return f"{device_id} se reinició por una falla: {info['reason'] or 'motivo desconocido'}{where}{pc}."


async def _coredump(r: store.Redis, device_id: str, msg: dict[str, Any], now: float) -> str:
    """Arma el core dump de la última falla del nodo con el resumen y las partes, que pueden llegar en
    cualquier orden y repetidas (QoS 1). El sha256 del volcado entero las identifica."""
    sha = msg.get("sha256")
    if not isinstance(sha, str) or not SHA256_RE.match(sha):
        return "ignored:coredump"
    if await store.coredump_exists(r, device_id, sha):
        return "duplicate"
    upload = f"coredump_upload:{device_id}:{sha}"
    parts = f"coredump_parts:{device_id}:{sha}"
    if "data" in msg:
        off = _int(msg.get("off"))
        data = msg.get("data")
        if off is None or off < 0 or not isinstance(data, str):
            return "ignored:coredump"
        try:
            raw = base64.b64decode(data, validate=True)
        except (binascii.Error, ValueError):
            return "ignored:coredump"
        if not 0 < len(raw) <= COREDUMP_CHUNK_MAX or off + len(raw) > COREDUMP_MAX:
            return "ignored:coredump"
        if not await r.hsetnx(parts, str(off), data):
            return "duplicate"
        await r.hincrby(upload, "received", len(raw))
        result = "coredump:part"
    else:
        info = _coredump_info(msg)
        if info is None:
            return "ignored:coredump"
        if not await r.hsetnx(upload, "info", json.dumps(info, ensure_ascii=False)):
            return "duplicate"
        # Se avisa ya: que el nodo se cayó es la noticia, el volcado es para investigarla.
        await store.add_alert(r, device_id, "warning", _crash_text(device_id, info), now)
        result = "coredump:info"
    await r.expire(upload, COREDUMP_TTL)
    await r.expire(parts, COREDUMP_TTL)
    return await _coredump_finish(r, device_id, sha, now) or result


async def _coredump_finish(r: store.Redis, device_id: str, sha: str, now: float) -> str | None:
    """Si ya llegó todo, verifica el sha256 y guarda el volcado. None si todavía falta algo."""
    upload = f"coredump_upload:{device_id}:{sha}"
    parts = f"coredump_parts:{device_id}:{sha}"
    raw_info, received = await r.hmget(upload, ["info", "received"])
    if raw_info is None:
        return None
    info = json.loads(raw_info)
    size = info["size"]
    if int(received or 0) < size:
        return None
    image = bytearray(size)
    covered = 0
    for off, data in sorted((int(k), v) for k, v in (await r.hgetall(parts)).items()):
        piece = base64.b64decode(data)
        if off > covered or off + len(piece) > size:
            break  # un hueco o una parte que no entra: no se puede armar
        image[off : off + len(piece)] = piece
        covered = max(covered, off + len(piece))
    await r.delete(upload, parts)
    if covered != size or hashlib.sha256(image).hexdigest() != sha:
        await store.add_alert(
            r, device_id, "warning", f"El core dump de {device_id} llegó dañado y se descartó.", now
        )
        return "coredump:bad"
    meta = {**info, "sha256": sha, "rx": now}
    await store.save_coredump(r, device_id, meta, bytes(image))
    await store.publish_live(r, "coredump", device_id, meta)
    return "coredump:done"


HANDLERS: dict[str, Handler] = {
    "status": _status,
    "telemetry": _telemetry,
    "events": _events,
    "diag": _diag,
    "log": _log,
    "cmd/ack": _ack,
    "coredump": _coredump,
}


def _payload_bytes(payload: Any) -> bytes:
    if isinstance(payload, bytes | bytearray):
        return bytes(payload)
    if payload is None:
        return b""
    return str(payload).encode()


async def _watch(r: store.Redis, liveness: Liveness, lock: asyncio.Lock) -> None:
    while True:
        await asyncio.sleep(WATCH_EVERY)
        try:
            async with lock:
                expired = await expire_silent(r, liveness, time.time())
        except Exception:
            log.exception("Error en la vigilancia de los dispositivos")
            continue
        for device_id in expired:
            log.warning("%s no manda nada hace más de %.0f s: desconectado", device_id, store.STALE_AFTER)


async def run(settings: config.Settings) -> None:
    r = aioredis.from_url(settings.redis_url, decode_responses=True)
    liveness = Liveness()
    # La vigilancia y los mensajes se turnan para no pisarse el estado de un mismo dispositivo.
    lock = asyncio.Lock()
    backoff = 1
    while True:
        try:
            async with mqtt.client(settings, "ingest", clean_session=False, keepalive=30) as client:
                log.info("Conectado al broker %s:%d", settings.mqtt_host, settings.mqtt_port)
                backoff = 1
                # Sin broker no llega nada de nadie: la vigilancia corre solo con conexión y, al
                # volver, les da a todos el plazo entero para hablar.
                liveness.restart()
                watch = asyncio.create_task(_watch(r, liveness, lock))
                try:
                    for kind in SUBSCRIPTIONS:
                        await client.subscribe(mqtt.topic("+", kind), qos=1)
                    async for message in client.messages:
                        topic = str(message.topic)
                        try:
                            async with lock:
                                result = await handle(
                                    r,
                                    topic,
                                    _payload_bytes(message.payload),
                                    time.time(),
                                    retained=bool(message.retain),
                                    liveness=liveness,
                                )
                        except RedisConnectionError:
                            raise
                        except Exception:
                            log.exception("Error al procesar un mensaje de %s", topic)
                            continue
                        if result.startswith("ignored") or result == "duplicate":
                            log.info("%s: %s", topic, result)
                finally:
                    watch.cancel()
        except aiomqtt.MqttError as exc:
            log.warning("Sin conexión con el broker (%s). Reintento en %d s.", exc, backoff)
            await asyncio.sleep(backoff)
            backoff = min(backoff * 2, 30)


def main() -> None:
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    asyncio.run(run(config.load()))


if __name__ == "__main__":
    main()
