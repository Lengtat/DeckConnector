"""components/db_matter on the firmware's own stack. No Matter stack runs: firmware/simdeck/components/esp_matter
stands in for esp-matter and writes what a controller would see to DB_SIM_MATTER_LOG, one line per endpoint,
attribute, label and event."""

import json
import time
import urllib.error
import urllib.request
from collections import defaultdict
from pathlib import Path

import pytest
from conftest import dismiss_prompt
from test_hosts import FakeCompanion
from websockets.sync.client import connect

from dbtools.safety import real_input_target
from dbtools.server import local_ip
from dbtools.simdeck import ELF

TABLE = ELF.parent / "partition_table/partition-table.bin"
NODE = 320  # 64 * (1 + gen 1 * 4 + slot 0): the first deck in a slot moves it to gen 1


def flash(work: Path) -> Path:
    """A flash image that keeps NVS, the Matter partition included, over a restart."""
    work.mkdir(parents=True, exist_ok=True)
    image = bytearray(b"\xff" * 0x400000)
    table = TABLE.read_bytes()
    image[0x8000 : 0x8000 + len(table)] = table
    path = work / "flash.bin"
    path.write_bytes(image)
    return path


class Controller:
    """DB_SIM_MATTER_LOG read as a controller keeps it: endpoints with their attributes, and the events."""

    def __init__(self, path: Path):
        self.path, self.read = path, 0

    def lines(self) -> list[tuple[str, int, str]]:
        """(kind, endpoint, the rest) for every line about an endpoint."""
        text = self.path.read_text() if self.path.exists() else ""
        out = []
        for line in text.splitlines():
            kind, *f = line.split(" ", 2)
            if f and f[0].isdigit():
                out.append((kind, int(f[0]), f[1] if len(f) > 1 else ""))
        return out

    def endpoints(self) -> dict[int, dict]:
        eps: dict[int, dict] = defaultdict(dict)
        for kind, ep, rest in self.lines():
            if kind == "endpoint":
                type_, _, parent = rest.split(" ")
                eps[ep].update(type=type_, parent=int(parent))
            elif kind == "attr":
                name, _, value = rest.partition(" ")
                eps[ep][name] = value
            elif kind == "label":
                eps[ep]["label"] = rest.split("=", 1)[1]
            elif kind == "tag":
                ns, tag, label = rest.split(" ", 2)
                eps[ep]["tag"] = (int(ns), int(tag), label)
            elif kind == "gone":
                eps.pop(ep, None)
        return eps

    def events(self) -> list[tuple[int, str]]:
        """Events since the last call."""
        lines = self.lines()
        new, self.read = lines[self.read :], len(lines)
        return [(ep, rest) for kind, ep, rest in new if kind == "event"]

    def wait_events(self, sim, n: int, secs: float = 5) -> list[tuple[int, str]]:
        got: list[tuple[int, str]] = []
        sim.wait(lambda: got.extend(self.events()) or len(got) >= n, secs)
        return got


def switches(ctl: Controller, node: int) -> dict[int, dict]:
    return {ep: e for ep, e in ctl.endpoints().items() if e.get("parent") == node}


def matter_on(start, log: Path, *models: str, count: int = 26, **env: str):
    """Matter turned on at run time; `count` switches in all, which come under the stack lock after the nodes."""
    sim = start(*models, DB_SIM_MATTER_LOG=str(log), **env)
    dismiss_prompt(sim)  # a press while a prompt covers the deck goes to the prompt, not to Matter
    ctl = Controller(log)
    sim.config(matter=True)
    assert sim.wait(lambda: sim.status()["matter"]["running"]), sim.log()
    n = lambda: sum(e.get("type") == "generic_switch" and "label" in e for e in ctl.endpoints().values())  # noqa: E731
    assert sim.wait(lambda: n() == count), (n(), ctl.lines()[-5:])
    return sim, ctl


