import base64
import hashlib
import json
import time
from typing import Any

from fakeredis import FakeAsyncRedis

from occ_server import ingest, store

NOW = 1_800_000_000.0


async def _register(r: FakeAsyncRedis, device_id: str = "occ-a1b2c3") -> None:
    await r.sadd("devices", device_id)
    await r.hset(
        f"device:{device_id}",
        mapping={"id": device_id, "name": "Banco", "type": "radar-node", "state": "new"},
    )


async def _send(
    r: FakeAsyncRedis, kind: str, msg: dict[str, Any], device_id: str = "occ-a1b2c3", now: float = NOW
) -> str:
    return await ingest.handle(r, f"occ/v1/{device_id}/{kind}", json.dumps(msg).encode(), now)


def _online(**extra: Any) -> dict[str, Any]:
    return {
        "v": 1,
        "state": "online",
        "type": "radar-node",
        "fw": "0.1.0",
        "hw": "virtual",
        "cmds": ["reboot"],
        **extra,
    }


async def _alerts(r: FakeAsyncRedis) -> list[str]:
    return [a["message"] for a in reversed(await store.stream_tail(r, "alerts"))]


async def _alert_levels(r: FakeAsyncRedis) -> list[tuple[str, str]]:
    return [(a["level"], a["message"]) for a in reversed(await store.stream_tail(r, "alerts"))]


async def test_rejects_bad_topics_and_payloads(r: FakeAsyncRedis) -> None:
    await _register(r)
    assert await ingest.handle(r, "occ/v1/occ-a1b2c3/otra-cosa", b"{}", NOW) == "ignored:topic"
    assert await ingest.handle(r, "occ/v1/occ-a1b2c3/status", b"", NOW) == "ignored:empty"
    assert await ingest.handle(r, "occ/v1/occ-a1b2c3/status", b"{no es json", NOW) == "ignored:json"
    assert await _send(r, "status", {"v": 2, "state": "online"}) == "ignored:version"
    assert await _send(r, "status", {"v": 1, "state": "dormido"}) == "ignored:state"


async def test_unknown_device_is_dropped_with_one_alert(r: FakeAsyncRedis) -> None:
    assert await _send(r, "telemetry", {"v": 1, "count": 0}, device_id="occ-intruso") == "ignored:unknown"
    assert await _send(r, "telemetry", {"v": 1, "count": 0}, device_id="occ-intruso") == "ignored:unknown"
    alerts = await _alerts(r)
    assert len(alerts) == 1 and "occ-intruso" in alerts[0]
    assert await r.get("telemetry:occ-intruso") is None


async def test_status_tracks_connection_and_alerts_on_changes(r: FakeAsyncRedis) -> None:
    await _register(r)
    assert await _send(r, "status", _online()) == "status:online"
    dev = await store.get_device(r, "occ-a1b2c3")
    assert dev is not None
    assert (dev["state"], dev["fw"], dev["cmds"]) == ("online", "0.1.0", ["reboot"])
    await _send(r, "status", _online())  # online repetido: sin alerta nueva
    await _send(r, "status", {"v": 1, "state": "offline"})
    await _send(r, "status", _online())
    await _send(r, "status", {"v": 1, "state": "offline", "reason": "conn_lost"})
    await _send(r, "status", _online())
    await _send(r, "status", {"v": 1, "state": "offline", "reason": "algo-nuevo"})
    await _send(r, "status", _online())
    await _send(r, "status", {"v": 1, "state": "offline", "reason": "ota"})
    assert await _alert_levels(r) == [
        ("info", "occ-a1b2c3 se conectó por primera vez."),
        ("warning", "occ-a1b2c3 se desconectó."),
        ("info", "occ-a1b2c3 volvió a conectarse."),
        ("warning", "occ-a1b2c3 se desconectó: se cortó la conexión sin aviso."),
        ("info", "occ-a1b2c3 volvió a conectarse."),
        ("warning", "occ-a1b2c3 se desconectó: algo-nuevo."),
        ("info", "occ-a1b2c3 volvió a conectarse."),
        # Un reinicio pedido para actualizar es esperable: queda como información.
        ("info", "occ-a1b2c3 se desconectó: se reinicia para actualizarse."),
    ]


