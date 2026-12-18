import json
import subprocess
import zipfile
from pathlib import Path

import pytest

from occ_server.pki import create_ca, device_bundle
from tools.provision import provision as p

PARTITIONS = Path(__file__).resolve().parents[2] / "firmware" / "radar-node" / "partitions.csv"
CERTS_OFFSET = 0x19000
CERTS_SIZE = 0x7000
MAC_OUTPUT = (
    "esptool v5.7.0\nConnected to ESP32-C3 on COM5:\nMAC:                24:58:7c:a1:b2:c3\nBASE MAC: x\n"
)


@pytest.fixture(scope="module")
def bundle_bytes() -> bytes:
    ca_key, ca_cert = create_ca()
    data, _ = device_bundle(
        ca_key,
        ca_cert,
        "occ-a1b2c3",
        name="Sala de espera, planta baja",
        device_type="radar-node",
        broker_host="192.168.1.25",
        broker_port=8883,
    )
    return data


@pytest.fixture
def bundle_zip(tmp_path, bundle_bytes) -> Path:
    path = tmp_path / "occ-a1b2c3.zip"
    path.write_bytes(bundle_bytes)
    return path


def rewrite_zip(src: Path, dst: Path, *, drop: str | None = None, **replace: str | bytes) -> Path:
    with zipfile.ZipFile(src) as zin, zipfile.ZipFile(dst, "w") as zout:
        for item in zin.infolist():
            if item.filename == drop:
                continue
            zout.writestr(item.filename, replace.get(item.filename.replace(".", "_"), zin.read(item)))
    return dst


class FakeTools:
    """Corre el generador de NVS de verdad y simula esptool."""

    def __init__(self, mac_output: str = MAC_OUTPUT, flash_fails: bool = False):
        self.mac_output = mac_output
        self.flash_fails = flash_fails
        self.calls: list[list[str]] = []
        self.flashed: bytes | None = None

    def __call__(self, args, **kwargs):
        self.calls.append(list(args))
        if args[2] == "esp_idf_nvs_partition_gen":
            return subprocess.run(args, **kwargs)
        if "read-mac" in args:
            return subprocess.CompletedProcess(args, 0, self.mac_output, "")
        if "write-flash" in args:
            if self.flash_fails:
                return subprocess.CompletedProcess(args, 2, "", "A fatal error occurred: Could not open COM5")
            self.flashed = Path(args[-1]).read_bytes()
            return subprocess.CompletedProcess(args, 0, "Hash of data verified.", "")
        raise AssertionError(f"llamada inesperada: {args}")


def run_main(tmp_path, *argv, tools=None, password="clave-del-wifi"):
    tools = tools or FakeTools()
    out_dir = tmp_path / "out"
    code = p.main(
        [*argv, "--out-dir", str(out_dir), "--partitions", str(PARTITIONS)],
        run=tools,
        ask_password=lambda prompt: pytest.fail("no tenía que pedir la contraseña"),
        environ={p.PASSWORD_ENV: password},
    )
    return code, tools, out_dir


# --- Lectura del .zip -----------------------------------------------------------------------------


def test_load_bundle_reads_the_server_zip(bundle_zip):
    bundle = p.load_bundle(bundle_zip)
    assert bundle.device_id == "occ-a1b2c3"
    assert bundle.name == "Sala de espera, planta baja"
    assert bundle.type == "radar-node"
    assert bundle.broker_host == "192.168.1.25"
    assert bundle.broker_port == 8883
    assert "BEGIN CERTIFICATE" in bundle.ca_pem
    assert "BEGIN CERTIFICATE" in bundle.cert_pem
    assert "BEGIN PRIVATE KEY" in bundle.key_pem


@pytest.mark.parametrize(
    ("change", "message"),
    [
        ({"drop": "device.key"}, "falta device.key"),
        ({"device_json": "no json"}, "no es JSON"),
        ({"device_json": "[1]"}, "no es un objeto"),
        ({"device_crt": "hola"}, "device.crt no es un PEM"),
        (
            {"device_key": "-----BEGIN CERTIFICATE-----\n-----END CERTIFICATE-----\n"},
            "device.key no es un PEM",
        ),
        ({"ca_crt": b"\xff\xfe"}, "no es texto UTF-8"),
    ],
)
def test_load_bundle_rejects_broken_zips(tmp_path, bundle_zip, change, message):
    broken = rewrite_zip(bundle_zip, tmp_path / "roto.zip", **change)
    with pytest.raises(p.ProvisionError, match=message):
        p.load_bundle(broken)


