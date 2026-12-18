import itertools
import logging
import random
import shlex
import struct
from pathlib import Path

import pytest

from tools.sim import frames as f
from tools.sim.radar import STATUS_FAIL, STATUS_OK, RadarState
from tools.sim.run import generate, generate_with_truth, main, serve
from tools.sim.scenarios import SCENARIOS, Dropout, damage, frames_for, people_in, report_stream

FIXTURES = Path(__file__).resolve().parents[1] / "fixtures"

# Ejemplo de objetivo que documenta ESPHome (el mismo que usan los tests de components/ld2450).
REFERENCE_TARGET = bytes.fromhex("0E03B18610004001")
# ACK de habilitar configuración, tomado del crate ld2450-proto.
ACK_ENABLE_CONFIG = bytes.fromhex("FDFCFBFA0800FF01000001004000" + "04030201")


# --- Tramas -------------------------------------------------------------------------------------


@pytest.mark.parametrize(
    ("value", "raw"),
    [
        (0, 0x8000),
        (1, 0x8001),
        (-1, 0x0001),
        (1713, 0x86B1),
        (-782, 0x030E),
        (32767, 0xFFFF),
        (-32767, 0x7FFF),
    ],
)
def test_sign_quirk(value, raw):
    assert f.encode_value(value) == raw
    assert f.decode_value(raw) == value


@pytest.mark.parametrize("value", [32768, -32768, 100_000])
def test_encode_value_rejects_out_of_range(value):
    with pytest.raises(ValueError):
        f.encode_value(value)


def test_encode_report_matches_reference_target():
    frame = f.encode_report([f.Target(-782, 1713, -16, 320)])
    assert len(frame) == f.REPORT_LEN
    assert frame[:4] == f.REPORT_HEADER
    assert frame[4:12] == REFERENCE_TARGET
    assert frame[12:28] == bytes(16)
    assert frame[-2:] == f.REPORT_TAIL


def test_report_roundtrip_drops_empty_slots():
    targets = (f.Target(-1200, 800, 0), f.Target(450, 3100, 35))
    assert f.decode_report(f.encode_report(targets)).targets == targets
    assert f.decode_report(f.encode_report([])).targets == ()


def test_encode_report_rejects_four_targets():
    with pytest.raises(ValueError):
        f.encode_report([f.Target(1, 1)] * 4)


def test_commands_match_reference_bytes():
    assert f.encode_command(f.CMD_ENABLE_CONFIG, b"\x01\x00") == bytes.fromhex(
        "FDFCFBFA0400FF000100" + "04030201"
    )
    assert f.encode_command(f.CMD_END_CONFIG) == bytes.fromhex("FDFCFBFA0200FE00" + "04030201")
    assert f.encode_command(f.CMD_BLUETOOTH, b"\x00\x00") == bytes.fromhex(
        "FDFCFBFA0400A4000000" + "04030201"
    )
    assert f.encode_ack(f.CMD_ENABLE_CONFIG, 0, struct.pack("<HH", 1, 0x40)) == ACK_ENABLE_CONFIG


# --- Parser -------------------------------------------------------------------------------------


def test_parse_stream_finds_reports_acks_and_commands():
    report = f.encode_report([f.Target(100, 1000)])
    data = report + ACK_ENABLE_CONFIG + f.encode_command(f.CMD_END_CONFIG) + report
    result = f.parse_stream(data)
    assert [type(fr).__name__ for fr in result.frames] == ["Report", "Ack", "Command", "Report"]
    assert result.frames[1] == f.Ack(f.CMD_ENABLE_CONFIG, 0, bytes.fromhex("01004000"))
    assert result.frames[2] == f.Command(f.CMD_END_CONFIG, b"")
    assert result.stats.bad_frames == 0
    assert result.pending == b""


def test_parse_stream_skips_garbage_and_bad_tails():
    good = f.encode_report([f.Target(200, 2000)])
    broken = good[:-1] + b"\x00"
    result = f.parse_stream(b"\x00\x13\xaa\x37" + broken + good)
    assert len(result.frames) == 1
    assert result.stats.bad_frames == 1
    assert result.stats.skipped_bytes >= 4


