import json

import pytest

from tools.faults.events import check, format_report, load_events, main

T0 = 1_797_600_000.0


def ev(seq, ts, rx=None, **extra):
    return {"ts": ts, "seq": seq, "type": "count_changed", "rx": ts + 0.3 if rx is None else rx, **extra}


def xrange_dump(events):
    """Como lo devuelve redis-cli --json XRANGE."""
    return [[f"{int(e['rx'] * 1000)}-0", ["json", json.dumps(e)]] for e in events]


def outage(n=40, down_from=10, down_to=30):
    """Un evento cada 15 s. Los de [down_from, down_to) esperan en la cola: el broker vuelve 10 s después del
    último de ellos y llegan todos juntos."""
    back = T0 + (down_to - 1) * 15 + 10
    return [
        ev(s, T0 + s * 15, rx=back + (s - down_from) * 0.05 if down_from <= s < down_to else None)
        for s in range(n)
    ]


def test_outage_without_losses_is_ok():
    rep = check(load_events(xrange_dump(outage())))
    assert rep.ok
    assert (rep.events, rep.first_seq, rep.last_seq) == (40, 0, 39)
    assert rep.late == 20
    assert rep.max_delay == pytest.approx(19 * 15 + 10, abs=1)
    assert rep.late_from == T0 + 10 * 15
    assert "OK: no se perdió ni se repitió ningún evento" in format_report(rep)


def test_missing_events_are_listed_as_ranges():
    events = [e for e in outage() if e["seq"] not in (12, 13, 14, 20)]
    rep = check(load_events(xrange_dump(events)))
    assert not rep.ok
    assert rep.missing == [12, 13, 14, 20]
    assert "faltan: 4 (12-14, 20)" in format_report(rep)


def test_duplicates_are_reported():
    events = outage()
    events.insert(25, dict(events[22]))
    rep = check(load_events(xrange_dump(events)))
    assert rep.duplicates == {22: 2}
    assert rep.out_of_order == []
    assert "repetidos: 1 (22 (2 veces))" in format_report(rep)


def test_out_of_order_is_reported():
    events = outage()
    events[15], events[16] = events[16], events[15]
    rep = check(load_events(xrange_dump(events)))
    assert rep.out_of_order == [(16, 15)]
    assert not rep.ok


def test_since_and_from_seq_skip_older_history():
    old = [ev(s, T0 - 3600 + s) for s in (1, 2, 5)]  # otra prueba, con un hueco que no importa ahora
    events = old + outage()
    assert not check(load_events(xrange_dump(events))).ok
    assert check(load_events(xrange_dump(events)), since=T0).ok
    rep = check(load_events(xrange_dump(events)), from_seq=10)
    assert rep.events == 30 and rep.missing == []


def test_since_places_events_without_time_by_seq():
    """Los que el nodo generó antes de tener hora no traen ts: cuentan según su seq."""

    def no_ts(seq):
        return {"seq": seq, "type": "count_changed", "rx": T0 + seq * 15 + 0.3}

    events = [no_ts(s) if s in (3, 4, 25) else ev(s, T0 + s * 15) for s in range(40)]
    rep = check(load_events(xrange_dump(events)), since=T0 + 10 * 15)
    # 3 y 4 son de antes del corte; 25 es de después y llena su lugar.
    assert rep.ok and rep.events == 30 and (rep.first_seq, rep.last_seq) == (10, 39)
    rep = check(load_events(xrange_dump([e for e in events if e["seq"] != 25])), since=T0 + 10 * 15)
    assert rep.missing == [25]
    assert check(load_events(xrange_dump(events)), since=T0 + 10_000).events == 0


def test_api_list_is_newest_first():
    api = list(reversed(outage(n=10, down_from=3, down_to=6)))
    rep = check(load_events(api))
    assert rep.ok and rep.late == 3


def test_events_without_seq_fail():
    events = [*outage(n=5), {"ts": T0 + 100, "type": "count_changed", "rx": T0 + 100}]
    rep = check(load_events(events))
    assert rep.without_seq == 1 and not rep.ok


def test_empty_range_is_not_ok():
    rep = check(load_events(xrange_dump(outage())), since=T0 + 10_000)
    assert rep.events == 0 and not rep.ok
    assert format_report(rep) == "No hay eventos en el rango pedido."


@pytest.mark.parametrize("bad", [{"a": 1}, [42], [["1-0", ["otro", "x"]]]])
def test_unknown_input_is_rejected(bad):
    with pytest.raises(ValueError):
        load_events(bad)


def test_main_exit_codes(tmp_path, capsys):
    good = tmp_path / "bien.json"
    good.write_text(json.dumps(xrange_dump(outage())), encoding="utf-8")
    assert main(["events", str(good)]) == 0
    assert "llegaron tarde: 20" in capsys.readouterr().out

    bad = tmp_path / "mal.json"
    bad.write_text(json.dumps(xrange_dump(outage()[:5] + outage()[6:])), encoding="utf-8")
    assert main(["events", str(bad)]) == 1
    assert "FALLA" in capsys.readouterr().out

    broken = tmp_path / "roto.json"
    broken.write_text("{no es json", encoding="utf-8")
    assert main(["events", str(broken)]) == 2
