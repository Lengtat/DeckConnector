"""What a client on the network puts on the deck: after a No there, the same address waits a minute."""

import http.client
import json
import socket
import time
import urllib.error
import urllib.request

import pytest
from conftest import dismiss_prompt, drawn_since, pictures

YES, NO = 1, 2


def ask(sim, source: str) -> tuple[int, dict]:
    """A login request from `source`, past the 3 s between two requests of anyone."""
    for _ in range(5):
        c = http.client.HTTPConnection("127.0.0.1", sim.port, timeout=10, source_address=(source, 0))
        c.request("POST", "/api/login/request", body=b'{"who": "simdeck"}', headers={"X-DeckConnector": "1"})
        r = c.getresponse()
        reply = json.loads(r.read())
        if r.status != 429 or reply.get("code") == "paused":
            return r.status, reply
        time.sleep(1)
    raise AssertionError("still 429 after 5 s")


def state(sim, rid: str) -> str:
    c = http.client.HTTPConnection("127.0.0.1", sim.port, timeout=10)
    c.request("GET", f"/api/login/request/{rid}")
    return json.loads(c.getresponse().read())["state"]


def answer(sim, key: int, rid: str) -> str:
    assert sim.wait(lambda: sim.status()["menu_open"], 5), "the deck does not ask"
    time.sleep(1.2)  # Yes counts a second after the question came up
    sim.tap(0, key)
    return sim.wait(lambda: (s := state(sim, rid)) != "pending" and s, 5)


def test_a_no_on_the_deck_holds_off_that_address_and_a_yes_does_not(start):
    sim = start("plus")
    dismiss_prompt(sim)
    sim.config(setup_done=True)
    code, reply = ask(sim, "127.0.0.2")
    assert code == 200, reply
    assert answer(sim, NO, reply["id"]) == "denied"
    code, reply = ask(sim, "127.0.0.2")
    assert (code, reply.get("code")) == (429, "paused") and 58 <= reply["retry"] <= 60, reply
    code, reply = ask(sim, "127.0.0.3")
    assert code == 200, f"another address may still ask: {reply}"
    assert answer(sim, YES, reply["id"]) == "accepted"
    assert ask(sim, "127.0.0.3")[0] == 200, "a Yes holds nobody off"


def test_a_yes_in_the_first_second_lets_nobody_in(start):
    """The question covers a host's keys: a press on its way to the key below must not answer it."""
    sim = start("plus")
    dismiss_prompt(sim)
    sim.config(setup_done=True)
    code, reply = ask(sim, "127.0.0.2")
    assert code == 200, reply
    assert sim.wait(lambda: sim.status()["menu_open"], 5), "the deck does not ask"
    sim.tap(0, YES)
    time.sleep(0.5)
    assert state(sim, reply["id"]) == "pending"
    assert answer(sim, YES, reply["id"]) == "accepted"


def key_get(sim, token: str, path: str) -> int:
    req = urllib.request.Request(f"http://127.0.0.1:{sim.port}{path}", headers={"Authorization": f"Bearer {token}"})
    try:
        return urllib.request.urlopen(req).status
    except urllib.error.HTTPError as e:
        return e.code