def test_parse_stream_resyncs_inside_a_truncated_frame():
    first = f.encode_report([f.Target(100, 1000)])
    second = f.encode_report([f.Target(300, 3000)])
    result = f.parse_stream(first[:14] + second + second)
    assert len(result.frames) == 2
    assert result.stats.bad_frames == 1


def test_parse_stream_keeps_an_incomplete_frame_as_pending():
    frame = f.encode_report([f.Target(100, 1000)])
    for cut in (1, 3, 4, 20, 29):
        result = f.parse_stream(frame + frame[:cut])
        assert len(result.frames) == 1
        assert result.pending == frame[:cut]


# --- Escenarios ---------------------------------------------------------------------------------


@pytest.mark.parametrize("name", sorted(SCENARIOS))
def test_scenarios_produce_valid_frames(name):
    rng = random.Random(7)
    data = b"".join(itertools.islice(report_stream(SCENARIOS[name], rng), frames_for(120)))
    result = f.parse_stream(data)
    assert result.stats.reports == frames_for(120)
    assert result.stats.bad_frames == 0
    for report in result.frames:
        assert len(report.targets) <= f.MAX_TARGETS
        for t in report.targets:
            assert t.y > 0
            assert abs(t.speed) < 500


def test_people_scenario_changes_the_count():
    counts = {len(targets) for targets in itertools.islice(SCENARIOS["people"](random.Random(3)), 3000)}
    assert 0 in counts
    assert max(counts) >= 2


def test_still_scenario_has_three_targets_always():
    for targets in itertools.islice(SCENARIOS["still"](random.Random(1)), 100):
        assert len(targets) == 3


def test_generate_is_repeatable_with_a_seed():
    a = b"".join(itertools.islice(generate("ghost", 5, 0.1), 200))
    b = b"".join(itertools.islice(generate("ghost", 5, 0.1), 200))
    assert a == b


def test_damage_changes_every_frame_at_rate_one_and_parser_keeps_the_good_ones():
    rng = random.Random(11)
    good = [f.encode_report([f.Target(i * 10 + 10, 1500)]) for i in range(100)]
    damaged = list(damage(good, rng, 1.0))
    assert all(d != g for d, g in zip(damaged, good, strict=True))

    # Intercala una trama dañada antes de cada buena: las 100 buenas tienen que aparecer.
    stream = b"".join(d + g for d, g in zip(damaged, good, strict=True))
    found = [fr.targets[0].x for fr in f.parse_stream(stream).frames if fr.targets]
    for i in range(100):
        assert i * 10 + 10 in found


def test_damage_rejects_bad_rate():
    with pytest.raises(ValueError):
        list(damage([b"x"], random.Random(), 1.5))


class FixedRng:
    """Azar a medida para Dropout: en qué tramas esconde a alguien; siempre al primero y por 4 tramas."""

    def __init__(self, hits: list[bool]) -> None:
        self.hits = hits

    def random(self) -> float:
        return 0.0 if self.hits.pop(0) else 1.0

    def choice(self, seq):
        return seq[0]

    def randint(self, a: int, b: int) -> int:
        return 4


def test_dropout_hides_the_same_person_while_they_walk():
    hide = Dropout(FixedRng([True] + [False] * 5), 0.5)
    seated = f.Target(2000, 3000)
    seen = [hide([f.Target(0, 1000 + 100 * i), seated]) for i in range(6)]
    assert seen[:4] == [[seated]] * 4
    assert seen[4:] == [[f.Target(0, 1400), seated], [f.Target(0, 1500), seated]]


def test_dropout_forgets_someone_who_left():
    hide = Dropout(FixedRng([True, False, False]), 0.5)
    seated = f.Target(2000, 3000)
    assert hide([f.Target(0, 1000), seated]) == [seated]
    assert hide([seated]) == [seated]  # se fue del campo: no se esconde a otro en su lugar
    assert hide([f.Target(0, 1000), seated]) == [f.Target(0, 1000), seated]