def test_a_deck_is_one_bridged_node_with_a_labelled_switch_per_input(start, tmp_path):
    sim, ctl = matter_on(start, tmp_path / "m.log", "plus")
    eps = ctl.endpoints()
    assert eps[1]["type"] == "aggregator"
    node = eps[NODE]
    assert (node["type"], node["parent"], node["node_label"], node["product_name"]) == (
        "bridged_node",
        1,
        "Stream Deck +",
        "Stream Deck +",
    )
    assert node["serial_number"] == node["unique_id"] == sim.serial(0)
    assert (node["vendor_id"], node["product_id"], node["reachable"]) == ("65521", "32768", "1")

    sw = switches(ctl, NODE)
    assert len(sw) == 26, sorted(sw)  # 8 keys, 4 dial presses, 8 turns, 4 strip zones, 2 swipes
    assert all(e["type"] == "generic_switch" and e["features"] == "14" for e in sw.values())
    assert all(e["identify_type"] == "0" for e in sw.values()), "HA would add an Identify button"
    assert all(e["label"] == e["tag"][2] for e in sw.values()), "FixedLabel and TagList name it alike"
    assert [sw[NODE + 1 + k]["label"] for k in range(8)] == [f"Taste {k}" for k in range(1, 9)]
    assert [sw[NODE + 1 + k]["tag"][:2] for k in range(8)] == [(7, k) for k in range(1, 9)]
    assert sw[NODE + 49]["label"] == "Drehregler 1"
    assert {sw[ep]["label"] for ep in range(NODE + 9, NODE + 23)} >= {"Regler 1 links", "Touchfeld 4", "Wischen rechts"}


def test_presses_at_the_deck_reach_the_controller_and_api_presses_only_when_sent_there(start, tmp_path):
    sim, ctl = matter_on(start, tmp_path / "m.log", "plus")
    ctl.events()

    sim.tap(0, 0)
    assert ctl.wait_events(sim, 2) == [(NODE + 1, "initial_press"), (NODE + 1, "short_release")]
    positions = [r for k, ep, r in ctl.lines() if k == "attr" and ep == NODE + 1 and r.startswith("position")]
    assert positions == ["position 1", "position 0"]
    sim.key(0, 1, True)
    time.sleep(1)
    sim.key(0, 1, False)
    want = [(NODE + 2, "initial_press"), (NODE + 2, "long_press"), (NODE + 2, "long_release")]
    assert ctl.wait_events(sim, 3) == want
    sim.act("0 enc 0 1")
    sim.act("0 enc 0 0")
    assert ctl.wait_events(sim, 2) == [(NODE + 49, "initial_press"), (NODE + 49, "short_release")]
    right = next(ep for ep, e in switches(ctl, NODE).items() if e["label"] == "Regler 1 rechts")
    sim.act("0 turn 0 1")
    assert ctl.wait_events(sim, 2) == [(right, "initial_press"), (right, "short_release")]

    assert sim.api("POST", "/api/input", {"key": 3})[0] == 200
    assert not sim.status()["menu_open"]
    # a barrier: whatever the API press caused would come before these
    assert sim.api("POST", "/api/input", {"key": 7, "to": "matter"})[0] == 200
    assert ctl.wait_events(sim, 2) == [(NODE + 8, "initial_press"), (NODE + 8, "short_release")], (
        "a press from the API reached Matter"
    )


def test_ids_stay_over_a_restart_and_an_unplugged_deck_turns_unreachable(start, tmp_path):
    image = flash(tmp_path)
    log = tmp_path / "m.log"
    sim, ctl = matter_on(start, log, "plus", DB_SIM_FLASH=str(image))
    before = {ep: (e["type"], e.get("label")) for ep, e in ctl.endpoints().items()}
    assert len(before) == 28, sorted(before)  # aggregator, node, 26 switches
    sim.act("0 unplug")
    assert sim.wait(lambda: ctl.endpoints()[NODE]["reachable"] == "0"), ctl.lines()[-5:]
    sim.stop()

    log.unlink()
    ctl = Controller(log)
    sim.start()  # Matter stays on; the deck is plugged in again at the start
    assert sim.wait(lambda: ctl.endpoints().get(NODE, {}).get("reachable") == "1"), ctl.lines()[-5:]
    assert sim.wait(lambda: {ep: (e["type"], e.get("label")) for ep, e in ctl.endpoints().items()} == before)
    reach = [rest for kind, ep, rest in ctl.lines() if kind == "attr" and ep == NODE and rest.startswith("reachable")]
    assert reach[0] == "reachable 0", "a known deck comes back unreachable until it is there"
    sim.tap(0, 0)
    assert ctl.wait_events(sim, 2) == [(NODE + 1, "initial_press"), (NODE + 1, "short_release")]


