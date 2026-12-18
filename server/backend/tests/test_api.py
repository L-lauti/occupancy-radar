import asyncio
import base64
import hashlib
import io
import json
import time
import zipfile
from collections.abc import Iterator
from typing import Any

import fakeredis
import pytest
from conftest import FakePublisher, make_image
from cryptography import x509
from fakeredis import FakeAsyncRedis
from fastapi.testclient import TestClient

from occ_server import api, auth, config, ingest, pki, store

HEADERS = {"X-Requested-With": "occ"}
CODE = "ABCD-EFGH"
PASSWORD = "una clave bastante larga"


@pytest.fixture
def publisher() -> FakePublisher:
    return FakePublisher()


@pytest.fixture
def client(
    settings: config.Settings,
    redis_server: fakeredis.FakeServer,
    publisher: FakePublisher,
    monkeypatch: pytest.MonkeyPatch,
) -> Iterator[TestClient]:
    monkeypatch.setattr(auth, "new_setup_code", lambda: CODE)
    app = api.create_app(
        settings,
        redis_factory=lambda: FakeAsyncRedis(server=redis_server, decode_responses=True),
        publisher=publisher,
        session_secret="secreto-de-prueba",
    )
    with TestClient(app, base_url="https://testserver", headers=HEADERS) as c:
        yield c


@pytest.fixture
def logged(client: TestClient) -> TestClient:
    res = client.post("/api/setup", json={"code": CODE, "username": "lauti", "password": PASSWORD})
    assert res.status_code == 200, res.text
    return client


def _ingest(server: fakeredis.FakeServer, device_id: str, kind: str, msg: dict[str, Any]) -> str:
    async def run() -> str:
        r = FakeAsyncRedis(server=server, decode_responses=True)
        return await ingest.handle(r, f"occ/v1/{device_id}/{kind}", json.dumps(msg).encode(), time.time())

    return asyncio.run(run())


def _add_device(client: TestClient, **body: Any) -> tuple[str, zipfile.ZipFile]:
    res = client.post("/api/devices", json={"name": "Banco de pruebas", **body})
    assert res.status_code == 200, res.text
    return res.headers["x-device-id"], zipfile.ZipFile(io.BytesIO(res.content))


def _online(server: fakeredis.FakeServer, device_id: str, fw: str = "0.1.0") -> None:
    status = {
        "v": 1, "state": "online", "type": "radar-node", "fw": fw, "hw": "esp32c3",
        "cmds": ["reboot", "identify", "radar_reset", "ota"],
    }  # fmt: skip
    assert _ingest(server, device_id, "status", status) == "status:online"


def test_first_user_needs_the_setup_code(client: TestClient) -> None:
    assert client.get("/api/session").json() == {"user": None, "setup_required": True}
    bad = client.post("/api/setup", json={"code": "ZZZZ-ZZZZ", "username": "lauti", "password": PASSWORD})
    assert bad.status_code == 403
    short = client.post("/api/setup", json={"code": CODE, "username": "lauti", "password": "corta"})
    assert short.status_code == 422
    ok = client.post("/api/setup", json={"code": CODE.lower(), "username": "lauti", "password": PASSWORD})
    assert ok.status_code == 200
    assert client.get("/api/session").json() == {"user": "lauti", "setup_required": False}
    again = client.post("/api/setup", json={"code": CODE, "username": "otro", "password": PASSWORD})
    assert again.status_code == 409


def test_login_logout_and_rate_limit(logged: TestClient) -> None:
    assert logged.post("/api/logout").status_code == 200
    assert logged.get("/api/devices").status_code == 401
    assert logged.post("/api/login", json={"username": "lauti", "password": "mal"}).status_code == 401
    assert logged.post("/api/login", json={"username": "nadie", "password": PASSWORD}).status_code == 401
    assert logged.post("/api/login", json={"username": "lauti", "password": PASSWORD}).status_code == 200
    assert logged.get("/api/devices").status_code == 200
    for _ in range(api.LOGIN_MAX_FAILURES):
        logged.post("/api/login", json={"username": "lauti", "password": "mal"})
    assert logged.post("/api/login", json={"username": "lauti", "password": PASSWORD}).status_code == 429