async def test_status_with_other_type_raises_alert(r: FakeAsyncRedis) -> None:
    await _register(r)
    await _send(r, "status", _online(type="otro-sensor"))
    assert any("otro-sensor" in a for a in await _alerts(r))


class FakeClock:
    def __init__(self) -> None:
        self.t = 1000.0

    def __call__(self) -> float:
        return self.t


async def _state(r: FakeAsyncRedis, device_id: str = "occ-a1b2c3") -> tuple[str, str]:
    state, reason = await r.hmget(f"device:{device_id}", ["state", "reason"])
    return state, reason


async def test_retained_status_only_fills_a_new_device(r: FakeAsyncRedis) -> None:
    await _register(r)
    online = json.dumps(_online()).encode()
    topic = "occ/v1/occ-a1b2c3/status"
    # Recién dado de alta: el retenido es lo único que hay. No cuenta como señal de vida.
    assert await ingest.handle(r, topic, online, NOW, retained=True) == "status:online"
    assert await r.hget("device:occ-a1b2c3", "last_seen") is None
    await _send(r, "status", {"v": 1, "state": "offline", "reason": "conn_lost"})
    # El broker se reinició y repite un online viejo: no lo vuelve a poner en línea.
    assert await ingest.handle(r, topic, online, NOW + 60, retained=True) == "ignored:retained"
    assert await _state(r) == ("offline", "conn_lost")
    assert len(await _alerts(r)) == 2


async def test_silent_device_goes_offline_and_comes_back(r: FakeAsyncRedis) -> None:
    await _register(r)
    clock = FakeClock()
    liveness = ingest.Liveness(clock)
    status = json.dumps(_online()).encode()
    await ingest.handle(r, "occ/v1/occ-a1b2c3/status", status, NOW, liveness=liveness)
    clock.t += store.STALE_AFTER
    assert await ingest.expire_silent(r, liveness, NOW) == []
    clock.t += 1
    assert await ingest.expire_silent(r, liveness, NOW) == ["occ-a1b2c3"]
    assert await _state(r) == ("offline", "timeout")
    assert await ingest.expire_silent(r, liveness, NOW) == []  # una sola alerta
    # Sigue conectado y vuelve a mandar diag: vuelve a estar en línea.
    diag = json.dumps({"v": 1, "fw": "0.1.0", "uptime_s": 500}).encode()
    assert await ingest.handle(r, "occ/v1/occ-a1b2c3/diag", diag, NOW, liveness=liveness) == "diag"
    assert await _state(r) == ("online", "")
    assert (await _alert_levels(r))[1:] == [
        (
            "warning",
            "occ-a1b2c3 se desconectó: dejó de responder (no manda nada hace más de un minuto y medio).",
        ),
        ("info", "occ-a1b2c3 volvió a responder."),
    ]


async def test_watchdog_gives_time_after_start_and_ignores_offline(r: FakeAsyncRedis) -> None:
    await _register(r)
    await _register(r, "occ-d4e5f6")
    await r.hset("device:occ-a1b2c3", "state", "online")  # quedó así antes de apagar la Pi
    await r.hset("device:occ-d4e5f6", mapping={"state": "offline", "reason": "reboot"})
    clock = FakeClock()
    liveness = ingest.Liveness(clock)
    clock.t += store.STALE_AFTER
    assert await ingest.expire_silent(r, liveness, NOW) == []
    liveness.restart()  # se reconectó al broker: el plazo vuelve a empezar
    clock.t += store.STALE_AFTER
    assert await ingest.expire_silent(r, liveness, NOW) == []
    clock.t += 1
    assert await ingest.expire_silent(r, liveness, NOW) == ["occ-a1b2c3"]
    # Un mensaje suelto después de su propio offline no lo pone en línea: eso lo hace su status.
    log = json.dumps({"v": 1, "level": "info", "msg": "reiniciando"}).encode()
    await ingest.handle(r, "occ/v1/occ-d4e5f6/log", log, NOW, liveness=liveness)
    assert await _state(r, "occ-d4e5f6") == ("offline", "reboot")