def test_another_deck_in_the_slot_gets_new_ids(start, tmp_path):
    """A controller keeps a device per id: a new deck in the same slot must not take over the old one's."""
    image = flash(tmp_path)
    log = tmp_path / "m.log"
    sim, _ = matter_on(start, log, "plus", DB_SIM_FLASH=str(image))
    sim.stop()
    log.unlink()
    ctl = Controller(log)
    sim.models = ["mini"]
    sim.start()
    new = NODE + 4 * 64  # gen 2
    assert sim.wait(lambda: len(switches(ctl, new)) == 6), ctl.lines()[-5:]
    eps = ctl.endpoints()
    assert eps[new]["node_label"] == "Stream Deck Mini"
    assert NODE not in eps and not switches(ctl, NODE), "the old deck's endpoints stayed"


def test_off_takes_effect_with_the_restart(start, tmp_path):
    image = flash(tmp_path)
    log = tmp_path / "m.log"
    sim, _ctl = matter_on(start, log, "plus", DB_SIM_FLASH=str(image))
    sim.config(matter=False)
    assert sim.status()["matter"] == {"on": False, "running": True, "controllers": 0, "pairing": True}
    sim.stop()
    log.unlink()
    sim.start()
    assert sim.status()["matter"]["running"] is False
    assert sim.api("POST", "/api/input", {"key": 0, "to": "matter"})[0] == 409
    assert not log.exists(), "the stack started although Matter is off"


def test_a_second_deck_numbers_both_names(start, tmp_path):
    _, ctl = matter_on(start, tmp_path / "m.log", "plus", "mini", count=26 + 6)
    nodes = {ep: e["node_label"] for ep, e in ctl.endpoints().items() if e.get("type") == "bridged_node"}
    assert sorted(nodes.values()) == ["Stream Deck + 1", "Stream Deck Mini 2"], nodes
    mini = next(ep for ep, label in nodes.items() if label.startswith("Stream Deck Mini"))
    assert len(switches(ctl, mini)) == 6


def played(sim, body: dict, secs: float = 20) -> dict:
    code, reply = sim.api("POST", "/api/input", body)
    assert code == 202, reply
    assert sim.wait(lambda: not json.loads(sim.api("GET", "/api/input")[1])["running"], secs), sim.log()
    result = json.loads(sim.api("GET", "/api/input")[1])
    assert result["id"] == json.loads(reply)["id"]
    return result


def logged(sim) -> list[tuple[str, int]]:
    return [(e["kind"], e["index"]) for e in json.loads(sim.api("GET", "/api/input/log")[1])]


def test_a_sequence_reaches_matter_on_time_and_names_each_answer(start, tmp_path):
    sim, ctl = matter_on(start, tmp_path / "m.log", "plus", DB_SIM_MATTER_CONTROLLER="answers")
    ctl.events()
    before = logged(sim)
    steps = [
        {"key": 2, "hold_ms": 60, "repeat": 10, "every_ms": 150, "wait_ms": 100},
        {"dial": 0, "press": True, "hold_ms": 800},
    ]
    result = played(sim, {"to": "matter", "steps": steps})
    short, long = NODE + 3, NODE + 49
    want = [(short, e) for e in ("initial_press", "short_release")] * 10
    want += [(long, e) for e in ("initial_press", "long_press", "long_release")]
    assert ctl.events() == want
    assert logged(sim) == before, "Matter's presses reached the board or an app"
    runs = result["runs"]
    assert [(r["step"], r["n"]) for r in runs] == [(0, n) for n in range(10)] + [(1, 0)]
    planned = [150 * n for n in range(10)] + [9 * 150 + 60 + 100]
    late = [r["sent_ms"] - p for r, p in zip(runs, planned, strict=True)]
    assert all(0 <= x < 100 for x in late), late
    assert all(0 <= r["acked_ms"] - r["sent_ms"] < 100 and "error" not in r for r in runs), runs


