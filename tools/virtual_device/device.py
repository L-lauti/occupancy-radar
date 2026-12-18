"""Nodo de radar virtual: habla con el servidor por MQTT con TLS mutuo, igual que el ESP32-C3.

Usa el .zip que descarga la página al dar de alta un dispositivo (certificado, clave y datos del
broker). Publica estado, telemetría, eventos, diagnóstico y logs, y responde a los comandos, incluida
la actualización de firmware: la descarga por HTTPS, verifica tamaño y sha256, "reinicia" con la
versión nueva y confirma. Con --fail-ota simula una versión que no arranca bien y vuelve a la anterior.

    python -m tools.virtual_device --bundle tools/virtual_device/out/occ-a1b2c3.zip
"""

from __future__ import annotations

import argparse
import asyncio
import contextlib
import hashlib
import io
import json
import logging
import random
import ssl
import sys
import tempfile
import time
import urllib.request
import zipfile
from collections.abc import Awaitable, Callable
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Protocol

import aiomqtt

from tools.virtual_device.crowd import Crowd
from tools.virtual_device.image import read_image

log = logging.getLogger("virtual_device")

COMMANDS = ("reboot", "identify", "radar_reset", "ota")
TELEMETRY_PERIOD = 0.5
DIAG_PERIOD = 30.0
REBOOT_DELAY = 2.0
DEFAULT_STATE_DIR = Path(__file__).parent / "out"
DONE_KEPT = 50


# --- datos del dispositivo ------------------------------------------------------------------------


@dataclass(frozen=True)
class Bundle:
    device_id: str
    name: str
    device_type: str
    broker_host: str
    broker_port: int
    topic_root: str
    ca_pem: str
    cert_pem: bytes
    key_pem: bytes


def load_bundle(path: Path) -> Bundle:
    with zipfile.ZipFile(path) as z:
        info = json.loads(z.read("device.json"))
        return Bundle(
            device_id=info["device_id"],
            name=info.get("name", ""),
            device_type=info["type"],
            broker_host=info["broker_host"],
            broker_port=int(info["broker_port"]),
            topic_root=info["topic_root"],
            ca_pem=z.read("ca.crt").decode(),
            cert_pem=z.read("device.crt"),
            key_pem=z.read("device.key"),
        )


def tls_context(bundle: Bundle, *, client_cert: bool) -> ssl.SSLContext:
    ctx = ssl.create_default_context(cadata=bundle.ca_pem)
    ctx.minimum_version = ssl.TLSVersion.TLSv1_2
    if client_cert:
        # ssl solo carga certificados desde archivos: se escriben un instante en una carpeta temporal.
        with tempfile.TemporaryDirectory() as tmp:
            cert, key = Path(tmp, "device.crt"), Path(tmp, "device.key")
            cert.write_bytes(bundle.cert_pem)
            key.write_bytes(bundle.key_pem)
            key.chmod(0o600)
            ctx.load_cert_chain(cert, key)
    return ctx


class State:
    """Lo que el nodo real guarda en NVS: sobrevive a los reinicios."""

    def __init__(self, path: Path, *, initial_fw: str) -> None:
        self.path = path
        data: dict[str, Any] = {}
        if path.exists():
            data = json.loads(path.read_text(encoding="utf-8"))
        self.seq: int = data.get("seq", 0)
        self.fw: str = data.get("fw", initial_fw)
        self.boot_count: int = data.get("boot_count", 0)
        self.reset_reason: str = data.get("reset_reason", "power_on")
        self.pending: dict[str, Any] | None = data.get("pending")
        self.done: list[str] = data.get("done", [])

    def save(self) -> None:
        self.path.parent.mkdir(parents=True, exist_ok=True)
        data = {
            "seq": self.seq,
            "fw": self.fw,
            "boot_count": self.boot_count,
            "reset_reason": self.reset_reason,
            "pending": self.pending,
            "done": self.done[-DONE_KEPT:],
        }
        tmp = self.path.with_suffix(".tmp")
        tmp.write_text(json.dumps(data, indent=2), encoding="utf-8")
        tmp.replace(self.path)

    def next_seq(self) -> int:
        self.seq += 1
        self.save()
        return self.seq