async def test_telemetry_is_kept_as_latest_value(r: FakeAsyncRedis) -> None:
    await _register(r)
    target = {"x": -120, "y": 1500, "speed": 30, "res": 360, "extra": "se ignora"}
    await _send(r, "telemetry", {"v": 1, "ts": NOW, "count": 1, "targets": [target]})
    data = json.loads(await r.get("telemetry:occ-a1b2c3"))
    assert data["count"] == 1
    assert data["targets"] == [{"x": -120, "y": 1500, "speed": 30, "res": 360, "counted": None}]
    assert 0 < await r.ttl("telemetry:occ-a1b2c3") <= ingest.TELEMETRY_TTL


async def test_telemetry_keeps_which_targets_are_counted(r: FakeAsyncRedis) -> None:
    await _register(r)
    person = {"x": 0, "y": 1000, "speed": 0, "res": 360, "counted": True}
    ghost = {"x": 1500, "y": 4200, "speed": 0, "res": 360, "counted": False}
    odd = {"x": 0, "y": 2000, "speed": 0, "res": 360, "counted": 1}
    # El conteo lo decide el dispositivo: puede ser menor que los objetivos a la vista.
    await _send(r, "telemetry", {"v": 1, "ts": NOW, "count": 1, "targets": [person, ghost, odd]})
    data = json.loads(await r.get("telemetry:occ-a1b2c3"))
    assert data["count"] == 1
    assert [t["counted"] for t in data["targets"]] == [True, False, None]


async def test_events_are_deduplicated_by_seq(r: FakeAsyncRedis) -> None:
    await _register(r)
    event = {"v": 1, "ts": NOW, "seq": 7, "type": "count_changed", "count": 2, "prev": 1}
    assert await _send(r, "events", event) == "event"
    assert await _send(r, "events", event) == "duplicate"
    assert await _send(r, "events", {**event, "seq": 8}) == "event"
    assert await _send(r, "events", {**event, "seq": "9"}) == "ignored:seq"
    events = await store.stream_tail(r, "events:occ-a1b2c3")
    assert [e["seq"] for e in events] == [8, 7]
    assert "v" not in events[0] and events[0]["rx"] == NOW


async def test_zone_and_line_events_keep_their_fields(r: FakeAsyncRedis) -> None:
    await _register(r)
    zone = {"v": 1, "ts": NOW, "seq": 1, "type": "zone_changed", "zone": "escritorio", "count": 1, "prev": 0}
    line = {"v": 1, "ts": NOW, "seq": 2, "type": "line_crossed", "dir": "in"}
    assert await _send(r, "events", zone) == "event"
    assert await _send(r, "events", line) == "event"
    events = await store.stream_tail(r, "events:occ-a1b2c3")
    assert events[0]["type"] == "line_crossed" and events[0]["dir"] == "in"
    assert events[1]["zone"] == "escritorio" and (events[1]["prev"], events[1]["count"]) == (0, 1)


async def test_temperature_alert_has_hysteresis(r: FakeAsyncRedis) -> None:
    await _register(r)
    for temp in (60, 76, 78, 72, 69, 71):
        await _send(r, "diag", {"v": 1, "temp_c": temp})
    alerts = await _alerts(r)
    assert alerts == [
        "Temperatura alta en occ-a1b2c3: 76 °C.",
        "La temperatura de occ-a1b2c3 volvió a lo normal: 69 °C.",
    ]


async def test_dropped_events_alert_survives_counter_reset(r: FakeAsyncRedis) -> None:
    await _register(r)
    for dropped in (0, 0, 3, 3, 1):  # el último, después de un reinicio
        await _send(r, "diag", {"v": 1, "dropped": dropped})
    alerts = await _alerts(r)
    assert alerts == [
        "occ-a1b2c3 descartó 3 eventos porque se le llenó la cola.",
        "occ-a1b2c3 descartó 1 eventos porque se le llenó la cola.",
    ]


