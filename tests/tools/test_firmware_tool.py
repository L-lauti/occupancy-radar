import hashlib
import json
import subprocess
from pathlib import Path

import pytest

from tools.firmware import firmware as fw
from tools.virtual_device.image import build_image

PARTITIONS = Path(__file__).resolve().parents[2] / "firmware" / "radar-node" / "partitions.csv"
FLASHER_ARGS = {
    "write_flash_args": ["--flash_mode", "dio", "--flash_size", "keep", "--flash_freq", "80m"],
    "flash_files": {
        "0x0": "bootloader/bootloader.bin",
        "0x20000": "radar-node.bin",
        "0x8000": "partition_table/partition-table.bin",
        "0x15000": "ota_data_initial.bin",
    },
    "app": {"offset": "0x20000", "file": "radar-node.bin", "encrypted": "false"},
    "extra_esptool_args": {"after": "hard_reset", "before": "default_reset", "stub": True, "chip": "esp32c3"},
}


class Tools:
    """Corre espsecure de verdad y simula esptool (no hay placa)."""

    def __init__(self):
        self.calls: list[list[str]] = []

    def __call__(self, args, **kwargs):
        self.calls.append(list(args))
        if args[2] == "esptool":
            return subprocess.CompletedProcess(args, 0, "esptool v5.7.0\nHash of data verified.\n", "")
        return subprocess.run(args, **kwargs)

    def commands(self) -> list[str]:
        return [f"{c[2]} {c[3]}" for c in self.calls]


class Refuse:
    """Falla si se llama: para verificar que no se corre ninguna herramienta."""

    def __call__(self, args, **kwargs):
        raise AssertionError(f"no debería correr {args}")


@pytest.fixture(scope="module")
def key(tmp_path_factory) -> Path:
    path = tmp_path_factory.mktemp("clave") / "signing_key.pem"
    fw.keygen(subprocess.run, path)
    return path


@pytest.fixture
def build_dir(tmp_path) -> Path:
    build = tmp_path / "build"
    for name in ("bootloader/bootloader.bin", "partition_table/partition-table.bin", "ota_data_initial.bin"):
        (build / name).parent.mkdir(parents=True, exist_ok=True)
        (build / name).write_bytes(b"\x00" * 16)
    (build / "radar-node.bin").write_bytes(build_image(version="0.3.0", size=200_000))
    (build / "flasher_args.json").write_text(json.dumps(FLASHER_ARGS), encoding="utf-8")
    return build


def test_keygen_creates_a_key_and_never_overwrites_it(key):
    assert "PRIVATE KEY" in key.read_text(encoding="ascii")
    before = key.read_bytes()
    with pytest.raises(fw.FirmwareError, match="ya existe"):
        fw.keygen(Refuse(), key)
    assert key.read_bytes() == before


def test_the_key_never_goes_inside_the_repo(tmp_path):
    inside = fw.REPO_ROOT / "tools" / "firmware" / "out" / "signing_key.pem"
    with pytest.raises(fw.FirmwareError, match="dentro del repositorio"):
        fw.keygen(Refuse(), inside)
    assert not inside.exists()
    with pytest.raises(fw.FirmwareError, match="dentro del repositorio"):
        fw.sign(Refuse(), inside, tmp_path / "x.bin", tmp_path / "y.bin", PARTITIONS)


def test_sign_signs_verifies_and_describes_the_image(key, build_dir):
    tools = Tools()
    unsigned = build_dir / "radar-node.bin"
    image = fw.sign(tools, key, unsigned, fw.signed_path(unsigned), PARTITIONS)

    assert image.path == build_dir / "radar-node-signed.bin"
    data = image.path.read_bytes()
    assert (image.project, image.version, image.chip) == ("radar-node", "0.3.0", "esp32c3")
    assert image.size == len(data) and image.size % 4096 == 0 and image.size > 200_000
    assert image.sha256 == hashlib.sha256(data).hexdigest()
    assert len(image.key_digest) == 64
    # 200000 bytes no son sectores enteros: no puede tener firma y no hace falta preguntarle a espsecure.
    assert tools.commands() == [
        "espsecure sign-data",
        "espsecure verify-signature",
        "espsecure signature-info-v2",
    ]
    # La imagen sin firmar no se toca.
    assert unsigned.read_bytes() == build_image(version="0.3.0", size=200_000)


def test_sign_checks_a_sector_aligned_image_for_a_previous_signature(key, tmp_path):
    # El build real sale alineado a 64 KB, así que primero se mira si ya tiene un bloque de firma.
    unsigned = tmp_path / "radar-node.bin"
    unsigned.write_bytes(build_image(version="0.3.0", size=48 * 4096))
    tools = Tools()
    image = fw.sign(tools, key, unsigned, fw.signed_path(unsigned), PARTITIONS)
    assert tools.commands() == [
        "espsecure signature-info-v2",
        "espsecure sign-data",
        "espsecure verify-signature",
        "espsecure signature-info-v2",
    ]
    assert image.size == 49 * 4096  # un sector más, con la firma


def test_sign_refuses_an_image_that_is_already_signed(key, build_dir):
    unsigned = build_dir / "radar-node.bin"
    signed = fw.sign(subprocess.run, key, unsigned, fw.signed_path(unsigned), PARTITIONS).path
    with pytest.raises(fw.FirmwareError, match="ya está firmada"):
        fw.sign(subprocess.run, key, signed, build_dir / "otra.bin", PARTITIONS)


