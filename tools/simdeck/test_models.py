import json
import time

import pytest
from conftest import DISPLAY, MODELS, chord, dismiss_prompt, shot

EXPECT = {  # model name, keys, encoders, touch strip
    "original": ("Stream Deck", 15, 0, False),
    "mk2": ("Stream Deck MK.2", 15, 0, False),
    "xl": ("Stream Deck XL", 32, 0, False),
    "mini": ("Stream Deck Mini", 6, 0, False),
    "neo": ("Stream Deck Neo", 10, 0, False),
    "plus": ("Stream Deck +", 8, 4, True),
    "plus-xl": ("Stream Deck + XL", 36, 6, True),
    "pedal": ("Stream Deck Pedal", 3, 0, False),
    "module6": ("Stream Deck 6 Module", 6, 0, False),
    "module15": ("Stream Deck 15 Module", 15, 0, False),
    "module32": ("Stream Deck 32 Module", 32, 0, False),
    "mirabox-293v3": ("Stream Dock 293V3", 15, 0, False),
    "mirabox-n4": ("Stream Dock N4", 14, 5, False),
}


def lit(img) -> int:
    return sum(1 for p in img.convert("L").get_flattened_data() if p > 40)


@pytest.mark.parametrize("model", MODELS)
def test_the_deck_comes_up_and_shows_the_ui(start, model):
    sim = start(model)
    name, keys, encoders, strip = EXPECT[model]
    deck = sim.status()["decks"][0]
    assert (deck["model"], deck["keys"], deck["encoders"]) == (name, keys, encoders)
    assert deck["dock"] == model.startswith(("original", "mk2", "xl", "mini", "neo", "plus", "pedal", "module"))
    if model == "pedal":
        assert deck["width"] == 0  # the web page hides everything the deck would show by this
        code, body = sim.api("GET", f"/api/screen.jpg?deck={deck['serial']}")
        assert code == 404, body
        return
    _, desc = sim.screen(0)
    assert bool(desc["touch"]) == strip
    assert sim.wait(lambda: len(sim.shown(0)) >= 1), "the deck took no image"
    assert lit(shot(sim, 0, f"{model}-prompt")) > 500
    dismiss_prompt(sim)
    time.sleep(1)
    assert lit(shot(sim, 0, f"{model}-home")) > 500


@pytest.mark.parametrize("model", DISPLAY)
def test_the_menu_chord_opens_the_menu(start, model):
    sim = start(model)
    dismiss_prompt(sim)
    chord(sim, True)
    time.sleep(2.4)
    chord(sim, False)
    assert sim.wait(lambda: sim.status()["menu_open"], 3), "the chord did not open the menu"
    time.sleep(0.5)
    shot(sim, 0, f"{model}-menu")


@pytest.mark.parametrize("model", ["mk2", "plus"])
def test_a_chord_cut_short_by_an_unplug_opens_no_menu(start, model):
    sim = start(model)
    dismiss_prompt(sim)
    chord(sim, True)
    time.sleep(0.3)
    sim.act("0 unplug", "0 plug")
    time.sleep(2.5)
    assert not sim.status()["menu_open"]


def test_the_menu_closes_when_its_deck_goes(start):
    sim = start("mk2", "mini")
    dismiss_prompt(sim)
    chord(sim, True)
    time.sleep(2.4)
    chord(sim, False)
    assert sim.wait(lambda: sim.status()["menu_open"], 3)
    sim.act("0 unplug")
    assert sim.wait(lambda: not sim.status()["menu_open"], 3), "the menu stays open on a deck that is gone"


@pytest.mark.parametrize("model", ["mk2", "mini", "neo", "plus", "mirabox-n4"])
def test_the_screen_goes_dark_and_a_press_wakes_it(start, model):
    sim = start(model)
    dismiss_prompt(sim)
    sim.config(screen_off_s=10, setup_done=True)  # the home screen with its menu key, not the welcome
    bright = sim.decks / "0/brightness"
    assert sim.wait(lambda: bright.read_text() == "0", 15), "the deck stayed lit"
    keys = sim.screen(0)[1]["keys"]
    menu = sum(k["y"] == keys[0]["y"] for k in keys) - 1  # the home screen's menu key, last of the top row
    sim.tap(0, menu)
    assert sim.wait(lambda: bright.read_text() not in ("0", "-1"), 3), "a press did not wake it"
    time.sleep(0.5)
    assert not sim.status()["menu_open"], "the waking press opened the menu"


def test_only_a_reconnect_counts_as_a_recovery(start):
    """A deck that hangs within 10 s of a reconnect waits for the next one: that wait is no recovery (#148)."""
    sim = start("mk2", "mini")
    dismiss_prompt(sim)
    sim.act("0 stuck")
    assert sim.wait(lambda: not sim.status()["decks"], 5), "the hung deck was not reconnected"
    assert sim.wait(lambda: len(sim.status()["decks"]) == 2, 10)
    assert sim.status()["counters"]["usb_recoveries"] == 1
    sim.act("1 stuck", "1 stuck")
    time.sleep(1)
    st = sim.status()
    assert len(st["decks"]) == 2 and st["counters"]["usb_recoveries"] == 1


def test_image_ids_start_somewhere_new_each_boot(start):
    """Browsers keep an image under its id for an hour, so an id must not name another picture after a restart."""

    def first_id():
        images = sim.wait(lambda: sim.screen(0)[1]["images"], 10)
        return min(int(i["url"].rsplit("/", 1)[1].split(".")[0]) for i in images)

    sim = start("mk2")
    before = first_id()
    sim.stop()
    sim.start()
    assert abs(first_id() - before) > 100_000


def test_the_screen_names_the_neo_info_bar(start):
    sim = start("neo")
    _, desc = sim.screen(0)
    assert not desc["touch"] and len(desc["strips"]) == 1, desc


def test_a_waiting_deck_stops_counting_as_dark_once_it_is_in(start):
    sim = start("mk2", "mini", "neo", limit=False)
    assert sim.wait(lambda: sim.status()["decks_over_limit"] == 1, 10)
    sim.config(max_decks=3)
    st = sim.wait(lambda: len((s := sim.status())["decks"]) == 3 and s, 10)
    assert st and st["decks_over_limit"] == 0, st and st["decks_over_limit"]


def test_a_board_without_wifi_reports_neither_wifi_nor_bluetooth(start):
    board = start("plus", DB_SIM_NO_WLAN="1")
    st = board.status()
    assert st["network"].keys() == {"lan"}
    assert "bluetooth_proxy" not in st
    for call in (("GET", "/api/wifi/scan"), ("POST", "/api/wifi/join", {"ssid": "studio", "pass": "simulated-pass"})):
        code, body = board.api(*call)
        assert (code, json.loads(body)["error"]) == (409, "no Wi-Fi on this board")
    both = start("plus").status()
    assert {"lan", "wlan", "ap"} <= both["network"].keys() and "bluetooth_proxy" in both
