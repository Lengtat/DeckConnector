"""A sequence of inputs that the board plays by itself, on the board alone, and the log it can be read with."""

import json
import time
import urllib.request

import pytest
from conftest import AUTH, HOST, api

pytestmark = pytest.mark.sim


def result() -> dict:
    code, body = api("GET", "/api/input")
    assert code == 200, body
    return json.loads(body)


def start(steps: list) -> tuple[int, dict]:
    code, body = api("POST", "/api/input", json.dumps({"steps": steps}).encode())
    return code, json.loads(body)


def finished(within: float = 10) -> dict:
    end = time.monotonic() + within
    while result()["running"]:
        assert time.monotonic() < end, "the sequence did not end"
        time.sleep(0.05)
    return result()


def inputs(since: int) -> list[dict]:
    return json.loads(api("GET", f"/api/input/log?since={since}")[1])


def newest() -> int:
    log = json.loads(api("GET", "/api/input/log")[1])
    return log[-1]["seq"] if log else 0


def test_the_board_plays_the_steps_on_time():
    since = newest()
    code, reply = start(
        [
            {"key": 1, "hold_ms": 100, "repeat": 3, "every_ms": 300, "wait_ms": 200},
            {"dial": 2, "ticks": -4},
            {"dial": 0, "press": True, "hold_ms": 0},
        ]
    )
    assert code == 202 and (reply["inputs"], reply["ms"]) == (5, 900), reply
    t0 = time.monotonic()
    assert api("GET", "/api/status")[0] == 200 and time.monotonic() - t0 < 0.5, "the sequence holds the server up"
    assert start([{"key": 1}])[0] == 409
    got = finished()
    assert got["id"] == reply["id"] and not got["stopped"]
    assert [(r["step"], r["n"], r["images"]) for r in got["runs"]] == [
        (0, 0, 0),
        (0, 1, 0),
        (0, 2, 0),
        (1, 0, 0),
        (2, 0, 0),
    ]
    log = inputs(since)
    assert [(e["kind"], e["index"], e["value"]) for e in log] == [("key_down", 1, 0), ("key_up", 1, 0)] * 3 + [
        ("encoder_turn", 2, -4),
        ("encoder_down", 0, 0),
        ("encoder_up", 0, 0),
    ]
    assert all(e["origin"] == "tool" for e in log)
    at = [e["at_ms"] - log[0]["at_ms"] for e in log]
    assert all(abs(a - p) < 100 for a, p in zip(at, [0, 100, 300, 400, 600, 700, 900, 900, 900], strict=True)), at


def test_a_stop_lets_the_key_go():
    since = newest()
    assert start([{"key": 1, "hold_ms": 10000, "repeat": 2, "every_ms": 11000}])[0] == 202
    time.sleep(0.2)
    assert api("DELETE", "/api/input")[0] == 200
    got = finished(2)
    assert got["stopped"] and len(got["runs"]) == 1
    assert [e["kind"] for e in inputs(since)] == ["key_down", "key_up"]


def test_a_sequence_of_32_steps_fits():
    step = {"dial": 0, "press": True, "hold_ms": 0, "repeat": 1, "every_ms": 60000, "wait_ms": 0}
    code, reply = start([step] * 32)  # more than the 2 KB other routes take
    assert code == 202 and reply["inputs"] == 32, reply
    assert len(finished()["runs"]) == 32


def test_a_sequence_that_breaks_a_limit_does_not_start():
    since, last = newest(), result()["id"]
    for steps, why in (
        ([{"key": 1}] * 33, "1 to 32 steps"),
        ([{"key": 1, "repeat": 300, "every_ms": 100}] * 2, "500 inputs"),
        ([{"key": 1, "repeat": 500, "every_ms": 700}], "300 s"),
        ([{"key": 1}, {"key": 99}], "step 1: no such key"),
    ):
        code, reply = start(steps)
        assert code == 400 and why in reply["error"], reply
    assert result()["id"] == last and inputs(since) == []


def log(query: str) -> tuple[str, str]:
    req = urllib.request.Request(f"http://{HOST}/api/log{query}", headers={"Authorization": AUTH})
    with urllib.request.urlopen(req, timeout=5) as r:
        return r.read().decode(), r.headers["X-Log-Pos"]


def test_the_log_takes_a_text_and_a_position():
    text, pos = log("")
    assert text and int(pos) > 0
    assert log("?match=" + text.split()[0])[0] and log("?match=no%20such%20line")[0] == ""
    assert log(f"?since={pos}") == ("", pos)
    assert log("?since=0")[0] == text
    for bad in ("?since=x", "?since=-1", "?since=", "?since=0&boot=prev", "?match=" + "x" * 64):
        assert api("GET", "/api/log" + bad)[0] == 400, bad