def test_sign_errors(key, build_dir, tmp_path):
    unsigned = build_dir / "radar-node.bin"
    with pytest.raises(fw.FirmwareError, match="keygen"):
        fw.sign(Refuse(), tmp_path / "no-existe.pem", unsigned, tmp_path / "out.bin", PARTITIONS)
    with pytest.raises(fw.FirmwareError, match=r"idf\.py"):
        fw.sign(Refuse(), key, tmp_path / "no-existe.bin", tmp_path / "out.bin", PARTITIONS)

    not_an_app = tmp_path / "datos.bin"
    not_an_app.write_bytes(b"\x00" * 8192)
    with pytest.raises(fw.FirmwareError, match="no es una imagen de app"):
        fw.sign(Refuse(), key, not_an_app, tmp_path / "out.bin", PARTITIONS)

    small_slots = tmp_path / "partitions.csv"
    small_slots.write_text("ota_0, app, ota_0, 0x20000, 0x30000,\nota_1, app, ota_1, , 0x30000,\n")
    with pytest.raises(fw.FirmwareError, match="el slot OTA tiene"):
        fw.sign(subprocess.run, key, unsigned, tmp_path / "out.bin", small_slots)


def test_flash_writes_the_signed_app_with_the_build_files(key, build_dir):
    unsigned = build_dir / "radar-node.bin"
    signed = fw.sign(subprocess.run, key, unsigned, fw.signed_path(unsigned), PARTITIONS).path
    tools = Tools()
    digest = fw.flash(tools, "COM5", signed, build_dir, key)

    assert len(digest) == 64
    esptool = tools.calls[-1]
    assert esptool[2:] == [
        "esptool",
        "--chip",
        "esp32c3",
        "--port",
        "COM5",
        "--before",
        "default-reset",
        "--after",
        "hard-reset",
        "write-flash",
        "--flash-mode",
        "dio",
        "--flash-size",
        "keep",
        "--flash-freq",
        "80m",
        "0x0",
        str(build_dir / "bootloader/bootloader.bin"),
        "0x8000",
        str(build_dir / "partition_table/partition-table.bin"),
        "0x15000",
        str(build_dir / "ota_data_initial.bin"),
        "0x20000",
        str(signed),
    ]
    # Antes de grabar verifica la firma, también con la clave si se la pasa.
    assert [f"{c[2]} {c[3]}" for c in tools.calls[:-1]] == [
        "espsecure signature-info-v2",
        "espsecure verify-signature",
    ]


def test_flash_refuses_an_unsigned_app(build_dir):
    tools = Tools()
    with pytest.raises(fw.FirmwareError, match="no está firmada"):
        fw.flash(tools, "COM5", build_dir / "radar-node.bin", build_dir, None)
    assert not any(c[2] == "esptool" for c in tools.calls)


def test_flash_refuses_a_key_that_did_not_sign_the_image(key, build_dir, tmp_path):
    unsigned = build_dir / "radar-node.bin"
    signed = fw.sign(subprocess.run, key, unsigned, fw.signed_path(unsigned), PARTITIONS).path
    other = fw.keygen(subprocess.run, tmp_path / "otra" / "signing_key.pem")
    tools = Tools()
    with pytest.raises(fw.FirmwareError, match="verificar la firma con la clave"):
        fw.flash(tools, "COM5", signed, build_dir, other)
    assert not any(c[2] == "esptool" for c in tools.calls)


def test_flash_args_errors(build_dir, tmp_path):
    signed = tmp_path / "signed.bin"
    signed.write_bytes(b"")
    (build_dir / "ota_data_initial.bin").unlink()
    with pytest.raises(fw.FirmwareError, match=r"falta .*ota_data_initial\.bin"):
        fw.flash_args(build_dir, signed, "COM5")

    (build_dir / "flasher_args.json").write_text("{", encoding="utf-8")
    with pytest.raises(fw.FirmwareError, match=r"flasher_args\.json"):
        fw.flash_args(build_dir, signed, "COM5")

    other_chip = dict(FLASHER_ARGS, extra_esptool_args={"chip": "esp32"})
    (build_dir / "flasher_args.json").write_text(json.dumps(other_chip), encoding="utf-8")
    with pytest.raises(fw.FirmwareError, match="esp32, no para esp32c3"):
        fw.flash_args(build_dir, signed, "COM5")


def test_main_sign_prints_what_the_page_needs(key, tmp_path, capsys):
    unsigned = tmp_path / "radar-node.bin"
    unsigned.write_bytes(build_image(version="0.3.0-dirty", size=100_000))
    code = fw.main(["sign", "--key", str(key), "--bin", str(unsigned)], run=subprocess.run)
    out, err = capsys.readouterr()
    assert code == 0
    signed = tmp_path / "radar-node-signed.bin"
    assert f"sha256    {hashlib.sha256(signed.read_bytes()).hexdigest()}" in out
    assert "versión   0.3.0-dirty" in out
    assert "-dirty" in err


def test_main_reports_errors_without_a_traceback(tmp_path, capsys):
    code = fw.main(["sign", "--key", str(tmp_path / "no-existe.pem")], run=Refuse())
    assert code == 1
    assert capsys.readouterr().err.startswith("error: no existe la clave")
