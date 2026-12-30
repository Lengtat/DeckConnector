"""What a person sees on the glass of a Stream Deck +, one display behind keys and strip: every picture it took over
USB, painted in the order it came."""

import asyncio
import json
import re

import zxingcpp
from conftest import pictures
from PIL import Image, ImageFilter
from test_surface import PORT, deck_code, paired_bridge, solid

from dbtools.server import Server

RED, BLUE = (220, 20, 20), (20, 40, 230)


def glass(sim) -> Image.Image:
    keys = json.loads(sim.api("GET", "/api/screen")[1])["keys"]
    taken = []
    for f in (sim.decks / "0").glob("*.jpg"):
        at = [int(n) for n in re.findall(r"\d+", f.name)]
        if f.name.startswith("key"):
            x, y = keys[at[0]]["x"], keys[at[0]]["y"]
        else:  # the strip's own pictures count from its corner
            x, y = (at[0], at[1] + 380) if at else (0, 0)
        taken.append((f.stat().st_mtime_ns, f.name != "lcd.jpg", f, (x, y)))
    img = Image.new("RGB", (800, 480))
    for _, _, f, at in sorted(taken):
        img.paste(Image.open(f).convert("RGB"), at)
    return img


def share(img: Image.Image, color: tuple[int, int, int]) -> float:
    """The part of the picture in about that colour."""
    colors = img.convert("RGB").getcolors(img.width * img.height)
    near = sum(n for n, c in colors if all(abs(a - b) < 60 for a, b in zip(c, color, strict=True)))
    return near / (img.width * img.height)


async def test_a_picture_reaches_the_glass_and_is_back_after_a_replug(start):
    srv = await Server(PORT).start()
    try:
        sim, bridge = await paired_bridge(start, srv, "plus")
        full, strip = bridge.target(0, "full"), bridge.target(0, "strip")
        assert (await bridge.draw(0, full, solid(full["w"], full["h"], RED))).us > 0, bridge.errors
        assert await asyncio.to_thread(sim.wait, lambda: share(glass(sim), RED) > 0.99, 5)
        assert (await bridge.draw(0, strip, solid(strip["w"], strip["h"], BLUE))).us > 0, bridge.errors

        def both() -> bool:
            img = glass(sim)
            return share(img.crop((0, 380, 800, 480)), BLUE) > 0.98 and share(img.crop((0, 0, 800, 370)), RED) > 0.98

        assert await asyncio.to_thread(sim.wait, both, 5), "the strip is not blue under red keys"
        await asyncio.to_thread(sim.act, "0 unplug")
        assert await asyncio.wait_for(bridge.removed.get(), 5) == 0
        for f in pictures(sim, 0):
            f.unlink()  # the glass is dark without power
        await asyncio.to_thread(sim.act, "0 plug")
        assert await asyncio.to_thread(sim.wait, lambda: sim.status()["decks"], 5), "the deck did not come back"
        assert await asyncio.to_thread(sim.wait, both, 10), "the picture did not come back by itself"
    finally:
        await srv.stop()


async def test_a_new_host_starts_on_a_black_display(start):
    """One that draws only its keys must not show what the host before it painted around them."""
    a = await Server(PORT, "a").start()
    b = await Server(PORT + 1, "b").start()
    try:
        sim, painter = await paired_bridge(start, a, "plus")
        b.pair_code = lambda: deck_code(sim, 1)
        await asyncio.to_thread(
            sim.config, servers=[f"ws://127.0.0.1:{PORT}/surface", f"ws://127.0.0.1:{PORT + 1}/surface"]
        )
        keys = await b.wait_bridge(20)
        full = painter.target(0, "full")
        assert (await painter.draw(0, full, solid(full["w"], full["h"], RED))).us > 0, painter.errors
        assert await asyncio.to_thread(sim.wait, lambda: share(glass(sim), RED) > 0.99, 5)
        await keys.role(True)
        assert await asyncio.to_thread(sim.wait, lambda: sim.status()["decks"][0]["writer"] == "server2", 5)
        for n in range(8):
            key = keys.target(0, "key", n)
            assert (await keys.draw(0, key, solid(key["w"], key["h"], BLUE))).us > 0, keys.errors
        assert await asyncio.to_thread(sim.wait, lambda: share(glass(sim), BLUE) > 0.2, 5), "no keys"
        assert share(glass(sim), RED) == 0, "the previous host's picture is still there"
    finally:
        await a.stop()
        await b.stop()


def test_a_phone_can_read_the_setup_wlans_code_from_the_deck(start):
    sim = start("plus", DB_SIM_VIA_AP="1")

    def code() -> str:
        """As a phone sees it: tilted and a little out of focus."""
        photo = glass(sim).rotate(7, expand=True, fillcolor=(60, 60, 60)).filter(ImageFilter.GaussianBlur(0.8))
        return next((r.text for r in zxingcpp.read_barcodes(photo) if r.text.startswith("WIFI:")), "")

    assert sim.wait(code, 5), "no code to read"
    assert code() == "WIFI:T:WPA;S:deckconnector-sim;P:abcd2345;;"
    assert "abcd2345" not in sim.log(), "the setup WLAN password is in the log"
