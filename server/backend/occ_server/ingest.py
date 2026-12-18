"""Ingesta: recibe lo que publican los dispositivos, lo valida, lo guarda en Redis y levanta alertas.

    python -m occ_server.ingest

La sesión con el broker es persistente (clean_session=False): si la ingesta se reinicia, el broker le
guarda los eventos y las respuestas a comandos (QoS 1) y se los entrega al volver.
"""

from __future__ import annotations

import asyncio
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

SUBSCRIPTIONS = ("status", "telemetry", "events", "diag", "log", "cmd/ack")
TOPIC_RE = re.compile(r"^occ/v1/([a-z0-9][a-z0-9-]{2,31})/(status|telemetry|events|diag|log|cmd/ack)$")

TELEMETRY_TTL = 30
UNKNOWN_ALERT_EVERY = 600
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
}
# Reinicios que pidió alguien desde la página: se registran como información, no como alerta.
PLANNED_OFFLINE = ("reboot", "ota")
# Cómo se nombra cada comando en los mensajes ("no pudo ...").
COMMAND_ACTIONS = {
    "reboot": "reiniciar",
    "identify": "identificarse",
    "radar_reset": "reiniciar el radar",
    "ota": "actualizar el firmware",
}
ACK_STATUSES = ("accepted", "in_progress", "done", "failed")

Handler = Callable[[store.Redis, str, dict[str, Any], float], Awaitable[str]]


def _text(value: Any, limit: int) -> str:
    return str(value)[:limit] if value is not None else ""


def _number(value: Any) -> int | float | None:
    if isinstance(value, bool) or not isinstance(value, int | float):
        return None
    return value


def _int(value: Any) -> int | None:
    return value if isinstance(value, int) and not isinstance(value, bool) else None


async def handle(r: store.Redis, topic: str, payload: bytes, now: float) -> str:
    """Procesa un mensaje y devuelve qué se hizo con él (para los logs y los tests)."""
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
    await r.hset(f"device:{device_id}", "last_seen", now)
    return await HANDLERS[kind](r, device_id, msg, now)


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


async def _telemetry(r: store.Redis, device_id: str, msg: dict[str, Any], now: float) -> str:
    raw_targets = msg.get("targets")
    targets = []
    if isinstance(raw_targets, list):
        for t in raw_targets[:3]:
            if isinstance(t, dict):
                targets.append({k: _number(t.get(k)) for k in ("x", "y", "speed", "res")})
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


HANDLERS: dict[str, Handler] = {
    "status": _status,
    "telemetry": _telemetry,
    "events": _events,
    "diag": _diag,
    "log": _log,
    "cmd/ack": _ack,
}


def _payload_bytes(payload: Any) -> bytes:
    if isinstance(payload, bytes | bytearray):
        return bytes(payload)
    if payload is None:
        return b""
    return str(payload).encode()


async def run(settings: config.Settings) -> None:
    r = aioredis.from_url(settings.redis_url, decode_responses=True)
    backoff = 1
    while True:
        try:
            async with mqtt.client(settings, "ingest", clean_session=False, keepalive=30) as client:
                log.info("Conectado al broker %s:%d", settings.mqtt_host, settings.mqtt_port)
                backoff = 1
                for kind in SUBSCRIPTIONS:
                    await client.subscribe(mqtt.topic("+", kind), qos=1)
                async for message in client.messages:
                    topic = str(message.topic)
                    try:
                        result = await handle(r, topic, _payload_bytes(message.payload), time.time())
                    except RedisConnectionError:
                        raise
                    except Exception:
                        log.exception("Error al procesar un mensaje de %s", topic)
                        continue
                    if result.startswith("ignored") or result == "duplicate":
                        log.info("%s: %s", topic, result)
        except aiomqtt.MqttError as exc:
            log.warning("Sin conexión con el broker (%s). Reintento en %d s.", exc, backoff)
            await asyncio.sleep(backoff)
            backoff = min(backoff * 2, 30)


def main() -> None:
    logging.basicConfig(level=logging.INFO, format="%(asctime)s %(levelname)s %(name)s: %(message)s")
    asyncio.run(run(config.load()))


if __name__ == "__main__":
    main()