def test_sessions_end_when_the_password_changes_or_the_user_is_removed(
    logged: TestClient, redis_server: fakeredis.FakeServer
) -> None:
    async def users(*args: str) -> None:
        r = FakeAsyncRedis(server=redis_server, decode_responses=True)
        await r.execute_command(*args)

    assert logged.get("/api/devices").status_code == 200
    # Lo mismo que hace "cli set-password": la sesión abierta con la contraseña anterior se cierra.
    asyncio.run(users("HSET", "users", "lauti", auth.hash_password("otra clave bastante larga")))
    assert logged.get("/api/devices").status_code == 401
    assert logged.get("/api/session").json()["user"] is None
    login = {"username": "lauti", "password": "otra clave bastante larga"}
    assert logged.post("/api/login", json=login).status_code == 200
    assert logged.get("/api/devices").status_code == 200
    asyncio.run(users("HDEL", "users", "lauti"))
    assert logged.get("/api/devices").status_code == 401
    assert logged.get("/api/session").json() == {"user": None, "setup_required": True}


def test_state_changes_need_the_custom_header(logged: TestClient) -> None:
    res = logged.post("/api/devices", json={"name": "x"}, headers={"X-Requested-With": ""})
    assert res.status_code == 403


def test_security_headers(client: TestClient) -> None:
    res = client.get("/")
    assert res.status_code == 200
    assert "default-src 'self'" in res.headers["content-security-policy"]
    assert res.headers["x-content-type-options"] == "nosniff"


def test_add_device_returns_its_credentials(logged: TestClient, settings: config.Settings) -> None:
    device_id, bundle = _add_device(logged)
    assert device_id.startswith("occ-")
    info = json.loads(bundle.read("device.json"))
    assert info["broker_host"] == "192.168.1.25"
    cert = x509.load_pem_x509_certificate(bundle.read("device.crt"))
    _, ca_cert = pki.load_ca(settings.pki_dir)
    cert.verify_directly_issued_by(ca_cert)
    [dev] = logged.get("/api/devices").json()
    assert (dev["id"], dev["name"], dev["state"]) == (device_id, "Banco de pruebas", "new")
    # La clave privada no queda guardada en el servidor.
    assert not list(settings.pki_dir.glob(f"{device_id}*"))


def test_add_device_validates_and_rejects_duplicates(logged: TestClient) -> None:
    _add_device(logged, id="banco-1")
    assert logged.post("/api/devices", json={"name": "x", "id": "banco-1"}).status_code == 409
    assert logged.post("/api/devices", json={"name": "x", "id": "backend"}).status_code == 422
    assert logged.post("/api/devices", json={"name": " "}).status_code == 422
    assert logged.post("/api/devices", json={"name": "x", "type": "Con Espacios"}).status_code == 422


def test_commands_go_out_only_to_connected_devices(
    logged: TestClient, redis_server: fakeredis.FakeServer, publisher: FakePublisher
) -> None:
    device_id, _ = _add_device(logged)
    assert logged.post(f"/api/devices/{device_id}/commands", json={"cmd": "identify"}).status_code == 409
    _online(redis_server, device_id)
    assert logged.post(f"/api/devices/{device_id}/commands", json={"cmd": "rm -rf"}).status_code == 422
    res = logged.post(f"/api/devices/{device_id}/commands", json={"cmd": "identify"})
    assert res.status_code == 200
    rec = res.json()
    [sent] = publisher.sent
    assert sent["topic"] == f"occ/v1/{device_id}/cmd"
    assert sent["payload"] == {"v": 1, "id": rec["id"], "cmd": "identify", "args": {}}
    assert sent["qos"] == 1
    ack = {"v": 1, "id": rec["id"], "status": "done", "detail": "LED parpadeando"}
    assert _ingest(redis_server, device_id, "cmd/ack", ack) == "ack:done"
    [cmd] = logged.get(f"/api/devices/{device_id}/commands").json()
    assert (cmd["status"], cmd["user"]) == ("done", "lauti")


