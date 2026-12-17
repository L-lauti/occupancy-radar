import hashlib
import io
import json
import math
import zipfile
from pathlib import Path
from typing import Any

import pytest

from tools.virtual_device.crowd import FOV_DEG, MAX_TARGETS, RANGE_MM, Crowd
from tools.virtual_device.device import Bundle, OtaError, State, VirtualDevice, load_bundle, verify_image
from tools.virtual_device.image import build_image, read_image

BUNDLE = Bundle(
    device_id="occ-a1b2c3",
    name="Banco",
    device_type="radar-node",
    broker_host="pi.local",
    broker_port=8883,
    topic_root="occ/v1/occ-a1b2c3",
    ca_pem="",
    cert_pem=b"",
    key_pem=b"",
)


class FakeClient:
    def __init__(self) -> None:
        self.sent: list[tuple[str, dict[str, Any], int, bool]] = []

    async def publish(self, topic: str, payload: Any = None, qos: int = 0, retain: bool = False) -> None:
        self.sent.append((topic, json.loads(payload), qos, retain))

    def acks(self) -> list[tuple[str, int | None, str]]:
        return [
            (m["status"], m.get("progress"), m["detail"])
            for t, m, _, _ in self.sent
            if t.endswith("/cmd/ack")
        ]


def _device(tmp_path: Path, image: bytes = b"", **kw: Any) -> tuple[VirtualDevice, FakeClient]:
    async def fetch(url: str, size: int) -> bytes:
        return image

    dev = VirtualDevice(BUNDLE, State(tmp_path / "state.json", initial_fw="0.1.0"), fetch=fetch, seed=1, **kw)
    dev.flash_seconds = 0
    client = FakeClient()
    dev.client = client
    return dev, client


def _cmd(cmd: str, cmd_id: str = "c-1", **args: Any) -> bytes:
    return json.dumps({"v": 1, "id": cmd_id, "cmd": cmd, "args": args}).encode()


def _ota_args(image: bytes, version: str = "0.2.0") -> dict[str, Any]:
    return {
        "version": version,
        "url": "https://pi.local/fw/x.bin",
        "sha256": hashlib.sha256(image).hexdigest(),
        "size": len(image),
    }


# --- imagen sintética -----------------------------------------------------------------------------


def test_image_round_trip() -> None:
    data = build_image(project="radar-node", version="1.2.3", size=4096)
    assert len(data) == 4096
    assert read_image(data) == ("radar-node", "1.2.3")


@pytest.mark.parametrize("data", [b"", b"\xe9" + b"\0" * 400, b"\0" * 4096])
def test_read_image_rejects_other_files(data: bytes) -> None:
    with pytest.raises(ValueError):
        read_image(data)


def test_verify_image_checks_size_hash_project_and_version() -> None:
    image = build_image(version="0.2.0")
    good = {"size": len(image), "sha256": hashlib.sha256(image).hexdigest(), "device_type": "radar-node"}
    verify_image(image, version="0.2.0", **good)
    with pytest.raises(OtaError, match="tamaño"):
        verify_image(image[:-1], version="0.2.0", **good)
    with pytest.raises(OtaError, match="sha256"):
        verify_image(image, version="0.2.0", **{**good, "sha256": "0" * 64})
    with pytest.raises(OtaError, match="proyecto"):
        verify_image(image, version="0.2.0", **{**good, "device_type": "display-node"})
    with pytest.raises(OtaError, match="versión"):
        verify_image(image, version="0.3.0", **good)


# --- simulación de personas -----------------------------------------------------------------------


def test_crowd_reports_like_the_sensor() -> None:
    crowd = Crowd(seed=7, arrivals_per_min=6)
    counts = set()
    for _ in range(20 * 60 * 2):  # 20 minutos a 2 Hz
        targets = crowd.step(0.5)
        counts.add(len(targets))
        assert len(targets) <= MAX_TARGETS
        for t in targets:
            assert t["y"] > 0
            assert math.hypot(t["x"], t["y"]) <= RANGE_MM + 1
            assert abs(math.degrees(math.atan2(t["x"], t["y"]))) <= FOV_DEG + 0.5
    assert {0, 1, 2} <= counts  # la gente entra y se va


def test_crowd_is_repeatable_with_a_seed() -> None:
    a, b = Crowd(seed=3, arrivals_per_min=6), Crowd(seed=3, arrivals_per_min=6)
    assert [a.step(0.5) for _ in range(600)] == [b.step(0.5) for _ in range(600)]