@pytest.mark.parametrize("model", ["plus", "plus-xl"])  # the XL has no image for the whole screen
def test_an_api_key_never_gets_the_picture_of_the_menu(start, model):
    """The menu shows the web password. Closed, its picture stays the deck's until the next one is drawn."""
    sim = start(model)
    dismiss_prompt(sim)
    sim.config(setup_done=True)
    token = json.loads(sim.api("POST", "/api/tokens", {"name": "key", "right": "control"})[1])["token"]
    head = f"Host: x\r\nAuthorization: Bearer {token}\r\n"
    for _ in range(3):
        before = pictures(sim, 0)
        s = socket.create_connection(("127.0.0.1", sim.port), timeout=5)
        s.sendall(f"POST /api/menu HTTP/1.1\r\n{head}Content-Length: 0\r\n\r\n".encode())
        assert b"200 OK" in s.recv(4096)
        assert sim.wait(lambda before=before: drawn_since(sim, 0, before), 5), "the deck draws no menu"
        time.sleep(0.3)
        urls = [i["url"] for i in json.loads(sim.api("GET", "/api/screen")[1])["images"]]
        asks = "".join(f"GET {u} HTTP/1.1\r\n{head}\r\n" for u in ["/api/screen.jpg", "/api/screen", *urls])
        s.sendall(f"DELETE /api/menu HTTP/1.1\r\n{head}\r\n{asks}".encode())
        replies = b""
        while replies.count(b"HTTP/1.1 ") < 3 + len(urls) and (more := s.recv(65536)):
            replies += more
        s.close()
        assert replies.count(b"HTTP/1.1 200") == 1, replies[:300]  # the close alone
        assert sim.wait(lambda: key_get(sim, token, "/api/screen.jpg") == 200, 5), "the key sees the deck no more"
    # the password page fills the strip with one image, the home screen after it with two
    assert post(sim, "/api/password/show", "127.0.0.6")[0] == 200
    assert sim.wait(lambda: key_get(sim, token, "/api/screen.jpg") == 403, 5)
    time.sleep(0.5)
    sim.tap(0, 0)
    assert sim.wait(lambda: key_get(sim, token, "/api/screen.jpg") == 200, 5), "the key sees the deck no more"


def test_an_api_key_does_not_get_the_menu_of_a_deck_that_is_gone(start):
    sim = start("mk2")
    dismiss_prompt(sim)
    sim.config(setup_done=True)
    token = json.loads(sim.api("POST", "/api/tokens", {"name": "key", "right": "control"})[1])["token"]
    assert sim.api("POST", "/api/menu")[0] == 200
    time.sleep(0.5)
    urls = [i["url"] for i in json.loads(sim.api("GET", "/api/screen")[1])["images"]]
    sim.act("0 unplug")
    assert urls and sim.wait(lambda: not sim.status()["decks"], 5)
    assert {key_get(sim, token, u) for u in urls} <= {403, 404}


def post(sim, path: str, source: str) -> tuple[int, dict]:
    c = http.client.HTTPConnection("127.0.0.1", sim.port, timeout=10, source_address=(source, 0))
    c.request("POST", path, body=b"", headers={"X-DeckConnector": "1"})
    r = c.getresponse()
    return r.status, json.loads(r.read())


def test_hide_on_the_password_page_and_cancel_on_the_reset_page_hold_off_that_address(start):
    sim = start("plus")
    dismiss_prompt(sim)
    sim.config(setup_done=True)
    for path, key in (("/api/password/show", 0), ("/api/password/reset", 3)):  # any key hides; Cancel is the 4th
        assert post(sim, path, "127.0.0.6")[0] == 200
        assert sim.wait(lambda: sim.status()["menu_open"], 5), f"{path}: the deck shows nothing"
        time.sleep(0.3)
        sim.tap(0, key)
        assert sim.wait(lambda: not sim.status()["menu_open"], 5), f"{path}: the page stays"
        code, reply = post(sim, path, "127.0.0.6")
        assert (code, reply.get("code")) == (429, "paused"), (path, reply)


def dock_from(source: str) -> None:
    s = socket.create_connection(("127.0.0.1", 5343), timeout=3, source_address=(source, 0))
    time.sleep(0.3)
    s.close()


def test_a_dock_host_refused_on_the_deck_asks_again_only_a_minute_later(start):
    sim = start("plus")
    dismiss_prompt(sim)
    sim.config(setup_done=True, dock_paired_only=True)
    dock_from("127.0.0.2")  # the first host gets in while none is known
    assert sim.api("POST", "/api/dock", {"pairing": 0})[0] == 200
    before = pictures(sim, 0)
    dock_from("127.0.0.4")
    assert sim.wait(lambda: sim.status()["pairing"]["request"] == "127.0.0.4", 5), sim.status()["pairing"]
    assert sim.wait(lambda: drawn_since(sim, 0, before), 5), "the deck does not ask"
    time.sleep(0.3)
    sim.tap(0, NO)
    assert sim.wait(lambda: sim.status()["pairing"]["request"] is None, 5)
    dock_from("127.0.0.4")
    time.sleep(0.5)
    assert sim.status()["pairing"]["request"] is None, "a refused host covers the deck again at once"
    dock_from("127.0.0.5")
    assert sim.wait(lambda: sim.status()["pairing"]["request"] == "127.0.0.5", 5), "another host may still ask"
