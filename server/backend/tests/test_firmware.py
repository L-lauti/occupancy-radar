import hashlib

import pytest
from conftest import make_image

from occ_server.firmware import InvalidImage, parse_app_image


def test_reads_project_version_and_chip() -> None:
    data = make_image(project="radar-node", version="v0.3.1-2-gabc1234")
    image = parse_app_image(data)
    assert image.project == "radar-node"
    assert image.version == "v0.3.1-2-gabc1234"
    assert image.chip == "esp32c3"
    assert image.idf_version == "v5.5.7"
    assert image.built == "Dec 17 2026 12:00:00"
    assert image.size == len(data)
    assert image.sha256 == hashlib.sha256(data).hexdigest()
    assert image.elf_sha256 == bytes(range(32)).hex()


def test_unknown_chip_is_reported_as_hex() -> None:
    assert parse_app_image(make_image(chip_id=0x0042)).chip == "0x0042"


@pytest.mark.parametrize(
    ("data", "message"),
    [
        (b"\xe9" * 100, "demasiado chico"),
        (b"\x00" + make_image()[1:], "0xE9"),
        (make_image()[:32] + b"\x00" * 4 + make_image()[36:], "esp_app_desc_t"),
        (make_image(version=""), "versión"),
    ],
)
def test_rejects_invalid_images(data: bytes, message: str) -> None:
    with pytest.raises(InvalidImage, match=message):
        parse_app_image(data)