# --- estado y paquete -----------------------------------------------------------------------------


def test_state_survives_restarts(tmp_path: Path) -> None:
    state = State(tmp_path / "s" / "state.json", initial_fw="0.1.0")
    assert (state.next_seq(), state.next_seq()) == (1, 2)
    again = State(tmp_path / "s" / "state.json", initial_fw="9.9.9")
    assert (again.seq, again.fw, again.next_seq()) == (2, "0.1.0", 3)


def test_load_bundle(tmp_path: Path) -> None:
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w") as z:
        info = {
            "device_id": "occ-a1b2c3",
            "name": "Banco",
            "type": "radar-node",
            "broker_host": "192.168.1.25",
            "broker_port": 8883,
            "topic_root": "occ/v1/occ-a1b2c3",
        }
        z.writestr("device.json", json.dumps(info))
        z.writestr("ca.crt", "CA")
        z.writestr("device.crt", "CRT")
        z.writestr("device.key", "KEY")
    (tmp_path / "b.zip").write_bytes(buf.getvalue())
    bundle = load_bundle(tmp_path / "b.zip")
    assert (bundle.device_id, bundle.broker_host, bundle.broker_port) == ("occ-a1b2c3", "192.168.1.25", 8883)
    assert (bundle.ca_pem, bundle.key_pem) == ("CA", b"KEY")


# --- comandos -------------------------------------------------------------------------------------


async def test_identify_and_repeated_command(tmp_path: Path) -> None:
    dev, client = _device(tmp_path)
    await dev.on_command(_cmd("identify"))
    await dev.on_command(_cmd("identify"))  # QoS 1: el broker puede repetirlo
    assert client.acks() == [("done", None, "LED parpadeando 5 s")]


async def test_unknown_command_fails(tmp_path: Path) -> None:
    dev, client = _device(tmp_path)
    await dev.on_command(_cmd("format_disk"))
    assert client.acks()[0][0] == "failed"


async def test_reboot_is_confirmed_after_reconnecting(tmp_path: Path) -> None:
    dev, client = _device(tmp_path)
    await dev.on_command(_cmd("reboot"))
    assert dev.reboot_requested.is_set() and dev.reboot_reason == "reboot"
    assert client.acks() == [("accepted", None, "reiniciando")]
    dev.boot("sw")
    await dev.after_connect()
    assert client.acks()[-1] == ("done", None, "reinició")
    assert dev.state.pending is None and dev.state.reset_reason == "sw"


async def test_ota_installs_and_confirms_new_version(tmp_path: Path) -> None:
    image = build_image(version="0.2.0")
    dev, client = _device(tmp_path, image)
    await dev.ota("c-ota", _ota_args(image))
    assert dev.state.fw == "0.2.0" and dev.reboot_reason == "ota"
    assert [a[0] for a in client.acks()] == ["accepted", *["in_progress"] * 6]
    dev.boot("sw")
    await dev.after_connect()
    status = next(m for t, m, _, _ in client.sent if t.endswith("/status"))
    assert status["fw"] == "0.2.0"
    assert client.acks()[-1] == ("done", None, "versión 0.2.0 funcionando")


async def test_ota_that_fails_self_test_rolls_back(tmp_path: Path) -> None:
    image = build_image(version="0.2.0")
    dev, client = _device(tmp_path, image, fail_ota=True)
    await dev.ota("c-ota", _ota_args(image))
    dev.boot("sw")
    await dev.after_connect()  # arranca 0.2.0, falla la autoverificación y pide reiniciar
    assert dev.state.fw == "0.1.0" and dev.reboot_requested.is_set()
    dev.boot("sw")
    await dev.after_connect()
    status, _, detail = client.acks()[-1]
    assert status == "failed" and "volvió a la 0.1.0" in detail
    assert dev.state.pending is None


async def test_ota_with_bad_image_keeps_current_version(tmp_path: Path) -> None:
    image = build_image(version="0.2.0")
    dev, client = _device(tmp_path, image[:-10] + b"\0" * 10)
    await dev.ota("c-ota", _ota_args(image))
    assert client.acks()[-1] == ("failed", None, "el sha256 no coincide")
    assert dev.state.fw == "0.1.0" and dev.state.pending is None and not dev.reboot_requested.is_set()
