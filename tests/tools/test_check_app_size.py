from pathlib import Path

import pytest

from tools.ci.check_app_size import (
    evaluate,
    main,
    parse_partitions,
    parse_size,
    smallest_app_slot,
)

SAMPLE_TABLE = """\
# Name, Type, SubType, Offset, Size, Flags
nvs,      data, nvs,   0x9000,  24K,

factory,  app,  factory, 0x10000, 1M,
ota_0,    app,  ota_0,   ,        0x180000,
storage,  data, spiffs,  ,        0x10000,
"""


@pytest.mark.parametrize(
    ("text", "expected"),
    [
        ("0x1C0000", 0x1C0000),
        ("4096", 4096),
        ("24K", 24 * 1024),
        ("24k", 24 * 1024),
        ("1M", 1024 * 1024),
        (" 0x10 ", 16),
    ],
)
def test_parse_size_accepts_esp_idf_formats(text, expected):
    assert parse_size(text) == expected


@pytest.mark.parametrize("text", ["", "   ", "K", "abc", "0xZZ", "-1"])
def test_parse_size_rejects_invalid(text):
    with pytest.raises(ValueError):
        parse_size(text)


def test_parse_partitions_skips_comments_and_blank_lines():
    parts = parse_partitions(SAMPLE_TABLE)
    assert [p.name for p in parts] == ["nvs", "factory", "ota_0", "storage"]
    assert parts[0].size == 24 * 1024
    assert parts[2].offset is None


def test_parse_partitions_reports_line_of_bad_row():
    with pytest.raises(ValueError, match="línea 2"):
        parse_partitions("nvs, data, nvs, 0x9000, 0x6000\nbroken, app\n")


def test_parse_partitions_reports_line_of_bad_number():
    with pytest.raises(ValueError, match="línea 1"):
        parse_partitions("nvs, data, nvs, 0x9000, lots\n")


def test_smallest_app_slot_ignores_data_partitions():
    slot = smallest_app_slot(parse_partitions(SAMPLE_TABLE))
    assert slot.name == "factory"
    assert slot.size == 1024 * 1024


def test_smallest_app_slot_requires_an_app_partition():
    with pytest.raises(ValueError, match="no tiene particiones de app"):
        smallest_app_slot(parse_partitions("nvs, data, nvs, 0x9000, 0x6000\n"))


def test_evaluate_within_budget_and_at_the_limit():
    parts = parse_partitions(SAMPLE_TABLE)
    assert evaluate(500_000, parts, 0.85).within_budget
    at_limit = int(1024 * 1024 * 0.5)
    report = evaluate(at_limit, parts, 0.5)
    assert report.within_budget
    assert report.free_bytes == 1024 * 1024 - at_limit


def test_evaluate_over_budget():
    report = evaluate(1_000_000, parse_partitions(SAMPLE_TABLE), 0.85)
    assert not report.within_budget
    assert report.fill == pytest.approx(1_000_000 / (1024 * 1024))


@pytest.mark.parametrize("max_fill", [0, -0.1, 1.5])
def test_evaluate_rejects_invalid_budget(max_fill):
    with pytest.raises(ValueError):
        evaluate(1, parse_partitions(SAMPLE_TABLE), max_fill)


def _write_inputs(tmp_path: Path, image_size: int) -> tuple[Path, Path]:
    table = tmp_path / "partitions.csv"
    table.write_text(SAMPLE_TABLE, encoding="utf-8")
    image = tmp_path / "app.bin"
    image.write_bytes(b"\xff" * image_size)
    return table, image


def test_main_returns_0_and_writes_job_summary(tmp_path, monkeypatch, capsys):
    table, image = _write_inputs(tmp_path, 1000)
    summary = tmp_path / "summary.md"
    monkeypatch.setenv("GITHUB_STEP_SUMMARY", str(summary))
    assert main(["--partitions", str(table), "--bin", str(image)]) == 0
    assert capsys.readouterr().out.startswith("OK: app.bin ocupa 1000 bytes")
    assert "| `app.bin` | 1000 | `factory` |" in summary.read_text(encoding="utf-8")


def test_main_returns_1_when_over_budget(tmp_path, monkeypatch):
    monkeypatch.delenv("GITHUB_STEP_SUMMARY", raising=False)
    table, image = _write_inputs(tmp_path, 1000)
    assert main(["--partitions", str(table), "--bin", str(image), "--max-fill", "0.0005"]) == 1


def test_main_returns_2_on_missing_image(tmp_path, capsys):
    table, _ = _write_inputs(tmp_path, 10)
    assert main(["--partitions", str(table), "--bin", str(tmp_path / "missing.bin")]) == 2
    assert "error:" in capsys.readouterr().err