def test_clearing_history_keeps_commands_in_progress(
    logged: TestClient, redis_server: fakeredis.FakeServer
) -> None:
    device_id, _ = _add_device(logged)
    _online(redis_server, device_id)

    def send(cmd: str) -> str:
        res = logged.post(f"/api/devices/{device_id}/commands", json={"cmd": cmd})
        assert res.status_code == 200, res.text
        return res.json()["id"]

    done = send("identify")
    _ingest(redis_server, device_id, "cmd/ack", {"v": 1, "id": done, "status": "done"})
    forgotten = send("radar_reset")  # nunca contestó
    raw = FakeAsyncRedis(server=redis_server, decode_responses=True)
    rec = json.loads(asyncio.run(raw.get(f"command:{forgotten}")))
    rec["updated_at"] -= store.COMMAND_ACTIVE_FOR + 1
    asyncio.run(raw.set(f"command:{forgotten}", json.dumps(rec)))
    pending = send("reboot")  # todavía puede contestar

    res = logged.delete(f"/api/devices/{device_id}/commands")
    assert res.status_code == 200, res.text
    assert res.json()["deleted"] == 2
    assert [c["id"] for c in res.json()["kept"]] == [pending]
    assert [c["id"] for c in logged.get(f"/api/devices/{device_id}/commands").json()] == [pending]
    assert asyncio.run(raw.exists(f"command:{done}", f"command:{forgotten}")) == 0
    alerts = [a["message"] for a in logged.get("/api/alerts").json()]
    assert f"lauti borró el historial de comandos de {device_id} (2 comandos)." in alerts
    assert logged.delete("/api/devices/occ-nada00/commands").status_code == 404


def test_no_commands_to_a_device_that_went_silent(
    logged: TestClient, redis_server: fakeredis.FakeServer, publisher: FakePublisher
) -> None:
    # Quedó «en línea» desde antes de reiniciar el broker, pero no manda nada hace rato.
    device_id, _ = _add_device(logged)
    _online(redis_server, device_id)
    stale = time.time() - store.STALE_AFTER - 1
    asyncio.run(FakeAsyncRedis(server=redis_server).hset(f"device:{device_id}", "last_seen", stale))
    res = logged.post(f"/api/devices/{device_id}/commands", json={"cmd": "reboot"})
    assert res.status_code == 409 and "no manda nada" in res.json()["detail"]
    assert publisher.sent == []


def test_firmware_upload_and_ota(
    logged: TestClient, redis_server: fakeredis.FakeServer, publisher: FakePublisher
) -> None:
    image = make_image(version="0.2.0")
    res = logged.post("/api/firmware", files={"file": ("radar-node.bin", image)})
    assert res.status_code == 200, res.text
    fw = res.json()
    assert (fw["project"], fw["version"], fw["chip"]) == ("radar-node", "0.2.0", "esp32c3")
    assert logged.post("/api/firmware", files={"file": ("otra.bin", image)}).status_code == 409
    assert logged.post("/api/firmware", files={"file": ("x.bin", b"hola")}).status_code == 422

    # Los dispositivos la bajan sin sesión.
    logged.post("/api/logout")
    download = logged.get(f"/fw/{fw['sha256']}.bin")
    assert download.status_code == 200 and download.content == image
    assert logged.get("/fw/../secreto.bin").status_code == 404
    logged.post("/api/login", json={"username": "lauti", "password": PASSWORD})

    device_id, _ = _add_device(logged)
    _online(redis_server, device_id)
    res = logged.post(f"/api/devices/{device_id}/ota", json={"sha256": fw["sha256"]})
    assert res.status_code == 200, res.text
    [sent] = publisher.sent
    assert sent["payload"]["cmd"] == "ota"
    assert sent["payload"]["args"] == {
        "version": "0.2.0",
        "url": f"https://192.168.1.25/fw/{fw['sha256']}.bin",
        "sha256": fw["sha256"],
        "size": len(image),
    }

    _online(redis_server, device_id, fw="0.2.0")
    again = logged.post(f"/api/devices/{device_id}/ota", json={"sha256": fw["sha256"]})
    assert again.status_code == 409


def test_ota_checks_project_and_chip(logged: TestClient, redis_server: fakeredis.FakeServer) -> None:
    other = logged.post("/api/firmware", files={"file": ("x.bin", make_image(project="display-node"))}).json()
    s3 = logged.post(
        "/api/firmware", files={"file": ("y.bin", make_image(chip_id=0x0009, version="9"))}
    ).json()
    device_id, _ = _add_device(logged)
    _online(redis_server, device_id)
    res = logged.post(f"/api/devices/{device_id}/ota", json={"sha256": other["sha256"]})
    assert res.status_code == 409 and "display-node" in res.json()["detail"]
    res = logged.post(f"/api/devices/{device_id}/ota", json={"sha256": s3["sha256"]})
    assert res.status_code == 409 and "esp32s3" in res.json()["detail"]