async def test_logs_are_stored_and_trimmed(r: FakeAsyncRedis) -> None:
    await _register(r)
    await _send(r, "log", {"v": 1, "ts": NOW, "level": "warning", "tag": "wifi", "msg": "x" * 1000})
    await _send(r, "log", {"v": 1, "ts": NOW, "level": "rarísimo", "tag": "app", "msg": "hola"})
    logs = await store.stream_tail(r, "logs:occ-a1b2c3")
    assert [entry["level"] for entry in logs] == ["info", "warning"]
    assert len(logs[1]["msg"]) == 512


async def test_command_ack_updates_the_command(r: FakeAsyncRedis) -> None:
    await _register(r)
    await _register(r, "occ-otro")
    rec = await store.create_command(r, "occ-a1b2c3", "ota", {"version": "0.2.0"}, "lauti", time.time())
    ack = {"v": 1, "id": rec["id"], "status": "in_progress", "progress": 140}
    assert await _send(r, "cmd/ack", ack) == "ack:in_progress"
    # Otro dispositivo no puede responder por este comando.
    assert await _send(r, "cmd/ack", {**ack, "status": "done"}, device_id="occ-otro") == "ignored:cmd"
    assert await _send(r, "cmd/ack", {**ack, "status": "done", "detail": "ahora corre 0.2.0"}) == "ack:done"
    [stored] = await store.list_commands(r, "occ-a1b2c3")
    assert (stored["status"], stored["progress"], stored["detail"]) == ("done", 100, "ahora corre 0.2.0")
    assert await _alerts(r) == ["occ-a1b2c3 terminó la actualización: ahora corre 0.2.0"]
    rec = await store.create_command(r, "occ-a1b2c3", "ota", {"version": "0.3.0"}, "lauti", time.time())
    failed = {"v": 1, "id": rec["id"], "status": "failed", "detail": "volvió a la 0.2.0"}
    assert await _send(r, "cmd/ack", failed) == "ack:failed"
    assert (await _alert_levels(r))[-1] == (
        "warning",
        "occ-a1b2c3 no pudo actualizar el firmware: volvió a la 0.2.0",
    )


# --- core dump ---------------------------------------------------------------------------------

DUMP = bytes((i * 7) % 251 for i in range(1300))  # tres partes: 512 + 512 + 276
DUMP_SHA = hashlib.sha256(DUMP).hexdigest()


def _dump_info(**extra: Any) -> dict[str, Any]:
    return {
        "v": 1,
        "sha256": DUMP_SHA,
        "size": len(DUMP),
        "fw": "0.4.0",
        "elf_sha256": "3c1f0a9be",
        "task": "commands",
        "pc": "0x400d5a3c",
        "addr": "0x00000000",
        "reason": "StoreProhibited",
        "backtrace": ["0x400d5a3c", "0x400d6b10", "no es una dirección"],
        "backtrace_corrupted": False,
        **extra,
    }


def _dump_chunks(data: bytes = DUMP, sha: str = DUMP_SHA) -> list[dict[str, Any]]:
    return [
        {"v": 1, "sha256": sha, "off": off, "data": base64.b64encode(data[off : off + 512]).decode()}
        for off in range(0, len(data), 512)
    ]