class Client(Protocol):
    async def publish(self, topic: str, payload: Any = None, qos: int = 0, retain: bool = False) -> None: ...


Fetch = Callable[[str, int], Awaitable[bytes]]


class OtaError(Exception):
    pass


def verify_image(data: bytes, *, size: int, sha256: str, device_type: str, version: str) -> None:
    if len(data) != size:
        raise OtaError(f"tamaño distinto al anunciado ({len(data)} en vez de {size} bytes)")
    digest = hashlib.sha256(data).hexdigest()
    if digest != sha256:
        raise OtaError("el sha256 no coincide")
    try:
        project, image_version = read_image(data)
    except ValueError as exc:
        raise OtaError(str(exc)) from exc
    if project != device_type:
        raise OtaError(f"la imagen es del proyecto {project}")
    if image_version != version:
        raise OtaError(f"la imagen dice versión {image_version} y se pidió {version}")


# --- el dispositivo -------------------------------------------------------------------------------


class VirtualDevice:
    def __init__(
        self,
        bundle: Bundle,
        state: State,
        *,
        fetch: Fetch,
        fail_ota: bool = False,
        temp_c: float = 41.0,
        seed: int | None = None,
        broker_host: str | None = None,
    ) -> None:
        self.bundle = bundle
        self.state = state
        self.fetch = fetch
        self.fail_ota = fail_ota
        self.temp_c = temp_c
        self.broker_host = broker_host or bundle.broker_host
        self.rng = random.Random(seed)
        self.crowd = Crowd(seed=seed)
        self.client: Client | None = None
        self.count = 0
        self.boot_time = time.monotonic()
        self.heap_min = 182_000
        self.reboot_reason: str | None = None
        self.reboot_requested = asyncio.Event()
        self.tasks: set[asyncio.Task[None]] = set()
        self.flash_seconds = 4.0  # tiempo simulado de escritura de la imagen en el otro slot

    # MQTT ----------------------------------------------------------------------------------------

    def topic(self, kind: str) -> str:
        return f"{self.bundle.topic_root}/{kind}"

    async def send(self, kind: str, payload: dict[str, Any], *, qos: int = 0, retain: bool = False) -> None:
        assert self.client is not None
        await self.client.publish(self.topic(kind), json.dumps({"v": 1, **payload}), qos=qos, retain=retain)

    async def ack(self, cmd_id: str, status: str, detail: str = "", progress: int | None = None) -> None:
        msg: dict[str, Any] = {"id": cmd_id, "status": status, "detail": detail}
        if progress is not None:
            msg["progress"] = progress
        await self.send("cmd/ack", msg, qos=1)

    async def remote_log(self, level: str, tag: str, msg: str) -> None:
        log.log(logging.getLevelName(level.upper()), "[%s] %s", tag, msg)
        await self.send("log", {"ts": time.time(), "level": level, "tag": tag, "msg": msg}, qos=1)

    def status_online(self) -> dict[str, Any]:
        return {
            "state": "online",
            "type": self.bundle.device_type,
            "fw": self.state.fw,
            "hw": "virtual",
            "sensor": "simulado",
            "cmds": list(COMMANDS),
        }

    # Arranque y comandos pendientes -------------------------------------------------------------

    def boot(self, reason: str) -> None:
        """Lo que pasa al encender: el contador de arranques y el motivo quedan guardados."""
        self.state.boot_count += 1
        self.state.reset_reason = reason
        self.state.save()
        self.boot_time = time.monotonic()
        self.crowd.clear()
        self.count = 0
        self.reboot_requested = asyncio.Event()
        log.info("Arranque %d: firmware %s, motivo %s", self.state.boot_count, self.state.fw, reason)

    async def after_connect(self) -> None:
        await self.send("status", self.status_online(), qos=1, retain=True)
        await self.remote_log(
            "info",
            "app",
            f"arranque {self.state.boot_count}, firmware {self.state.fw}, motivo {self.state.reset_reason}",
        )
        pending = self.state.pending
        if pending is None:
            return
        if pending["cmd"] == "reboot":
            self.state.pending = None
            self.state.save()
            await self.ack(pending["id"], "done", "reinició")
        elif pending["cmd"] == "ota" and pending.get("phase") == "trial":
            # Primer arranque de la versión nueva: se autoverifica antes de marcarla como buena.
            if self.fail_ota:
                await self.remote_log(
                    "error", "ota", f"la versión {self.state.fw} no pasó la autoverificación"
                )
                pending["phase"] = "rollback"
                pending["detail"] = (
                    f"la versión {self.state.fw} no pasó la autoverificación; volvió a la {pending['prev']}"
                )
                self.state.fw = pending["prev"]
                self.state.save()
                self.request_reboot("ota")
            else:
                self.state.pending = None
                self.state.save()
                await self.remote_log("info", "ota", f"versión {self.state.fw} confirmada")
                await self.ack(pending["id"], "done", f"versión {self.state.fw} funcionando")
        elif pending["cmd"] == "ota" and pending.get("phase") == "rollback":
            self.state.pending = None
            self.state.save()
            await self.ack(pending["id"], "failed", pending["detail"])

    def request_reboot(self, reason: str) -> None:
        self.reboot_reason = reason
        self.reboot_requested.set()

    async def on_command(self, payload: bytes) -> None:
        try:
            msg = json.loads(payload)
            cmd_id, cmd, args = msg["id"], msg["cmd"], msg.get("args") or {}
        except (ValueError, KeyError, TypeError):
            log.warning("Comando con formato inválido, se descarta")
            return
        if msg.get("v") != 1 or not isinstance(cmd_id, str):
            return
        if cmd_id in self.state.done:
            log.info("Comando %s repetido, se descarta", cmd_id)  # QoS 1: puede llegar dos veces
            return
        self.state.done.append(cmd_id)
        self.state.save()
        if cmd not in COMMANDS:
            await self.ack(cmd_id, "failed", f"comando desconocido: {cmd}")
            return
        await self.remote_log("info", "cmd", f"recibido {cmd} ({cmd_id})")
        if cmd == "identify":
            log.info(">>> IDENTIFICAR: el LED parpadea 5 segundos <<<")
            await self.ack(cmd_id, "done", "LED parpadeando 5 s")
        elif cmd == "radar_reset":
            await self.ack(cmd_id, "in_progress", "reiniciando el radar", progress=0)
            self.crowd.clear()
            await asyncio.sleep(1)
            await self.ack(cmd_id, "done", "radar reiniciado")
        elif cmd == "reboot":
            await self.ack(cmd_id, "accepted", "reiniciando")
            self.state.pending = {"id": cmd_id, "cmd": "reboot"}
            self.state.save()
            self.request_reboot("reboot")
        elif cmd == "ota":
            self.start(self.ota(cmd_id, args))

    def start(self, coro: Awaitable[None]) -> None:
        task: asyncio.Task[None] = asyncio.ensure_future(coro)
        self.tasks.add(task)
        task.add_done_callback(self.tasks.discard)

    async def ota(self, cmd_id: str, args: dict[str, Any]) -> None:
        try:
            version, url, sha256, size = args["version"], args["url"], args["sha256"], int(args["size"])
        except (KeyError, TypeError, ValueError):
            await self.ack(cmd_id, "failed", "faltan datos de la actualización")
            return
        if self.state.pending is not None:
            await self.ack(cmd_id, "failed", "ya hay otra operación en curso")
            return
        await self.ack(cmd_id, "accepted", f"descargando {version}", progress=0)
        await self.remote_log("info", "ota", f"descargando {version} desde {url}")
        try:
            data = await self.fetch(url, size)
            # El nodo real escribe mientras descarga; acá la descarga es instantánea y la escritura se
            # simula para que el avance se vea en la página.
            for step in range(1, 6):
                await asyncio.sleep(self.flash_seconds / 5)
                await self.ack(cmd_id, "in_progress", "escribiendo en el otro slot", progress=step * 18)
            verify_image(data, size=size, sha256=sha256, device_type=self.bundle.device_type, version=version)
        except (OtaError, OSError) as exc:
            await self.remote_log("error", "ota", f"actualización a {version} cancelada: {exc}")
            await self.ack(cmd_id, "failed", str(exc))
            return
        await self.ack(cmd_id, "in_progress", "imagen verificada, reiniciando", progress=100)
        # Como el ESP32: se escribe la imagen en el otro slot, se marca para el próximo arranque y se
        # reinicia. Si la versión nueva no se confirma, el bootloader vuelve a la anterior.
        self.state.pending = {"id": cmd_id, "cmd": "ota", "phase": "trial", "prev": self.state.fw}
        self.state.fw = version
        self.state.save()
        self.request_reboot("ota")

    # Bucles periódicos -------------------------------------------------------------------------

    async def telemetry_loop(self) -> None:
        while True:
            # La gente simulada no tiene reflejos ni fantasmas: todos los que se ven son personas contadas.
            targets = [{**t, "counted": True} for t in self.crowd.step(TELEMETRY_PERIOD)]
            count = len(targets)
            now = time.time()
            await self.send("telemetry", {"ts": now, "count": count, "targets": targets})
            if count != self.count:
                event = {"ts": now, "seq": self.state.next_seq(), "type": "count_changed"}
                await self.send("events", {**event, "count": count, "prev": self.count}, qos=1)
                self.count = count
            if self.rng.random() < 1 / 900:
                await self.remote_log("warning", "radar", "trama con cierre inválido, descartada")
            await asyncio.sleep(TELEMETRY_PERIOD)

    async def diag_loop(self) -> None:
        while True:
            self.heap_min = max(150_000, self.heap_min - self.rng.randint(0, 200))
            await self.send(
                "diag",
                {
                    "fw": self.state.fw,
                    "uptime_s": round(time.monotonic() - self.boot_time),
                    "reset_reason": self.state.reset_reason,
                    "rssi": self.rng.randint(-62, -52),
                    "heap_min": self.heap_min,
                    "temp_c": round(self.temp_c + self.rng.uniform(-1.5, 1.5), 1),
                    "queue_len": 0,
                    "dropped": 0,
                },
                qos=1,
            )
            await asyncio.sleep(DIAG_PERIOD)

    async def command_loop(self, client: aiomqtt.Client) -> None:
        async for message in client.messages:
            await self.on_command(bytes(message.payload))  # type: ignore[arg-type]

    # Sesión ------------------------------------------------------------------------------------

    async def session(self) -> str:
        """Una conexión al broker, hasta que se pide reiniciar. Devuelve el motivo del reinicio."""
        will = aiomqtt.Will(
            self.topic("status"), json.dumps({"v": 1, "state": "offline", "reason": "conn_lost"}), 1, True
        )
        client = aiomqtt.Client(
            self.broker_host,
            self.bundle.broker_port,
            identifier=self.bundle.device_id,
            tls_context=tls_context(self.bundle, client_cert=True),
            will=will,
            keepalive=30,
            timeout=10,
        )
        async with client:
            self.client = client
            log.info("Conectado a %s:%d", self.broker_host, self.bundle.broker_port)
            await client.subscribe(self.topic("cmd"), qos=1)
            await self.after_connect()
            loops = [
                asyncio.ensure_future(self.telemetry_loop()),
                asyncio.ensure_future(self.diag_loop()),
                asyncio.ensure_future(self.command_loop(client)),
            ]
            waiter = asyncio.ensure_future(self.reboot_requested.wait())
            stopping = False
            try:
                done, _ = await asyncio.wait([*loops, waiter], return_when=asyncio.FIRST_COMPLETED)
                for task in done:
                    if task is not waiter:
                        task.result()  # propaga el error de conexión que cortó el bucle
                        raise aiomqtt.MqttError("el bucle terminó sin motivo")
            except asyncio.CancelledError:
                stopping = True  # Ctrl+C
                raise
            finally:
                for task in [*loops, waiter, *self.tasks]:
                    task.cancel()
                await asyncio.gather(*loops, waiter, *self.tasks, return_exceptions=True)
                if stopping:
                    # Al cerrar la conexión de forma ordenada el broker descarta el testamento, así que
                    # hay que avisar el apagado; si no, el dispositivo quedaría "en línea" en la página.
                    bye = self.send("status", {"state": "offline", "reason": "shutdown"}, qos=1, retain=True)
                    with contextlib.suppress(aiomqtt.MqttError, TimeoutError):
                        await asyncio.wait_for(bye, 3)
            reason = self.reboot_reason or "reboot"
            await self.send("status", {"state": "offline", "reason": reason}, qos=1, retain=True)
            self.client = None
            return reason

    async def run(self) -> None:
        self.boot("power_on")
        backoff = 1.0
        while True:
            try:
                reason = await self.session()
            except aiomqtt.MqttError as exc:
                self.client = None
                log.warning("Sin conexión con el broker (%s). Reintento en %.0f s", exc, backoff)
                await asyncio.sleep(backoff)
                backoff = min(backoff * 2, 30.0)
                continue
            backoff = 1.0
            log.info("Reiniciando (%s)...", reason)
            await asyncio.sleep(REBOOT_DELAY)
            self.boot("sw")


