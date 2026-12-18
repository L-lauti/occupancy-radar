"""API HTTPS y página web para gestionar la flota.

    uvicorn occ_server.api:create_app --factory --host 0.0.0.0 --port 8443 \
        --ssl-certfile /pki/web.crt --ssl-keyfile /pki/web.key
"""

from __future__ import annotations

import hashlib
import logging
import os
import re
import time
from collections.abc import AsyncIterator, Callable
from contextlib import asynccontextmanager
from pathlib import Path
from typing import Annotated, Any

import aiomqtt
import redis.asyncio as aioredis
from fastapi import APIRouter, Depends, FastAPI, HTTPException, Query, Request, Response, UploadFile
from fastapi.responses import FileResponse, StreamingResponse
from fastapi.staticfiles import StaticFiles
from pydantic import BaseModel, Field
from starlette.middleware.sessions import SessionMiddleware

from . import auth, config, firmware, fleet, mqtt, store

log = logging.getLogger("occ_server.api")

STATIC_DIR = Path(__file__).parent / "static"
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
# Tamaño de un slot OTA de la tabla de particiones del nodo (ver ADR 0002).
MAX_FIRMWARE = 0x1C0000
# `crash` solo lo anuncia un firmware de pruebas (RADAR_NODE_TEST_CRASH): _send() lo rechaza si el
# dispositivo no lo anuncia.
SIMPLE_COMMANDS = ("reboot", "identify", "radar_reset", "crash")
LOGIN_MAX_FAILURES = 10
LOGIN_WINDOW = 15 * 60
SESSION_MAX_AGE = 12 * 3600

CSP = (
    "default-src 'self'; img-src 'self' data:; style-src 'self'; script-src 'self'; "
    "connect-src 'self'; frame-ancestors 'none'; base-uri 'none'; form-action 'self'"
)


class Credentials(BaseModel):
    username: str = Field(max_length=64)
    password: str = Field(max_length=256)


class SetupIn(Credentials):
    code: str = Field(max_length=32)


class DeviceIn(BaseModel):
    name: str = Field(max_length=64)
    type: str = Field(default=fleet.DEFAULT_TYPE, max_length=32)
    id: str | None = Field(default=None, max_length=32)


class CommandIn(BaseModel):
    cmd: str = Field(max_length=32)


class OtaIn(BaseModel):
    sha256: str = Field(max_length=64)


def _redis(request: Request) -> store.Redis:
    return request.app.state.redis


def _credential_tag(password_hash: str) -> str:
    # Huella de la contraseña guardada. Si se cambia la contraseña o se borra el usuario, las sesiones
    # abiertas dejan de valer. La cookie va firmada pero no cifrada: por eso lleva la huella y no el hash.
    return hashlib.sha256(password_hash.encode()).hexdigest()[:16]


async def _session_user(request: Request, r: store.Redis) -> str | None:
    user = request.session.get("user")
    if not user:
        return None
    stored = await store.get_user_hash(r, user)
    if stored is None or request.session.get("tag") != _credential_tag(stored):
        request.session.clear()
        return None
    return user


async def current_user(request: Request) -> str:
    user = await _session_user(request, _redis(request))
    if not user:
        raise HTTPException(401, "Iniciá sesión.")
    return user


def require_custom_header(request: Request) -> None:
    # Un formulario de otro sitio no puede mandar este encabezado sin pasar por CORS, que acá está
    # cerrado. Junto con la cookie SameSite=Strict, frena los pedidos cruzados (CSRF).
    if request.method not in ("GET", "HEAD") and request.headers.get("x-requested-with") != "occ":
        raise HTTPException(403, "Falta el encabezado X-Requested-With.")


RedisDep = Annotated[store.Redis, Depends(_redis)]
UserDep = Annotated[str, Depends(current_user)]


def _start_session(request: Request, username: str, password_hash: str) -> None:
    request.session.clear()
    request.session["user"] = username
    request.session["tag"] = _credential_tag(password_hash)
    request.session["since"] = int(time.time())


async def _device_or_404(r: store.Redis, device_id: str) -> dict[str, Any]:
    dev = await store.get_device(r, device_id)
    if dev is None:
        raise HTTPException(404, "No existe ese dispositivo.")
    return dev


def _client_ip(request: Request) -> str:
    return request.client.host if request.client else "desconocido"


