"""Chequeos sobre la tabla de particiones de radar-node.

Una vez que hay dispositivos en campo, la tabla no se puede cambiar por OTA,
así que sus invariantes se prueban aquí en lugar de descubrirlas en un dispositivo.
"""

from pathlib import Path

import pytest

from tools.ci.check_app_size import Partition, parse_partitions

REPO_ROOT = Path(__file__).resolve().parents[2]
TABLE = REPO_ROOT / "firmware" / "radar-node" / "partitions.csv"
FLASH_SIZE = 4 * 1024 * 1024
TABLE_END = 0x9000  # bootloader en 0x0, tabla de particiones en 0x8000 (un sector de 4 KB)
APP_ALIGNMENT = 0x10000
DATA_ALIGNMENT = 0x1000


@pytest.fixture(scope="module")
def partitions() -> list[Partition]:
    return parse_partitions(TABLE.read_text(encoding="utf-8"))


def test_every_partition_has_an_explicit_offset(partitions):
    assert all(p.offset is not None for p in partitions)


def test_partitions_are_contiguous_and_fill_the_flash(partitions):
    cursor = TABLE_END
    for p in sorted(partitions, key=lambda p: p.offset):
        assert p.offset == cursor, f"hueco o superposición antes de '{p.name}'"
        cursor = p.offset + p.size
    assert cursor == FLASH_SIZE


def test_alignment(partitions):
    for p in partitions:
        alignment = APP_ALIGNMENT if p.is_app else DATA_ALIGNMENT
        assert p.offset % alignment == 0, f"el offset de '{p.name}' no está alineado"
        assert p.size % DATA_ALIGNMENT == 0, f"el tamaño de '{p.name}' no es múltiplo de 4 KB"


def test_two_equal_ota_slots_and_no_factory(partitions):
    apps = {p.subtype: p for p in partitions if p.is_app}
    assert set(apps) == {"ota_0", "ota_1"}
    assert apps["ota_0"].size == apps["ota_1"].size


def test_required_data_partitions(partitions):
    by_name = {p.name: p for p in partitions}
    expected = {
        "nvs": "nvs",
        "otadata": "ota",
        "phy_init": "phy",
        "nvs_keys": "nvs_keys",
        "certs": "nvs",
        "coredump": "coredump",
        "eventq": "littlefs",
    }
    for name, subtype in expected.items():
        assert name in by_name, f"falta la partición '{name}'"
        assert by_name[name].subtype == subtype


def test_nvs_partitions_meet_the_read_write_minimum(partitions):
    # ESP-IDF exige al menos 0x3000 para una partición NVS de lectura y escritura.
    for p in partitions:
        if p.subtype == "nvs":
            assert p.size >= 0x3000, f"'{p.name}' es demasiado chica para un NVS de lectura y escritura"
