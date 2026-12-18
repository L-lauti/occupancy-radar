from typing import Any

import aiomqtt
from conftest import FakePublisher
from fakeredis import FakeAsyncRedis

from occ_server import config, fleet, store


class BrokerDown:
    async def publish(
        self, topic: str, payload: dict[str, Any] | None, *, qos: int = 1, retain: bool = False
    ) -> None:
        raise aiomqtt.MqttError("sin conexión")


async def test_remove_from_the_command_line(r: FakeAsyncRedis, settings: config.Settings) -> None:
    device_id, _ = await fleet.enroll(r, settings, name="Banco de pruebas")
    publisher = FakePublisher()
    await fleet.remove(r, publisher, device_id)
    assert not await store.is_registered(r, device_id)
    assert publisher.sent == [
        {"topic": f"occ/v1/{device_id}/status", "payload": None, "qos": 1, "retain": True}
    ]
    alerts = await store.stream_tail(r, "alerts", 1)
    assert alerts[0]["message"] == f"Se dio de baja {device_id} desde la línea de comandos."


async def test_remove_works_with_the_broker_down(r: FakeAsyncRedis, settings: config.Settings) -> None:
    device_id, _ = await fleet.enroll(r, settings, name="Banco de pruebas")
    await fleet.remove(r, BrokerDown(), device_id, by="lauti")
    assert not await store.is_registered(r, device_id)
    alerts = await store.stream_tail(r, "alerts", 1)
    assert alerts[0]["message"] == f"lauti dio de baja {device_id}."
