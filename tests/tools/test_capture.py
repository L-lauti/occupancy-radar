import itertools
import json

import pytest

from tools.capture.capture import capture, format_summary, main, summarize
from tools.serial_port import open_serial
from tools.sim import frames as f
from tools.sim.run import generate


def test_summarize_counts_frames_and_targets():
    data = (
        f.encode_report([])
        + f.encode_report([f.Target(0, 3000)])
        + b"\x00\x01"
        + f.encode_report([f.Target(-500, 1000), f.Target(600, 2000)])
        + f.encode_report([f.Target(1, 1)])[:10]
    )
    summary = summarize(data)
    assert summary["reports"] == 3
    assert summary["skipped_bytes"] == 2
    assert summary["pending_bytes"] == 10
    assert summary["targets_per_report"] == {"0": 1, "1": 1, "2": 1, "3": 0}
    assert summary["max_range_mm"] == 3000
    assert "tramas de reporte: 3" in format_summary(summary)


def test_summarize_empty_capture():
    summary = summarize(b"")
    assert summary["reports"] == 0
    assert summary["max_range_mm"] is None
    assert "alcance máximo: -" in format_summary(summary)


def test_capture_records_the_port_byte_for_byte(tmp_path):
    data = b"".join(itertools.islice(generate("people", 4, 0.1), 50))
    out = tmp_path / "sala.bin"
    with open_serial("loop://") as port:
        port.write(data)
        meta = capture("loop://", 256000, 0.2, out, "prueba", port=port)
    assert out.read_bytes() == data
    saved = json.loads(out.with_suffix(".json").read_text(encoding="utf-8"))
    assert saved == meta
    assert saved["note"] == "prueba"
    assert saved["summary"]["bytes"] == len(data)


def test_main_summary(tmp_path, capsys):
    path = tmp_path / "x.bin"
    path.write_bytes(f.encode_report([f.Target(100, 1000)]) * 3)
    assert main(["--summary", str(path)]) == 0
    assert "tramas de reporte: 3" in capsys.readouterr().out


def test_main_records_a_loopback_port(tmp_path):
    out = tmp_path / "vacia.bin"
    assert main(["--port", "loop://", "--seconds", "0.1", "--out", str(out)]) == 0
    assert out.exists()
    assert out.with_suffix(".json").exists()


def test_main_requires_out_with_port():
    with pytest.raises(SystemExit):
        main(["--port", "loop://"])
