"""A server that speaks garbage or another protocol never hangs the board: it stays alive, its API answers, and it
draws again for a good server afterwards."""

import asyncio
import base64
import hashlib
import os
import random
import struct
import time

import pytest
from conftest import dismiss_prompt
from test_surface import PORT, deck_code, paired_bridge, solid

from dbtools import protocol as p
from dbtools.server import Bridge, Server

BAD_PORT = PORT + 7


def frame(op: int, payload: bytes, declared: int | None = None) -> bytes:
    """A server frame (unmasked); `declared` claims another length than the payload has."""
    n = len(payload) if declared is None else declared
    head = bytes([0x80 | op])
    if n < 126:
        head += bytes([n])
    elif n < 65536:
        head += bytes([126]) + struct.pack(">H", n)
    else:
        head += bytes([127]) + struct.pack(">Q", n)
    return head + payload


def api_ok(sim) -> float:
    t0 = time.monotonic()
    code, _ = sim.api("GET", "/api/status", timeout=5)
    assert code == 200
    return time.monotonic() - t0


async def answers_while(sim, task) -> None:
    """The API keeps answering within 2 s while `task` runs, and once after it."""
    while not task.done():
        assert await asyncio.to_thread(api_ok, sim) < 2
        await asyncio.sleep(0.2)
    await task
    assert await asyncio.to_thread(api_ok, sim) < 2


async def draws(bridge: Bridge) -> None:
    key = bridge.target(0)
    shown = await bridge.draw(0, key, solid(key["w"], key["h"], (220, 20, 20)))
    assert shown.us > 0, bridge.errors


async def random_bytes(bridge: Bridge) -> None:
    rnd = random.Random(1)
    for _ in range(300):
        await bridge.send(rnd.randbytes(rnd.randrange(0, 600)))  # whole frames of any type and body
    for _ in range(20):
        if bridge.ws.transport.is_closing():  # the board hung up on it, as it should
            break
        bridge.ws.transport.write(rnd.randbytes(4096))  # and no framing at all
        await asyncio.sleep(0.05)


async def bad_bodies(bridge: Bridge) -> None:
    for kind, body in [
        (p.PUT, b"\x00"),
        (p.PUT, bytes([0]) + bytes(32)),  # an empty image
        (p.PUT, bytes([0]) + bytes(32) + bytes(3 * 1024 * 1024)),  # larger than any image
        (p.EVICT, struct.pack("<H", 5) + bytes(32)),
        (p.DRAW, struct.pack("<IH", 1, 64) + bytes(10)),
        (p.DRAW, struct.pack("<IH", 2, 65) + bytes(65 * 33)),
        (p.STREAM, b"\x00\x01"),
        (p.DISPLAY, bytes(1000)),
        (p.DISPLAY, b"\xff\xff"),
        (p.ROLE, b""),
        (p.PAIRED, bytes(300)),
        (p.PONG, b""),
    ]:
        await bridge.send(p.msg(kind, 0 if kind in (p.DRAW, p.STREAM) else p.BOARD, body))
    await asyncio.sleep(0.5)
    # a frame that claims far more than it brings, then silence: the board gives up on it
    bridge.ws.transport.write(frame(0x2, p.msg(p.PUT, p.BOARD, b"\x00" + bytes(32)), declared=1 << 40))
    await asyncio.sleep(25)


async def text_frames(bridge: Bridge) -> None:
    for i in range(200):
        await bridge.ws.send(f'{{"t": "hello", "n": {i}}}')
    await asyncio.sleep(0.5)


@pytest.mark.parametrize("attack", [random_bytes, bad_bodies, text_frames], ids=lambda f: f.__name__)
async def test_a_paired_server_that_sends_garbage(start, attack):
    srv = await Server(PORT, ping=False).start()
    try:
        sim, bridge = await paired_bridge(start, srv, "mk2")
        await draws(bridge)
        await answers_while(sim, asyncio.create_task(attack(bridge)))
        if not bridge.closed.is_set():
            await draws(bridge)  # still one session: what it understood goes on
            await bridge.ws.close()
        again = await srv.wait_bridge(30)
        await again.role(True)
        await draws(again)
    finally:
        await srv.stop()


async def bad_server(answer) -> asyncio.Server:
    async def handle(reader: asyncio.StreamReader, writer: asyncio.StreamWriter) -> None:
        try:
            request = (await reader.readuntil(b"\r\n\r\n")).decode()
            lines = request.split("\r\n")
            key = next(ln.split(":", 1)[1].strip() for ln in lines if ln.startswith("Sec-WebSocket-Key"))
            await answer(writer, key)
            await reader.read()
        except (OSError, asyncio.IncompleteReadError):
            pass
        finally:
            writer.close()

    return await asyncio.start_server(handle, "127.0.0.1", BAD_PORT)


async def refused(writer: asyncio.StreamWriter, key: str) -> None:
    writer.write(b"HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\n\r\n")
    await writer.drain()


async def other_protocol(writer: asyncio.StreamWriter, key: str) -> None:
    accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest())
    writer.write(
        b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        b"Sec-WebSocket-Accept: " + accept + b"\r\nSec-WebSocket-Protocol: other\r\n\r\n"
    )
    for _ in range(50):  # another protocol's messages, some of them with our type numbers
        writer.write(frame(0x2, bytes([0x01, 0xFF, 0, 0]) + os.urandom(40)))
        writer.write(frame(0x2, bytes([p.DRAW, 0, 0, 0]) + os.urandom(100)))
        writer.write(frame(0x1, b'{"type": "hello"}'))
    await writer.drain()


async def no_protocol(writer: asyncio.StreamWriter, key: str) -> None:
    accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest())
    writer.write(
        b"HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
        b"Sec-WebSocket-Accept: " + accept + b"\r\n\r\n"
    )
    await writer.drain()


async def silent(writer: asyncio.StreamWriter, key: str) -> None:
    await asyncio.sleep(30)  # takes the connection and never answers the upgrade


@pytest.mark.parametrize("answer", [refused, other_protocol, no_protocol, silent], ids=lambda f: f.__name__)
async def test_a_server_that_is_not_one(start, answer):
    bad = await bad_server(answer)
    srv = await Server(PORT, ping=False).start()
    try:
        sim = start("mk2")
        await asyncio.to_thread(dismiss_prompt, sim)
        url = f"ws://127.0.0.1:{BAD_PORT}/surface"
        await asyncio.to_thread(sim.config, servers=[url], controller="server", setup_done=True)
        for _ in range(10):
            assert await asyncio.to_thread(api_ok, sim) < 2
            await asyncio.sleep(0.5)
        assert await asyncio.to_thread(sim.wait, lambda: sim.status()["sources"][0]["error"], 10), sim.status()
        if answer is not silent:
            assert "another protocol" in sim.status()["sources"][0]["error"], sim.status()
        srv.pair_code = lambda: deck_code(sim)
        await asyncio.to_thread(sim.config, servers=[f"ws://127.0.0.1:{PORT}/surface"])
        bridge = await srv.wait_bridge(30)
        await bridge.role(True)
        await draws(bridge)
    finally:
        bad.close()
        await srv.stop()