@pytest.mark.parametrize(
    ("field", "value", "message"),
    [
        ("device_id", "OCC-A1B2C3", "id de dispositivo inválido"),
        ("device_id", "", "falta device_id"),
        ("broker_host", "", "falta broker_host"),
        ("broker_host", "h" * 65, "broker_host es demasiado largo"),
        ("name", "ñ" * 33, "name es demasiado largo"),
        ("name", 7, "name tiene que ser texto"),
        ("broker_port", 0, "broker_port inválido"),
        ("broker_port", "8883", "broker_port inválido"),
        ("broker_port", True, "broker_port inválido"),
    ],
)
def test_load_bundle_validates_device_json(tmp_path, bundle_zip, field, value, message):
    with zipfile.ZipFile(bundle_zip) as z:
        info = json.loads(z.read("device.json"))
    info[field] = value
    broken = rewrite_zip(bundle_zip, tmp_path / "roto.zip", device_json=json.dumps(info))
    with pytest.raises(p.ProvisionError, match=message):
        p.load_bundle(broken)


def test_load_bundle_rejects_huge_members_and_non_zips(tmp_path, bundle_zip):
    huge = rewrite_zip(bundle_zip, tmp_path / "grande.zip", ca_crt="x" * (p.MAX_MEMBER + 1))
    with pytest.raises(p.ProvisionError, match="demasiado grande"):
        p.load_bundle(huge)
    not_zip = tmp_path / "no.zip"
    not_zip.write_text("hola")
    with pytest.raises(p.ProvisionError, match="no se pudo abrir"):
        p.load_bundle(not_zip)


# --- Reglas sueltas -------------------------------------------------------------------------------


def test_validate_wifi_matches_the_firmware_rules():
    p.validate_wifi("MiRed", "")
    p.validate_wifi("MiRed", "12345678")
    p.validate_wifi("x" * 32, "k" * 64)
    for ssid, password in [
        ("", "12345678"),
        ("x" * 33, "12345678"),
        ("MiRed", "1234567"),
        ("MiRed", "k" * 65),
    ]:
        with pytest.raises(p.ProvisionError):
            p.validate_wifi(ssid, password)


def test_device_id_from_mac_matches_the_firmware():
    assert p.device_id_from_mac("24:58:7C:A1:B2:C3") == "occ-a1b2c3"
    with pytest.raises(ValueError):
        p.device_id_from_mac("24:58:7c:a1:b2")


def test_certs_partition_comes_from_partitions_csv():
    assert p.certs_partition(PARTITIONS.read_text(encoding="utf-8")) == (CERTS_OFFSET, CERTS_SIZE)
    with pytest.raises(p.ProvisionError, match="no tiene la partición"):
        p.certs_partition("nvs, data, nvs, 0x9000, 0x6000,\n")
    with pytest.raises(p.ProvisionError, match="offset fijo"):
        p.certs_partition("certs, data, nvs, , 0x7000,\n")


# --- Flujo completo -------------------------------------------------------------------------------


def test_provision_flashes_the_partition_and_leaves_nothing_behind(tmp_path, bundle_zip):
    code, tools, out_dir = run_main(tmp_path, str(bundle_zip), "--ssid", "Mi Red, 2.4", "--port", "COM5")
    assert code == 0
    write = next(c for c in tools.calls if "write-flash" in c)
    assert write[write.index("write-flash") + 1] == hex(CERTS_OFFSET)
    assert write[write.index("--port") + 1] == "COM5"

    image = tools.flashed
    assert image is not None and len(image) == CERTS_SIZE
    for text in [
        b"occ-a1b2c3",
        b"Sala de espera, planta baja",
        b"192.168.1.25",
        b"Mi Red, 2.4",
        b"clave-del-wifi",
    ]:
        assert text in image
    for key in [b"device_id", b"broker_host", b"broker_port", b"wifi_ssid", b"wifi_pass", b"prov_id"]:
        assert key in image
    # Los PEM ocupan varias entradas de 32 bytes; alcanza con buscar un pedazo de cada uno.
    bundle = p.load_bundle(bundle_zip)
    for pem in [bundle.ca_pem, bundle.cert_pem, bundle.key_pem]:
        assert pem.splitlines()[1][:24].encode() in image
    assert (8883).to_bytes(2, "little") in image

    # Sin --keep no queda el .bin (tiene la clave privada) ni la carpeta out/.
    assert not out_dir.exists()