def build_api(settings: config.Settings) -> APIRouter:
    api = APIRouter(prefix="/api", dependencies=[Depends(require_custom_header)])

    # --- sesión -----------------------------------------------------------------------------------

    @api.get("/session")
    async def session(request: Request, r: RedisDep) -> dict[str, Any]:
        return {
            "user": await _session_user(request, r),
            "setup_required": not await store.has_users(r),
        }

    @api.post("/login")
    async def login(body: Credentials, request: Request, r: RedisDep) -> dict[str, str]:
        fail_key = f"login_fail:{_client_ip(request)}"
        if int(await r.get(fail_key) or 0) >= LOGIN_MAX_FAILURES:
            raise HTTPException(429, "Demasiados intentos fallidos. Probá de nuevo en 15 minutos.")
        stored = await store.get_user_hash(r, body.username)
        ok = auth.verify_password(body.password, stored or auth.DUMMY_HASH) and stored is not None
        if not ok:
            await r.incr(fail_key)
            await r.expire(fail_key, LOGIN_WINDOW)
            raise HTTPException(401, "Usuario o contraseña incorrectos.")
        await r.delete(fail_key)
        _start_session(request, body.username, stored)
        return {"user": body.username}

    @api.post("/logout")
    async def logout(request: Request) -> dict[str, bool]:
        request.session.clear()
        return {"ok": True}

    @api.post("/setup")
    async def setup(body: SetupIn, request: Request, r: RedisDep) -> dict[str, str]:
        if await store.has_users(r):
            raise HTTPException(409, "Ya hay un usuario creado.")
        fail_key = f"setup_fail:{_client_ip(request)}"
        if int(await r.get(fail_key) or 0) >= LOGIN_MAX_FAILURES:
            raise HTTPException(429, "Demasiados intentos fallidos. Probá de nuevo en 15 minutos.")
        if not auth.code_matches(body.code, await r.get("setup_code")):
            await r.incr(fail_key)
            await r.expire(fail_key, LOGIN_WINDOW)
            raise HTTPException(403, "El código no es válido. Está en el log del servicio api.")
        if not auth.USERNAME_RE.match(body.username):
            raise HTTPException(422, "El usuario tiene que tener de 3 a 32 letras, números, '.', '_' o '-'.")
        if len(body.password) < auth.MIN_PASSWORD:
            raise HTTPException(
                422, f"La contraseña tiene que tener al menos {auth.MIN_PASSWORD} caracteres."
            )
        password_hash = auth.hash_password(body.password)
        if not await store.create_user(r, body.username, password_hash):
            raise HTTPException(409, "Ese usuario ya existe.")
        await r.delete("setup_code", fail_key)
        log.info("Se creó el primer usuario: %s", body.username)
        _start_session(request, body.username, password_hash)
        return {"user": body.username}

    # --- dispositivos -----------------------------------------------------------------------------

    @api.get("/devices")
    async def devices(user: UserDep, r: RedisDep) -> list[dict[str, Any]]:
        return await store.list_devices(r)

    @api.post("/devices")
    async def add_device(body: DeviceIn, user: UserDep, r: RedisDep) -> Response:
        try:
            device_id, bundle = await fleet.enroll(
                r, settings, name=body.name, device_type=body.type, device_id=body.id or None
            )
        except fleet.DeviceExists as exc:
            raise HTTPException(409, str(exc)) from exc
        except fleet.EnrollError as exc:
            raise HTTPException(422, str(exc)) from exc
        log.info("%s dio de alta el dispositivo %s", user, device_id)
        await store.add_alert(
            r, device_id, "info", f"{user} dio de alta {device_id} ({body.name.strip()}).", time.time()
        )
        return Response(
            bundle,
            media_type="application/zip",
            headers={
                "Content-Disposition": f'attachment; filename="{device_id}.zip"',
                "X-Device-Id": device_id,
                "Cache-Control": "no-store",
            },
        )

    @api.get("/devices/{device_id}")
    async def device(device_id: str, user: UserDep, r: RedisDep) -> dict[str, Any]:
        return await _device_or_404(r, device_id)

    @api.delete("/devices/{device_id}")
    async def remove_device(device_id: str, request: Request, user: UserDep, r: RedisDep) -> dict[str, bool]:
        await _device_or_404(r, device_id)
        await fleet.remove(r, request.app.state.publisher, device_id, by=user)
        return {"ok": True}

    @api.get("/devices/{device_id}/events")
    async def events(
        device_id: str, user: UserDep, r: RedisDep, limit: Annotated[int, Query(ge=1, le=500)] = 100
    ) -> list[dict[str, Any]]:
        return await store.stream_tail(r, f"events:{device_id}", limit)

    @api.get("/devices/{device_id}/logs")
    async def logs(
        device_id: str, user: UserDep, r: RedisDep, limit: Annotated[int, Query(ge=1, le=500)] = 200
    ) -> list[dict[str, Any]]:
        return await store.stream_tail(r, f"logs:{device_id}", limit)

    @api.get("/devices/{device_id}/commands")
    async def commands(device_id: str, user: UserDep, r: RedisDep) -> list[dict[str, Any]]:
        return await store.list_commands(r, device_id)

    @api.delete("/devices/{device_id}/commands")
    async def clear_commands(device_id: str, user: UserDep, r: RedisDep) -> dict[str, Any]:
        await _device_or_404(r, device_id)
        now = time.time()
        deleted, kept = await store.clear_commands(r, device_id, now)
        if deleted:
            log.info("%s borró el historial de comandos de %s (%d)", user, device_id, deleted)
            amount = "1 comando" if deleted == 1 else f"{deleted} comandos"
            await store.add_alert(
                r, device_id, "info", f"{user} borró el historial de comandos de {device_id} ({amount}).", now
            )
        await store.publish_live(r, "commands", device_id, kept)
        return {"deleted": deleted, "kept": kept}

    @api.get("/devices/{device_id}/coredumps")
    async def coredumps(device_id: str, user: UserDep, r: RedisDep) -> list[dict[str, Any]]:
        await _device_or_404(r, device_id)
        return await store.list_coredumps(r, device_id)

    @api.get("/devices/{device_id}/coredumps/{sha256}")
    async def coredump_file(device_id: str, sha256: str, user: UserDep, r: RedisDep) -> Response:
        found = await store.get_coredump(r, device_id, sha256) if SHA256_RE.match(sha256) else None
        if found is None:
            raise HTTPException(404, "No existe ese core dump.")
        meta, data = found
        day = time.strftime("%Y%m%d-%H%M%S", time.gmtime(meta["rx"]))
        version = re.sub(r"[^0-9A-Za-z.-]", "_", meta.get("fw") or "desconocida")
        name = f"{device_id}-coredump-{version}-{day}.bin"
        return Response(
            data,
            media_type="application/octet-stream",
            headers={"Content-Disposition": f'attachment; filename="{name}"'},
        )

    @api.delete("/devices/{device_id}/coredumps/{sha256}")
    async def coredump_delete(device_id: str, sha256: str, user: UserDep, r: RedisDep) -> dict[str, bool]:
        if not SHA256_RE.match(sha256) or not await store.delete_coredump(r, device_id, sha256):
            raise HTTPException(404, "No existe ese core dump.")
        log.info("%s borró el core dump %s de %s", user, sha256[:12], device_id)
        await store.publish_live(r, "coredumps", device_id, await store.list_coredumps(r, device_id))
        return {"ok": True}

    async def _send(
        request: Request, r: store.Redis, dev: dict[str, Any], cmd: str, args: dict[str, Any], user: str
    ) -> dict[str, Any]:
        if dev.get("state") != "online":
            raise HTTPException(409, "El dispositivo no está conectado.")
        if not store.is_responsive(dev, time.time()):
            raise HTTPException(409, "El dispositivo no manda nada hace más de un minuto y medio.")
        if cmd not in dev.get("cmds", []):
            raise HTTPException(409, f"El dispositivo no anuncia el comando {cmd}.")
        rec = await store.create_command(r, dev["id"], cmd, args, user, time.time())
        message = {"v": 1, "id": rec["id"], "cmd": cmd, "args": args}
        try:
            await request.app.state.publisher.publish(mqtt.topic(dev["id"], "cmd"), message, qos=1)
        except aiomqtt.MqttError as exc:
            await store.update_command(
                r, rec["id"], dev["id"], "failed", None, "no se pudo publicar", time.time()
            )
            raise HTTPException(503, "No se pudo hablar con el broker MQTT.") from exc
        log.info("%s mandó %s a %s (%s)", user, cmd, dev["id"], rec["id"])
        await store.publish_live(r, "command", dev["id"], rec)
        return rec

    @api.post("/devices/{device_id}/commands")
    async def send_command(
        device_id: str, body: CommandIn, request: Request, user: UserDep, r: RedisDep
    ) -> dict[str, Any]:
        if body.cmd not in SIMPLE_COMMANDS:
            raise HTTPException(422, f"Comando desconocido. Opciones: {', '.join(SIMPLE_COMMANDS)}.")
        dev = await _device_or_404(r, device_id)
        return await _send(request, r, dev, body.cmd, {}, user)

    @api.post("/devices/{device_id}/ota")
    async def start_ota(
        device_id: str, body: OtaIn, request: Request, user: UserDep, r: RedisDep
    ) -> dict[str, Any]:
        dev = await _device_or_404(r, device_id)
        fw = await store.get_firmware(r, body.sha256)
        if fw is None:
            raise HTTPException(404, "No existe ese firmware.")
        if fw["project"] != dev.get("type"):
            raise HTTPException(
                409, f"Ese firmware es del proyecto {fw['project']} y el dispositivo es {dev.get('type')}."
            )
        hw = dev.get("hw") or ""
        if hw.startswith("esp32") and hw != fw["chip"]:
            raise HTTPException(409, f"Ese firmware es para {fw['chip']} y el dispositivo es {hw}.")
        if fw["version"] == dev.get("fw"):
            raise HTTPException(409, f"El dispositivo ya tiene la versión {fw['version']}.")
        args = {
            "version": fw["version"],
            "url": settings.firmware_url(fw["sha256"]),
            "sha256": fw["sha256"],
            "size": fw["size"],
        }
        return await _send(request, r, dev, "ota", args, user)

    # --- firmware ---------------------------------------------------------------------------------

    @api.get("/firmware")
    async def firmware_list(user: UserDep, r: RedisDep) -> list[dict[str, Any]]:
        items = await store.list_firmware(r)
        for rec in items:
            # Las imágenes subidas antes de la fase 4 no tienen guardado el sha256 del ELF.
            path = settings.firmware_dir / f"{rec['sha256']}.bin"
            if "elf_sha256" not in rec and path.is_file():
                with path.open("rb") as f:
                    rec["elf_sha256"] = firmware.elf_sha256(f.read(firmware.APP_DESC_OFFSET + 256))
                await store.save_firmware(r, rec)
        return items

    @api.post("/firmware")
    async def firmware_upload(file: UploadFile, user: UserDep, r: RedisDep) -> dict[str, Any]:
        data = await file.read(MAX_FIRMWARE + 1)
        if len(data) > MAX_FIRMWARE:
            raise HTTPException(413, f"La imagen supera el slot OTA ({MAX_FIRMWARE // 1024} KB).")
        try:
            image = firmware.parse_app_image(data)
        except firmware.InvalidImage as exc:
            raise HTTPException(422, str(exc)) from exc
        if await store.get_firmware(r, image.sha256):
            raise HTTPException(409, "Ese firmware ya está subido.")
        settings.firmware_dir.mkdir(parents=True, exist_ok=True)
        path = settings.firmware_dir / f"{image.sha256}.bin"
        tmp = path.with_suffix(".tmp")
        tmp.write_bytes(data)
        os.replace(tmp, path)
        rec = {
            **image.as_dict(),
            "filename": Path(file.filename or "firmware.bin").name[:100],
            "uploaded_at": time.time(),
            "uploaded_by": user,
        }
        await store.save_firmware(r, rec)
        log.info("%s subió el firmware %s %s (%s)", user, image.project, image.version, image.sha256[:12])
        return rec

    @api.delete("/firmware/{sha256}")
    async def firmware_delete(sha256: str, user: UserDep, r: RedisDep) -> dict[str, bool]:
        if not SHA256_RE.match(sha256) or await store.get_firmware(r, sha256) is None:
            raise HTTPException(404, "No existe ese firmware.")
        await store.delete_firmware(r, sha256)
        (settings.firmware_dir / f"{sha256}.bin").unlink(missing_ok=True)
        return {"ok": True}

    # --- alertas y datos en vivo ------------------------------------------------------------------

    @api.get("/alerts")
    async def alerts(
        user: UserDep, r: RedisDep, limit: Annotated[int, Query(ge=1, le=500)] = 100
    ) -> list[dict[str, Any]]:
        return await store.stream_tail(r, "alerts", limit)

    @api.get("/live")
    async def live(request: Request, user: UserDep, r: RedisDep) -> StreamingResponse:
        async def stream() -> AsyncIterator[str]:
            pubsub = r.pubsub()
            await pubsub.subscribe(store.LIVE_CHANNEL)
            try:
                yield "retry: 3000\n\n"
                last = time.monotonic()
                while not await request.is_disconnected():
                    msg = await pubsub.get_message(ignore_subscribe_messages=True, timeout=1.0)
                    if msg is not None:
                        yield f"data: {msg['data']}\n\n"
                        last = time.monotonic()
                    elif time.monotonic() - last > 15:
                        yield ": sigo acá\n\n"
                        last = time.monotonic()
            finally:
                await pubsub.unsubscribe(store.LIVE_CHANNEL)
                await pubsub.aclose()

        return StreamingResponse(
            stream(), media_type="text/event-stream", headers={"Cache-Control": "no-store"}
        )

    return api