def test_dropout_with_rate_zero_changes_nothing():
    hide = Dropout(random.Random(1), 0.0)
    for targets in itertools.islice(SCENARIOS["people"](random.Random(3)), 500):
        assert hide(targets) == targets


def test_dropout_rejects_bad_rate():
    with pytest.raises(ValueError):
        Dropout(random.Random(), -0.1)


def test_truth_counts_people_but_not_the_reflection():
    targets = [f.Target(0, 1000), f.Target(1500, 4200, ghost=True)]
    assert people_in(targets) == 1
    # El reflejo es solo para el simulador: en la trama es un objetivo más.
    assert f.encode_report(targets) == f.encode_report([f.Target(0, 1000), f.Target(1500, 4200)])


def test_generate_with_truth_counts_before_hiding_and_without_reflections():
    ghost_seen = hidden = 0
    for frame, people in itertools.islice(generate_with_truth("ghost", 4, 0.0, 0.2), 3000):
        seen = len(f.decode_report(frame).targets)
        ghost_seen += seen > people
        hidden += seen < people
    assert ghost_seen > 100
    assert hidden > 100


def test_generate_is_the_same_stream_without_the_truth():
    a = [frame for frame, _ in itertools.islice(generate_with_truth("people", 9, 0.1, 0.05), 300)]
    assert a == list(itertools.islice(generate("people", 9, 0.1, 0.05), 300))


# --- Radar simulado -----------------------------------------------------------------------------


def test_radar_answers_enable_config_like_the_real_one():
    radar = RadarState()
    assert radar.respond(f.Command(f.CMD_ENABLE_CONFIG, b"\x01\x00")) == ACK_ENABLE_CONFIG
    assert radar.config_mode


def test_radar_rejects_commands_outside_config_mode():
    radar = RadarState()
    ack = f.parse_stream(radar.respond(f.Command(f.CMD_BLUETOOTH, b"\x00\x00"))).frames[0]
    assert ack.status == STATUS_FAIL
    assert radar.bluetooth


def test_radar_turns_bluetooth_off_and_reports_firmware():
    radar = RadarState()
    radar.respond(f.Command(f.CMD_ENABLE_CONFIG, b"\x01\x00"))
    bt = f.parse_stream(radar.respond(f.Command(f.CMD_BLUETOOTH, b"\x00\x00"))).frames[0]
    fw = f.parse_stream(radar.respond(f.Command(f.CMD_READ_FIRMWARE, b""))).frames[0]
    assert (bt.command, bt.status) == (f.CMD_BLUETOOTH, STATUS_OK)
    assert not radar.bluetooth
    assert fw.data == bytes.fromhex("00000201" + "11140422")
    radar.respond(f.Command(f.CMD_END_CONFIG, b""))
    assert not radar.config_mode


class FakePort:
    def __init__(self, inbox: bytes) -> None:
        self.inbox = inbox
        self.written = bytearray()

    @property
    def in_waiting(self) -> int:
        return len(self.inbox)

    def read(self, n: int) -> bytes:
        data, self.inbox = self.inbox[:n], self.inbox[n:]
        return data

    def write(self, data: bytes) -> int:
        self.written += data
        return len(data)


def test_serve_sends_frames_and_answers_commands():
    commands = (
        f.encode_command(f.CMD_ENABLE_CONFIG, b"\x01\x00")
        + f.encode_command(f.CMD_BLUETOOTH, b"\x00\x00")
        + f.encode_command(f.CMD_END_CONFIG)
    )
    port = FakePort(commands)
    radar = RadarState()
    now = [0.0]
    sent = serve(
        port,
        generate("empty", 1, 0.0),
        radar,
        5,
        sleep=lambda s: now.__setitem__(0, now[0] + s),
        clock=lambda: now[0],
    )
    result = f.parse_stream(bytes(port.written))
    assert sent == 5
    assert result.stats.reports == 5
    assert [a.command for a in result.frames if isinstance(a, f.Ack)] == [
        f.CMD_ENABLE_CONFIG,
        f.CMD_BLUETOOTH,
        f.CMD_END_CONFIG,
    ]
    assert not radar.bluetooth
    assert now[0] == pytest.approx(0.5)