def https_fetcher(bundle: Bundle) -> Fetch:
    ctx = tls_context(bundle, client_cert=False)

    def download(url: str, size: int) -> bytes:
        if not url.startswith("https://"):
            raise OtaError("la URL de la imagen no es https")
        buf = io.BytesIO()
        with urllib.request.urlopen(url, context=ctx, timeout=30) as res:
            while chunk := res.read(16 * 1024):
                buf.write(chunk)
                if buf.tell() > size:
                    raise OtaError("la descarga es más grande que lo anunciado")
        return buf.getvalue()

    async def fetch(url: str, size: int) -> bytes:
        return await asyncio.to_thread(download, url, size)

    return fetch


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="python -m tools.virtual_device",
        description="Nodo de radar virtual que se conecta al servidor de la flota.",
    )
    parser.add_argument("--bundle", type=Path, required=True, help="el .zip que descargó la página")
    parser.add_argument("--host", help="broker a usar en vez del que trae el .zip")
    parser.add_argument("--fw", default="0.1.0", help="versión de firmware inicial (por defecto 0.1.0)")
    parser.add_argument("--fail-ota", action="store_true", help="la próxima versión no arranca bien")
    parser.add_argument(
        "--temp", type=float, default=41.0, help="temperatura del chip, °C (80 dispara alerta)"
    )
    parser.add_argument("--seed", type=int, help="semilla para repetir la misma simulación")
    parser.add_argument("--state-dir", type=Path, default=DEFAULT_STATE_DIR)
    parser.add_argument("-v", "--verbose", action="store_true")
    args = parser.parse_args(argv)

    logging.basicConfig(
        level=logging.DEBUG if args.verbose else logging.INFO,
        format="%(asctime)s %(levelname)-7s %(message)s",
        datefmt="%H:%M:%S",
    )
    bundle = load_bundle(args.bundle)
    state = State(args.state_dir / bundle.device_id / "state.json", initial_fw=args.fw)
    device = VirtualDevice(
        bundle,
        state,
        fetch=https_fetcher(bundle),
        fail_ota=args.fail_ota,
        temp_c=args.temp,
        seed=args.seed,
        broker_host=args.host,
    )
    log.info("Dispositivo %s (%s), firmware %s", bundle.device_id, bundle.name, state.fw)
    # aiomqtt necesita el bucle con selector; en Windows el de por defecto es otro.
    loop_factory = asyncio.SelectorEventLoop if sys.platform == "win32" else None
    with asyncio.Runner(loop_factory=loop_factory) as runner, contextlib.suppress(KeyboardInterrupt):
        runner.run(device.run())
    return 0