def test_all_reaches_matter_and_the_board(start, tmp_path):
    sim, ctl = matter_on(start, tmp_path / "m.log", "plus", DB_SIM_MATTER_CONTROLLER="answers")
    ctl.events()
    result = played(sim, {"to": "all", "host": "192.0.2.1", "steps": [{"key": 2}]})
    assert ctl.events() == [(NODE + 3, "initial_press"), (NODE + 3, "short_release")]
    assert logged(sim)[-2:] == [("key_down", 2), ("key_up", 2)]
    assert "acked_ms" in result["runs"][0] and result["runs"][0]["error"] == "no app got it"


@pytest.fixture
def companion():
    srv = FakeCompanion(18994, local_ip())  # on this machine's address, the only one real input may reach
    yield srv
    srv.shutdown()
    srv.server_close()


@pytest.mark.parametrize(
    ("controller", "error"),
    [("", "no controller is subscribed"), ("leaves", "no controller is subscribed"), ("reads", None)],
)
def test_a_press_nobody_confirmed_has_no_answer(start, tmp_path, controller, error):
    sim, _ctl = matter_on(start, tmp_path / "m.log", "plus", DB_SIM_MATTER_CONTROLLER=controller)
    [run] = played(sim, {"to": "matter", "steps": [{"key": 2}]})["runs"]
    assert run.get("error") == error and "acked_ms" not in run


def test_the_first_of_several_controllers_that_answers_counts(start, tmp_path):
    sim, _ctl = matter_on(start, tmp_path / "m.log", "plus", DB_SIM_MATTER_CONTROLLER="leaves,reads,answers")
    [run] = played(sim, {"to": "matter", "steps": [{"key": 2}]})["runs"]
    assert "acked_ms" in run and "error" not in run


def test_a_sequence_does_not_go_on_with_another_deck(start):
    sim = start("plus", "mk2", limit=False)
    sim.act("1 unplug")
    assert sim.wait(lambda: len(sim.status()["decks"]) == 1)
    sim.config(max_decks=1)  # one slot for both
    model = lambda: [d["model"] for d in sim.status()["decks"]]  # noqa: E731
    assert sim.api("POST", "/api/input", {"steps": [{"key": 2, "wait_ms": 5000}, {"key": 3}]})[0] == 202
    time.sleep(0.3)  # the key is up again
    sim.act("0 unplug")
    assert sim.wait(lambda: not model())
    sim.act("1 plug")
    assert sim.wait(lambda: model() == ["Stream Deck MK.2"], 4), model()
    result = lambda: json.loads(sim.api("GET", "/api/input")[1])  # noqa: E731
    assert sim.wait(lambda: not result()["running"], 10)
    assert result()["stopped"] and "the deck is gone" in result()["runs"][1]["error"]


def test_a_stop_and_an_unplugged_deck_leave_no_switch_pressed(start, tmp_path):
    sim, ctl = matter_on(start, tmp_path / "m.log", "plus")
    ctl.events()
    hold = {"to": "matter", "steps": [{"key": 2, "hold_ms": 9000}, {"key": 3}]}
    assert sim.api("POST", "/api/input", hold)[0] == 202
    assert ctl.wait_events(sim, 1) == [(NODE + 3, "initial_press")]
    assert sim.api("POST", "/api/input", hold)[0] == 409, "two sequences at once"
    assert sim.api("DELETE", "/api/input")[0] == 200
    assert ctl.wait_events(sim, 1) in (
        [(NODE + 3, "short_release")],
        [(NODE + 3, "long_press"), (NODE + 3, "long_release")],
    )
    result = lambda: json.loads(sim.api("GET", "/api/input")[1])  # noqa: E731
    assert sim.wait(lambda: not result()["running"]) and result()["stopped"] and len(result()["runs"]) == 1

    assert sim.api("POST", "/api/input", hold | {"steps": [{"key": 2, "hold_ms": 300}, {"key": 3}]})[0] == 202
    assert ctl.wait_events(sim, 1) == [(NODE + 3, "initial_press")]
    sim.act("0 unplug")
    assert ctl.wait_events(sim, 1) == [(NODE + 3, "short_release")]
    assert sim.wait(lambda: not result()["running"]) and result()["stopped"]


