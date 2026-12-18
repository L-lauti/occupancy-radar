import io
import json
import ssl
import zipfile
from pathlib import Path

import pytest
from cryptography import x509
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

from occ_server import config, pki


def _handshake(server_ctx: ssl.SSLContext, client_ctx: ssl.SSLContext, hostname: str) -> None:
    c_in, c_out, s_in, s_out = (ssl.MemoryBIO() for _ in range(4))
    client = client_ctx.wrap_bio(c_in, c_out, server_hostname=hostname)
    server = server_ctx.wrap_bio(s_in, s_out, server_side=True)
    done = {"client": False, "server": False}
    for _ in range(20):
        for name, conn, out, peer_in in (("client", client, c_out, s_in), ("server", server, s_out, c_in)):
            if not done[name]:
                try:
                    conn.do_handshake()
                    done[name] = True
                except ssl.SSLWantReadError:
                    pass
            data = out.read()
            if data:
                peer_in.write(data)
        if all(done.values()):
            # En TLS 1.3 el servidor valida el certificado del cliente después del handshake del
            # cliente: un intercambio de datos lo fuerza.
            client.write(b"x")
            s_in.write(c_out.read())
            assert server.read(1) == b"x"
            return
    raise AssertionError("el handshake no terminó")


def _server_ctx(pki_dir: Path, stem: str) -> ssl.SSLContext:
    ctx = ssl.create_default_context(ssl.Purpose.CLIENT_AUTH, cafile=str(pki_dir / "ca.crt"))
    ctx.load_cert_chain(str(pki_dir / f"{stem}.crt"), str(pki_dir / f"{stem}.key"))
    ctx.verify_mode = ssl.CERT_REQUIRED
    return ctx


def _client_ctx(pki_dir: Path, cert: Path, key: Path) -> ssl.SSLContext:
    ctx = ssl.create_default_context(ssl.Purpose.SERVER_AUTH, cafile=str(pki_dir / "ca.crt"))
    # Python 3.13 activa este modo por defecto: los certificados tienen que pasarlo también en 3.11.
    ctx.verify_flags |= ssl.VERIFY_X509_STRICT
    ctx.load_cert_chain(str(cert), str(key))
    return ctx


def _device_files(
    settings: config.Settings, tmp_path: Path, device_id: str = "occ-a1b2c3"
) -> tuple[Path, Path]:
    ca_key, ca_cert = pki.load_ca(settings.pki_dir)
    bundle, _ = pki.device_bundle(
        ca_key,
        ca_cert,
        device_id,
        name="Banco",
        device_type="radar-node",
        broker_host="pi.local",
        broker_port=8883,
    )
    with zipfile.ZipFile(io.BytesIO(bundle)) as z:
        z.extractall(tmp_path / device_id)
    return tmp_path / device_id / "device.crt", tmp_path / device_id / "device.key"


def test_init_creates_everything_once(tmp_path: Path) -> None:
    created = pki.init(tmp_path, ["pi.local"])
    assert set(created) == {
        "ca.key", "ca.crt", "broker.key", "broker.crt", "web.key", "web.crt",
        "ingest.key", "ingest.crt", "api.key", "api.crt", "session.key",
    }  # fmt: skip
    assert pki.init(tmp_path, ["pi.local"]) == []


def test_changing_hosts_reissues_only_server_certs(tmp_path: Path) -> None:
    pki.init(tmp_path, ["pi.local"])
    ca_before = (tmp_path / "ca.crt").read_bytes()
    created = pki.init(tmp_path, ["192.168.1.25", "pi.local"])
    assert set(created) == {"broker.key", "broker.crt", "web.key", "web.crt"}
    assert (tmp_path / "ca.crt").read_bytes() == ca_before
    web = x509.load_pem_x509_certificate((tmp_path / "web.crt").read_bytes())
    assert pki.san_names(web) == {"192.168.1.25", "pi.local", "mosquitto", "api", "localhost", "127.0.0.1"}


def test_device_bundle(settings: config.Settings) -> None:
    ca_key, ca_cert = pki.load_ca(settings.pki_dir)
    bundle, cert = pki.device_bundle(
        ca_key,
        ca_cert,
        "occ-a1b2c3",
        name="Banco",
        device_type="radar-node",
        broker_host="pi.local",
        broker_port=8883,
    )
    with zipfile.ZipFile(io.BytesIO(bundle)) as z:
        assert sorted(z.namelist()) == ["README.txt", "ca.crt", "device.crt", "device.json", "device.key"]
        info = json.loads(z.read("device.json"))
    assert info["device_id"] == "occ-a1b2c3"
    assert info["topic_root"] == "occ/v1/occ-a1b2c3"
    assert cert.subject.get_attributes_for_oid(NameOID.COMMON_NAME)[0].value == "occ-a1b2c3"
    eku = cert.extensions.get_extension_for_class(x509.ExtendedKeyUsage).value
    assert list(eku) == [ExtendedKeyUsageOID.CLIENT_AUTH]
    cert.verify_directly_issued_by(ca_cert)


@pytest.mark.parametrize("device_id", ["ab", "Occ-1", "-occ", "backend", "occ_1", "a" * 33])
def test_invalid_device_ids(settings: config.Settings, device_id: str) -> None:
    ca_key, ca_cert = pki.load_ca(settings.pki_dir)
    with pytest.raises(ValueError, match="inválido"):
        pki.device_bundle(
            ca_key, ca_cert, device_id, name="x", device_type="radar-node", broker_host="h", broker_port=1
        )


@pytest.mark.parametrize("hostname", ["pi.local", "192.168.1.25", "mosquitto"])
def test_device_and_broker_complete_mutual_tls(
    settings: config.Settings, tmp_path: Path, hostname: str
) -> None:
    crt, key = _device_files(settings, tmp_path)
    p = settings.pki_dir
    _handshake(_server_ctx(p, "broker"), _client_ctx(p, crt, key), hostname)


@pytest.mark.parametrize("service", ["ingest", "api"])
def test_backend_certificates_work_as_clients(settings: config.Settings, service: str) -> None:
    p = settings.pki_dir
    client = _client_ctx(p, p / f"{service}.crt", p / f"{service}.key")
    _handshake(_server_ctx(p, "broker"), client, "mosquitto")


def test_server_certificate_cannot_be_used_as_client(settings: config.Settings) -> None:
    p = settings.pki_dir
    with pytest.raises(ssl.SSLError):
        _handshake(_server_ctx(p, "broker"), _client_ctx(p, p / "web.crt", p / "web.key"), "mosquitto")


def test_unknown_hostname_is_rejected(settings: config.Settings, tmp_path: Path) -> None:
    crt, key = _device_files(settings, tmp_path)
    p = settings.pki_dir
    with pytest.raises(ssl.SSLCertVerificationError):
        _handshake(_server_ctx(p, "broker"), _client_ctx(p, crt, key), "otro-servidor")