def _read_session_secret(settings: config.Settings) -> str:
    return (settings.pki_dir / "session.key").read_text().strip()


def create_app(
    settings: config.Settings | None = None,
    *,
    redis_factory: Callable[[], store.Redis] | None = None,
    publisher: mqtt.MessagePublisher | None = None,
    session_secret: str | None = None,
    https_only: bool = True,
) -> FastAPI:
    settings = settings or config.load()
    if not logging.getLogger().handlers:
        logging.basicConfig(level=logging.INFO, format="%(levelname)s %(name)s: %(message)s")

    def default_redis() -> store.Redis:
        return aioredis.from_url(settings.redis_url, decode_responses=True)

    @asynccontextmanager
    async def lifespan(app: FastAPI) -> AsyncIterator[None]:
        r = (redis_factory or default_redis)()
        app.state.redis = r
        app.state.publisher = publisher or mqtt.Publisher(settings)
        if not await store.has_users(r):
            code = auth.new_setup_code()
            await r.set("setup_code", auth.hash_code(code))
            log.warning(
                "Todavía no hay usuarios. Entrá a https://%s/ y creá el primero con el código %s",
                settings.public_host,
                code,
            )
        yield
        await r.aclose()

    app = FastAPI(title="occupancy-radar", lifespan=lifespan, docs_url=None, redoc_url=None, openapi_url=None)
    app.add_middleware(
        SessionMiddleware,
        secret_key=session_secret or _read_session_secret(settings),
        session_cookie="occ_session",
        max_age=SESSION_MAX_AGE,
        same_site="strict",
        https_only=https_only,
    )

    @app.middleware("http")
    async def security_headers(request: Request, call_next: Callable[..., Any]) -> Response:
        response: Response = await call_next(request)
        response.headers.setdefault("Content-Security-Policy", CSP)
        response.headers.setdefault("X-Content-Type-Options", "nosniff")
        response.headers.setdefault("Referrer-Policy", "no-referrer")
        if request.url.path.startswith("/api/"):
            response.headers.setdefault("Cache-Control", "no-store")
        return response

    app.include_router(build_api(settings))

    @app.get("/fw/{sha256}.bin", include_in_schema=False)
    async def firmware_file(sha256: str) -> FileResponse:
        # Sin sesión: la descargan los dispositivos. La integridad la garantiza el sha256 que viaja
        # en el comando por MQTT con TLS mutuo, y la autenticidad, la firma que verifica el nodo.
        path = settings.firmware_dir / f"{sha256}.bin"
        if not SHA256_RE.match(sha256) or not path.is_file():
            raise HTTPException(404, "No existe ese firmware.")
        return FileResponse(path, media_type="application/octet-stream")

    @app.get("/healthz", include_in_schema=False)
    async def healthz(request: Request) -> dict[str, bool]:
        await request.app.state.redis.ping()
        return {"ok": True}

    @app.get("/", include_in_schema=False)
    async def index() -> FileResponse:
        return FileResponse(STATIC_DIR / "index.html", headers={"Cache-Control": "no-cache"})

    app.mount("/static", StaticFiles(directory=STATIC_DIR), name="static")
    return app