def test_pictures_count_for_the_input_before_them(start, tmp_path):
    """The menu opens over the deck while a sequence runs: its pictures belong to the input before it."""
    sim, _ctl = matter_on(start, tmp_path / "m.log", "plus")
    assert sim.api("POST", "/api/input", {"steps": [{"key": 1, "wait_ms": 1500}, {"key": 1}]})[0] == 202
    time.sleep(0.3)
    assert sim.api("POST", "/api/menu")[0] == 200
    result = lambda: json.loads(sim.api("GET", "/api/input")[1])  # noqa: E731
    assert sim.wait(lambda: not result()["running"], 10)
    first = result()["runs"][0]
    assert first["images"] > 0 and 200 < first["first_image_ms"] <= first["last_image_ms"] < 1600, first


def test_a_restart_lets_the_key_go_first(start, tmp_path):
    sim, ctl = matter_on(start, tmp_path / "m.log", "plus")
    ctl.events()
    assert sim.api("POST", "/api/input", {"to": "matter", "steps": [{"key": 2, "hold_ms": 9000}]})[0] == 202
    assert ctl.wait_events(sim, 1) == [(NODE + 3, "initial_press")]
    assert sim.api("POST", "/api/reboot")[0] == 200
    got: list[tuple[int, str]] = []
    assert sim.wait(lambda: got.extend(ctl.events()) or (got and got[-1][1].endswith("release")), 3), got
    sim.stop()  # its process ends at a restart
    sim.start()


def test_an_app_and_matter_get_only_what_is_sent_to_them(start, tmp_path, companion):
    sim, ctl = matter_on(start, tmp_path / "m.log", "plus", DB_SIM_MATTER_CONTROLLER="answers")
    host, port = companion.server_address
    sim.config(satellite=f"{host}:{port}", controller="companion", host="satellite", setup_done=True)
    assert sim.wait(lambda: companion.devices and sim.status()["decks"][0]["writer"] == "satellite", 15), sim.log()
    dev, me = companion.devices[0], real_input_target(sim.status())
    ctl.events()
    presses = lambda: sum(x.startswith("KEY-PRESS") for x in companion.lines)  # noqa: E731
    press = {"steps": [{"key": 2, "repeat": 2, "every_ms": 200}]}

    result = played(sim, press | {"to": "matter"})
    assert ctl.events() == [(NODE + 3, "initial_press"), (NODE + 3, "short_release")] * 2 and presses() == 0
    assert not any("error" in r for r in result["runs"]), result

    result = played(sim, press | {"to": "app", "host": "192.0.2.1"})
    assert presses() == 0 and [r["error"] for r in result["runs"]] == ["no app got it"] * 2

    result = played(sim, press | {"to": "app", "host": me})
    assert ctl.events() == [] and presses() == 4  # two down, two up
    assert not any("error" in r or "acked_ms" in r for r in result["runs"]), result

    # a locked deck keeps presses for its PIN pad
    companion.send(f'LOCKED-STATE DEVICEID="{dev}" LOCKED=1 CHARACTER_COUNT=0 ROTATION=0')
    assert sim.wait(lambda: sim.status()["decks"][0]["locked"], 5)
    assert sim.api("POST", "/api/input", press | {"to": "matter"})[0] == 409
    assert sim.api("POST", "/api/input", {"key": 2, "to": "matter"})[0] == 409
    assert ctl.events() == []