def test_provision_uses_the_chosen_chip(tmp_path, bundle_zip):
    code, tools, _ = run_main(tmp_path, str(bundle_zip), "--ssid", "MiRed", "--port", "COM5")
    assert code == 0
    assert all(c[c.index("--chip") + 1] == "esp32c3" for c in tools.calls if "esptool" in c)

    code, tools, _ = run_main(
        tmp_path, str(bundle_zip), "--ssid", "MiRed", "--port", "COM5", "--chip", "esp32"
    )
    assert code == 0
    esptool = [c for c in tools.calls if "esptool" in c]
    assert len(esptool) == 2
    assert all(c[c.index("--chip") + 1] == "esp32" for c in esptool)

    with pytest.raises(SystemExit):
        p.build_parser().parse_args([str(bundle_zip), "--ssid", "MiRed", "--chip", "esp32s3"])


def test_provision_refuses_another_board_unless_forced(tmp_path, bundle_zip, capsys):
    other = MAC_OUTPUT.replace("a1:b2:c3", "00:11:22")
    code, tools, _ = run_main(
        tmp_path, str(bundle_zip), "--ssid", "MiRed", "--port", "COM5", tools=FakeTools(other)
    )
    assert code == 1
    assert "la placa en COM5 es occ-001122" in capsys.readouterr().err
    assert not any("write-flash" in c for c in tools.calls)

    code, tools, _ = run_main(
        tmp_path, str(bundle_zip), "--ssid", "MiRed", "--port", "COM5", "--force", tools=FakeTools(other)
    )
    assert code == 0
    assert tools.flashed is not None


def test_provision_without_port_only_writes_the_bin(tmp_path, bundle_zip, capsys):
    code, tools, out_dir = run_main(tmp_path, str(bundle_zip), "--ssid", "MiRed")
    assert code == 0
    assert not any("esptool" in c for c in tools.calls)
    kept = out_dir / "occ-a1b2c3-certs.bin"
    assert kept.stat().st_size == CERTS_SIZE
    out = capsys.readouterr().out
    assert f"write-flash {hex(CERTS_OFFSET)}" in out
    assert "clave privada" in out


def test_provision_keep_saves_a_copy_after_flashing(tmp_path, bundle_zip):
    code, tools, out_dir = run_main(tmp_path, str(bundle_zip), "--ssid", "MiRed", "--port", "COM5", "--keep")
    assert code == 0
    assert (out_dir / "occ-a1b2c3-certs.bin").read_bytes() == tools.flashed


def test_open_network_omits_the_password(tmp_path, bundle_zip, capsys):
    code, tools, _ = run_main(tmp_path, str(bundle_zip), "--ssid", "Abierta", "--port", "COM5", password="")
    assert code == 0
    assert b"wifi_pass" not in tools.flashed
    assert "red abierta" in capsys.readouterr().err


def test_password_is_asked_when_not_in_the_environment(tmp_path, bundle_zip):
    asked = []

    def ask(prompt):
        asked.append(prompt)
        return "desde-el-teclado"

    tools = FakeTools()
    code = p.main(
        [str(bundle_zip), "--ssid", "MiRed", "--port", "COM5", "--partitions", str(PARTITIONS)],
        run=tools,
        ask_password=ask,
        environ={},
    )
    assert code == 0
    assert "MiRed" in asked[0]
    assert b"desde-el-teclado" in tools.flashed
    # La contraseña nunca va en la línea de comandos de las herramientas.
    assert not any("desde-el-teclado" in arg for call in tools.calls for arg in call)


def test_errors_are_reported_without_traceback(tmp_path, bundle_zip, capsys):
    code, _, _ = run_main(tmp_path, str(bundle_zip), "--ssid", "MiRed", password="corta")
    assert code == 1
    assert "entre 8 y 64" in capsys.readouterr().err

    code, _, _ = run_main(
        tmp_path, str(bundle_zip), "--ssid", "MiRed", "--port", "COM5", tools=FakeTools("nada")
    )
    assert code == 1
    assert "no informó la MAC" in capsys.readouterr().err

    tools = FakeTools(flash_fails=True)
    code, _, out_dir = run_main(tmp_path, str(bundle_zip), "--ssid", "MiRed", "--port", "COM5", tools=tools)
    assert code == 1
    err = capsys.readouterr().err
    assert "falló grabar la partición" in err
    assert "Could not open COM5" in err
    assert not out_dir.exists()