async def test_coredump_is_assembled_and_alerts_once(r: FakeAsyncRedis) -> None:
    await _register(r)
    assert await _send(r, "coredump", _dump_info()) == "coredump:info"
    first, second, last = _dump_chunks()
    assert await _send(r, "coredump", first) == "coredump:part"
    assert await _send(r, "coredump", first) == "duplicate"  # QoS 1: llega repetida
    assert await _send(r, "coredump", second) == "coredump:part"
    assert await _send(r, "coredump", last) == "coredump:done"
    assert await _alerts(r) == [
        "occ-a1b2c3 se reinició por una falla: StoreProhibited en la tarea commands (pc 0x400d5a3c)."
    ]
    [meta] = await store.list_coredumps(r, "occ-a1b2c3")
    assert meta["sha256"] == DUMP_SHA and meta["size"] == len(DUMP) and meta["rx"] == NOW
    assert meta["backtrace"] == ["0x400d5a3c", "0x400d6b10"]
    found = await store.get_coredump(r, "occ-a1b2c3", DUMP_SHA)
    assert found is not None and found[1] == DUMP
    # Lo que se repite después de guardarlo (el nodo reconectó antes de recibir la confirmación).
    assert await _send(r, "coredump", _dump_info()) == "duplicate"
    assert await _send(r, "coredump", last) == "duplicate"
    assert await r.keys("coredump_upload:*") == [] and await r.keys("coredump_parts:*") == []


async def test_coredump_parts_can_arrive_before_the_summary(r: FakeAsyncRedis) -> None:
    await _register(r)
    for chunk in reversed(_dump_chunks()):
        assert await _send(r, "coredump", chunk) == "coredump:part"
    info = _dump_info(fw=None, reason=None, task="", pc=None, backtrace=None)
    assert await _send(r, "coredump", info) == "coredump:done"
    assert await _alerts(r) == ["occ-a1b2c3 se reinició por una falla: motivo desconocido."]
    [meta] = await store.list_coredumps(r, "occ-a1b2c3")
    assert meta["fw"] is None and meta["backtrace"] == []


async def test_damaged_coredump_is_dropped(r: FakeAsyncRedis) -> None:
    await _register(r)
    other = bytes(len(DUMP))
    assert await _send(r, "coredump", _dump_info()) == "coredump:info"
    results = [await _send(r, "coredump", c) for c in _dump_chunks(other, DUMP_SHA)]
    assert results[-1] == "coredump:bad"
    assert (await _alerts(r))[-1] == "El core dump de occ-a1b2c3 llegó dañado y se descartó."
    assert await store.list_coredumps(r, "occ-a1b2c3") == []
    assert await r.keys("coredump_*") == []


async def test_coredump_rejects_what_does_not_fit(r: FakeAsyncRedis) -> None:
    await _register(r)
    big = base64.b64encode(bytes(ingest.COREDUMP_CHUNK_MAX + 1)).decode()
    bad = [
        {"v": 1, "sha256": "abc", "off": 0, "data": "AAAA"},
        {"v": 1, "sha256": DUMP_SHA, "off": -1, "data": "AAAA"},
        {"v": 1, "sha256": DUMP_SHA, "off": 0, "data": "no es base64!"},
        {"v": 1, "sha256": DUMP_SHA, "off": 0, "data": ""},
        {"v": 1, "sha256": DUMP_SHA, "off": 0, "data": big},
        {"v": 1, "sha256": DUMP_SHA, "off": ingest.COREDUMP_MAX - 2, "data": "AAAA"},
        _dump_info(size=ingest.COREDUMP_MAX + 1),
        _dump_info(size=0),
    ]
    for msg in bad:
        assert await _send(r, "coredump", msg) == "ignored:coredump", msg
    assert await r.keys("coredump_*") == []


async def test_only_the_last_coredumps_are_kept(r: FakeAsyncRedis) -> None:
    await _register(r)
    shas = []
    for i in range(store.COREDUMPS_KEPT + 2):
        data = DUMP[:-1] + bytes([i])
        sha = hashlib.sha256(data).hexdigest()
        shas.append(sha)
        assert await _send(r, "coredump", _dump_info(sha256=sha)) == "coredump:info"
        for chunk in _dump_chunks(data, sha):
            await _send(r, "coredump", chunk)
    kept = [m["sha256"] for m in await store.list_coredumps(r, "occ-a1b2c3")]
    assert kept == list(reversed(shas))[: store.COREDUMPS_KEPT]
    assert not await store.coredump_exists(r, "occ-a1b2c3", shas[0])
    await store.delete_device(r, "occ-a1b2c3")
    assert await r.keys("coredump*") == []