def test_delete_device_clears_retained_status(logged: TestClient, publisher: FakePublisher) -> None:
    device_id, _ = _add_device(logged)
    assert logged.delete(f"/api/devices/{device_id}").status_code == 200
    assert publisher.sent == [
        {"topic": f"occ/v1/{device_id}/status", "payload": None, "qos": 1, "retain": True}
    ]
    assert logged.get(f"/api/devices/{device_id}").status_code == 404
    assert logged.get("/api/alerts").json()[0]["message"] == f"lauti dio de baja {device_id}."


def test_crash_only_to_devices_that_announce_it(
    logged: TestClient, redis_server: fakeredis.FakeServer, publisher: FakePublisher
) -> None:
    device_id, _ = _add_device(logged)
    _online(redis_server, device_id)
    res = logged.post(f"/api/devices/{device_id}/commands", json={"cmd": "crash"})
    assert res.status_code == 409 and "crash" in res.json()["detail"]
    status = {
        "v": 1,
        "state": "online",
        "type": "radar-node",
        "fw": "0.4.0",
        "hw": "esp32",
        "cmds": ["crash"],
    }
    assert _ingest(redis_server, device_id, "status", status) == "status:online"
    assert logged.post(f"/api/devices/{device_id}/commands", json={"cmd": "crash"}).status_code == 200
    assert publisher.sent[-1]["payload"]["cmd"] == "crash"


def test_coredumps_list_download_and_delete(logged: TestClient, redis_server: fakeredis.FakeServer) -> None:
    device_id, _ = _add_device(logged)
    data = bytes(range(256)) * 3
    sha = hashlib.sha256(data).hexdigest()
    info = {"v": 1, "sha256": sha, "size": len(data), "fw": "0.4.0/pruebas", "elf_sha256": "3c1f0a9be",
            "task": "commands", "pc": "0x400d5a3c", "reason": "StoreProhibited"}  # fmt: skip
    assert _ingest(redis_server, device_id, "coredump", info) == "coredump:info"
    chunk = {"v": 1, "sha256": sha, "off": 0, "data": base64.b64encode(data).decode()}
    assert _ingest(redis_server, device_id, "coredump", chunk) == "coredump:done"

    [meta] = logged.get(f"/api/devices/{device_id}/coredumps").json()
    assert (meta["sha256"], meta["task"], meta["elf_sha256"]) == (sha, "commands", "3c1f0a9be")
    res = logged.get(f"/api/devices/{device_id}/coredumps/{sha}")
    assert res.status_code == 200 and res.content == data
    assert res.headers["content-type"] == "application/octet-stream"
    disposition = res.headers["content-disposition"]
    assert disposition.startswith(f'attachment; filename="{device_id}-coredump-0.4.0_pruebas-')
    assert logged.get(f"/api/devices/{device_id}/coredumps/{'0' * 64}").status_code == 404
    assert logged.get(f"/api/devices/{device_id}/coredumps/no-es-un-sha").status_code == 404
    assert logged.get("/api/devices/occ-nadie/coredumps").status_code == 404

    assert logged.delete(f"/api/devices/{device_id}/coredumps/{sha}").status_code == 200
    assert logged.get(f"/api/devices/{device_id}/coredumps").json() == []
    assert logged.delete(f"/api/devices/{device_id}/coredumps/{sha}").status_code == 404


def test_firmware_list_fills_in_the_elf_hash_of_old_uploads(
    logged: TestClient, redis_server: fakeredis.FakeServer
) -> None:
    fw = logged.post("/api/firmware", files={"file": ("a.bin", make_image())}).json()
    assert fw["elf_sha256"] == bytes(range(32)).hex()

    async def forget() -> None:
        r = FakeAsyncRedis(server=redis_server, decode_responses=True)
        rec = await store.get_firmware(r, fw["sha256"])
        assert rec is not None
        del rec["elf_sha256"]
        await store.save_firmware(r, rec)

    asyncio.run(forget())
    [listed] = logged.get("/api/firmware").json()
    assert listed["elf_sha256"] == bytes(range(32)).hex()