def test_only_a_full_token_presses_for_matter(start, tmp_path):
    sim, ctl = matter_on(start, tmp_path / "m.log", "plus")
    sim.config(setup_done=True)
    ctl.events()

    def token(right: str) -> dict:
        code, body = sim.api("POST", "/api/tokens", {"name": right, "right": right})
        assert code == 200, body
        return {"Authorization": f"Bearer {json.loads(body)['token']}"}

    def post(auth: dict, body: dict) -> int:
        req = urllib.request.Request(f"http://127.0.0.1:{sim.port}/api/input", json.dumps(body).encode(), auth)
        try:
            return urllib.request.urlopen(req, timeout=10).status
        except urllib.error.HTTPError as e:
            return e.code

    def over_socket(auth: dict, body: dict) -> int:
        with connect(f"ws://127.0.0.1:{sim.port}/api/ws", additional_headers=auth) as ws:
            ws.send(json.dumps({"t": "input", "id": 1, **body}))
            while (msg := json.loads(ws.recv(timeout=5)))["t"] != "result":
                pass
            return msg["status"]

    control, full = token("control"), token("full")
    one, steps = {"key": 2}, {"steps": [{"key": 2, "hold_ms": 0}]}
    for send in (post, over_socket):
        for body in (one, steps):
            assert send(control, body | {"to": "matter"}) == 403
            assert send(control, body | {"to": "all", "host": "192.0.2.1"}) == 403
    assert ctl.events() == [] and json.loads(sim.api("GET", "/api/input")[1])["id"] == 0
    for send in (post, over_socket):
        assert send(control, one) == 200
        assert send(control, one | {"to": "app", "host": "192.0.2.1"}) == 200
    assert post(control, steps) == 202
    assert sim.wait(lambda: not json.loads(sim.api("GET", "/api/input")[1])["running"])
    assert post(control, steps | {"to": "app", "host": "192.0.2.1"}) == 202
    assert sim.wait(lambda: not json.loads(sim.api("GET", "/api/input")[1])["running"])
    assert ctl.events() == []
    for send in (post, over_socket):
        assert send(full, one | {"to": "matter"}) == 200
        assert send(full, one | {"to": "all", "host": "192.0.2.1"}) == 200
    assert len(ctl.wait_events(sim, 8)) == 8
    many = {"to": "matter", "steps": [{"key": 2, "hold_ms": 0, "wait_ms": 0, "repeat": 1, "every_ms": 60000}] * 32}
    assert over_socket(full, many) == 202


def test_a_press_without_a_host_that_no_app_took_says_so(start):
    sim = start("plus")
    dismiss_prompt(sim)
    assert not any(s.get("drawing") for s in sim.status()["sources"]), "a real host would get the press"
    [run] = played(sim, {"to": "all", "steps": [{"key": 2}]})["runs"]
    assert run["error"] == "no app got it"


def test_a_single_press_does_not_count_for_the_running_sequence(start, tmp_path):
    sim, ctl = matter_on(start, tmp_path / "m.log", "plus", DB_SIM_MATTER_CONTROLLER="answers")
    ctl.events()
    assert sim.api("POST", "/api/input", {"steps": [{"key": 2, "wait_ms": 1000}]})[0] == 202
    assert sim.api("POST", "/api/input", {"key": 3, "to": "matter"})[0] == 200
    assert sim.api("POST", "/api/input", {"key": 3, "to": "app", "host": "192.0.2.1"})[0] == 200
    assert len(ctl.wait_events(sim, 2)) == 2
    assert sim.wait(lambda: not json.loads(sim.api("GET", "/api/input")[1])["running"])
    [run] = json.loads(sim.api("GET", "/api/input")[1])["runs"]
    assert "acked_ms" not in run and "error" not in run


def test_no_sequence_starts_once_a_restart_is_on_its_way(start):
    sim = start("plus")
    assert sim.api("POST", "/api/reboot")[0] == 200
    assert sim.api("POST", "/api/input", {"steps": [{"key": 2, "hold_ms": 9000}]})[0] == 503
    sim.stop()  # its process ends at a restart
    sim.start()