def test_serve_logs_command_bytes_when_verbose(caplog):
    port = FakePort(f.encode_command(f.CMD_ENABLE_CONFIG, b"\x01\x00"))
    with caplog.at_level(logging.DEBUG, logger="sim"):
        serve(port, generate("empty", 1, 0.0), RadarState(), 1, sleep=lambda s: None)
    assert "modo configuración habilitado" in caplog.text
    assert "comando 0x00FF valor 01 00 -> fd fc fb fa 08 00 ff 01" in caplog.text


# --- Línea de comandos --------------------------------------------------------------------------


def test_main_writes_a_file(tmp_path):
    out = tmp_path / "people.bin"
    assert main(["--out", str(out), "--seconds", "10", "--seed", "1"]) == 0
    assert out.stat().st_size == frames_for(10) * f.REPORT_LEN
    assert f.parse_stream(out.read_bytes()).stats.reports == frames_for(10)


def test_main_serves_a_loopback_port():
    assert main(["--port", "loop://", "--seconds", "0.3", "--scenario", "still"]) == 0


def test_main_rejects_bad_corrupt_rate(tmp_path):
    with pytest.raises(SystemExit):
        main(["--out", str(tmp_path / "x.bin"), "--corrupt", "2"])


def test_main_writes_the_truth_next_to_the_frames(tmp_path):
    out, truth = tmp_path / "people.bin", tmp_path / "people.truth"
    args = ["--out", str(out), "--truth", str(truth), "--seconds", "30", "--seed", "1", "--dropout", "0.1"]
    assert main(args) == 0
    lines = [tuple(map(int, line.split())) for line in truth.read_text(encoding="ascii").splitlines()]
    assert len(lines) == frames_for(30)
    ends = [end for end, _ in lines]
    assert ends == sorted(ends) and ends[-1] == out.stat().st_size
    assert all(0 <= people <= f.MAX_TARGETS for _, people in lines)


def test_main_rejects_truth_without_a_file():
    with pytest.raises(SystemExit):
        main(["--port", "loop://", "--truth", "x.truth"])


# Los comandos con los que se grabaron las capturas de tests/fixtures: si el simulador cambia y deja de
# repetirlas, los tests del firmware siguen andando con datos que ya no se pueden regenerar.
RECORDED = [
    ("ld2450/sim-ghost-corrupt", "--scenario ghost --seconds 60 --seed 42 --corrupt 0.05", False),
    ("occupancy/empty-corrupt", "--scenario empty --seconds 30 --seed 1 --corrupt 0.05", True),
    ("occupancy/still-corrupt", "--scenario still --seconds 60 --seed 2 --corrupt 0.05", True),
    (
        "occupancy/people-dropout",
        "--scenario people --seconds 600 --seed 3 --dropout 0.03 --corrupt 0.02",
        True,
    ),
    ("occupancy/ghost-corrupt", "--scenario ghost --seconds 300 --seed 4 --corrupt 0.05", True),
]


@pytest.mark.parametrize(("name", "command", "with_truth"), RECORDED, ids=[r[0] for r in RECORDED])
def test_recorded_fixtures_can_be_regenerated(tmp_path, name, command, with_truth):
    out, truth = tmp_path / "x.bin", tmp_path / "x.truth"
    args = [*shlex.split(command), "--out", str(out)]
    if with_truth:
        args += ["--truth", str(truth)]
    assert main(args) == 0
    assert out.read_bytes() == (FIXTURES / f"{name}.bin").read_bytes()
    if with_truth:
        assert truth.read_bytes() == (FIXTURES / f"{name}.truth").read_bytes()
