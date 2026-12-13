"""A small surface host: pairs bridges, fills their cache, draws and collects input."""

import asyncio
import contextlib
import itertools
import json
import os
import secrets
import socket
import ssl
import struct
import sys
import time
import urllib.error
import urllib.request
from collections.abc import Callable

import websockets
from websockets.asyncio.server import Server as WsServer
from websockets.asyncio.server import ServerConnection, serve
from websockets.typing import Subprotocol

from . import protocol as p


def now_us() -> int:
    return time.monotonic_ns() // 1000


def local_ip(towards: str = "192.0.2.1") -> str:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect((towards, 9))
        return s.getsockname()[0]


def without_url(servers: list[str], url: str) -> list[str]:
    """The bridge's `servers` without `url`. Every other place keeps its URL and with it its pairing."""
    return ["" if u == url else u for u in servers]


def with_url(servers: list[str], url: str) -> list[str]:
    """`url` in a free one of the two places the bridge uses, after `without_url` dropped an old pairing of it."""
    out = without_url(servers, url)
    if "" not in out[:2]:
        raise RuntimeError(f"both server places are taken ({out[:2]}): free one, their pairings stay untouched")
    out[out.index("")] = url
    return out


def _ask_code() -> str:
    code = os.environ.get("DECKBRIDGE_PAIR_CODE")
    if code or not sys.stdin.isatty():
        return code or ""
    return input("Pairing code on the deck: ").strip()


PORT = 8780  # not 8765: a common default of other local services


def board_code(host: str, auth: str, port: int = PORT) -> Callable[[], str]:
    """Reads the code the bridge shows for the server on `port` from GET /api/pairing/codes, as an admin reads the
    deck. Firmware without that route falls back to DECKBRIDGE_PAIR_CODE or the terminal."""

    def read() -> str:
        for _ in range(20):
            req = urllib.request.Request(
                f"http://{host}/api/pairing/codes", headers={"Authorization": auth, "X-DeckConnector": "1"}
            )
            try:
                with urllib.request.urlopen(req, timeout=10) as r:
                    codes = [c["code"] for c in json.loads(r.read()) if f":{port}/" in c["host"]]
            except urllib.error.HTTPError as e:
                if e.code == 404:
                    break
                codes = []
            except (OSError, ValueError):
                codes = []
            if codes:
                return codes[0]
            time.sleep(0.5)
        return _ask_code()

    return read


class Bridge:
    """One connected bridge."""

    def __init__(self, ws: ServerConnection):
        self.ws = ws
        self.hello: dict = {}
        self.decks: dict[int, dict] = {}
        self.credits: dict[tuple[int, int], p.Credit] = {}
        self.states: dict[int, dict] = {}
        self.errors: list[dict] = []
        self.inputs: asyncio.Queue[p.Input] = asyncio.Queue()
        self.removed: asyncio.Queue[int] = asyncio.Queue()
        self.closed = asyncio.Event()
        self._ids = itertools.count(1)
        self.last_frame = 0
        self._waiting: dict[int, asyncio.Future[p.Shown]] = {}

    @property
    def id(self) -> str:
        return self.hello.get("board", {}).get("id", "?")

    @property
    def pairing(self) -> bool:
        """Not paired yet: the deck shows a code."""
        return bool(self.hello.get("pairing"))

    def target(self, deck: int, kind: str = "key", n: int = 0) -> dict:
        """The n-th target of that kind on the deck."""
        return [t for t in self.decks[deck]["targets"] if t["kind"] == kind][n]

    async def send(self, data: bytes) -> None:
        await self.ws.send(data)

    async def role(self, active: bool = True) -> None:
        await self.send(p.role(active))

    async def put(self, image: bytes, kind: int = p.JPEG) -> bytes:
        """The picture's hash, for `frame`."""
        await self.send(p.put(image, kind))
        return p.digest(image)

    def _expect(self, ident: int) -> asyncio.Future[p.Shown]:
        fut = asyncio.get_running_loop().create_future()
        self._waiting[ident] = fut
        return fut

    async def frame(self, deck: int, shots: list[tuple[int, bytes]]) -> asyncio.Future[p.Shown]:
        """A DRAW of (target, hash), sent without waiting; the future resolves with its SHOWN."""
        ident = self.last_frame = next(self._ids)
        fut = self._expect(ident)
        await self.send(p.draw(deck, ident, shots))
        return fut

    async def show(self, deck: int, shots: list[tuple[int, bytes]], timeout: float = 5) -> p.Shown:
        return await asyncio.wait_for(await self.frame(deck, shots), timeout)

    async def stream(self, deck: int, target: int, image: bytes, kind: int = p.JPEG) -> asyncio.Future[p.Shown]:
        seq = next(self._ids)
        fut = self._expect(seq)
        await self.send(p.stream(deck, target, seq, image, kind))
        return fut

    async def draw(self, deck: int, target: dict, image: bytes, kind: int = p.JPEG) -> p.Shown:
        """One picture on one target: PUT, then DRAW."""
        return await self.show(deck, [(target["id"], await self.put(image, kind))])

    async def _handle(self, msg: p.Input | p.Shown | p.Credit | p.Ping | p.Message | None) -> None:
        if msg is None:
            return
        if isinstance(msg, p.Ping):
            await self.send(p.pong(msg.n))
        elif isinstance(msg, p.Input):
            self.inputs.put_nowait(msg)
        elif isinstance(msg, p.Shown):
            fut = self._waiting.pop(msg.id, None)
            if fut and not fut.done():
                fut.set_result(msg)
        elif isinstance(msg, p.Credit):
            self.credits[msg.deck, msg.display] = msg
        elif msg.type == p.HELLO:
            self.hello = msg.body
            self.decks = {d["deck"]: d for d in msg.body["decks"]}
        elif msg.type == p.DECK_ADDED:
            self.decks[msg.deck] = msg.body
        elif msg.type == p.DECK_REMOVED:
            self.decks.pop(msg.deck, None)
            self.removed.put_nowait(msg.deck)
        elif msg.type == p.STATE:
            self.states[msg.deck] = msg.body
        elif msg.type == p.ERROR:
            self.errors.append(msg.body | {"deck": msg.deck})

    async def run(self) -> None:
        try:
            async for data in self.ws:
                if isinstance(data, bytes):
                    try:
                        await self._handle(p.parse(data))
                    except (ValueError, KeyError, struct.error) as e:  # a broken message, the next may be fine
                        self.errors.append({"code": "host_parse", "message": f"{e}: {data[:32].hex()}", "deck": -1})
        except websockets.ConnectionClosed:
            pass
        finally:
            self.closed.set()
            for fut in self._waiting.values():
                if not fut.done():
                    fut.set_exception(ConnectionError("bridge disconnected"))


def self_signed() -> tuple[ssl.SSLContext, str]:
    """An SSL context with a new P-256 certificate, and that certificate's SHA-256 in hex."""
    import datetime
    import tempfile

    from cryptography import x509
    from cryptography.hazmat.primitives import hashes, serialization
    from cryptography.hazmat.primitives.asymmetric import ec
    from cryptography.x509.oid import NameOID

    key = ec.generate_private_key(ec.SECP256R1())
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "dbtools")])
    now = datetime.datetime.now(datetime.UTC)
    cert = (
        x509.CertificateBuilder()
        .subject_name(name)
        .issuer_name(name)
        .public_key(key.public_key())
        .serial_number(x509.random_serial_number())
        .not_valid_before(now - datetime.timedelta(days=1))
        .not_valid_after(now + datetime.timedelta(days=30))
        .sign(key, hashes.SHA256())
    )
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    with tempfile.NamedTemporaryFile("wb", suffix=".pem") as f:
        f.write(cert.public_bytes(serialization.Encoding.PEM))
        f.write(
            key.private_bytes(
                serialization.Encoding.PEM, serialization.PrivateFormat.PKCS8, serialization.NoEncryption()
            )
        )
        f.flush()
        ctx.load_cert_chain(f.name)
    return ctx, cert.fingerprint(hashes.SHA256()).hex()


class Server:
    def __init__(
        self,
        port: int = PORT,
        name: str = "dbtools",
        ping: bool = True,
        tls: bool = False,
        pair_code: Callable[[], str] | None = None,
        tokens: set[str] | None = None,
        auto_pair: bool = True,
    ):
        """`tls`: wss:// with a certificate made for this run, its SHA-256 in `fingerprint`. `pair_code` reads the
        code on the deck, as an admin would; by default from DECKBRIDGE_PAIR_CODE or asked on the terminal. None
        of it when `auto_pair` is false. `tokens`: the ones it handed out, to share with another
        run on the same port. Tests fill `self.invites` with one-time keys of connection links: a bridge that brings
        one is paired with it in place of the code on its deck; an unknown key pairs with the code."""
        self.port = port
        self.name = name
        self.ping = ping
        self.auto_pair = auto_pair
        self.pair_code = pair_code or _ask_code
        self.tokens: set[str] = set() if tokens is None else tokens
        self.invites: set[str] = set()
        self.bridges: dict[str, Bridge] = {}
        self.connected: asyncio.Queue[Bridge] = asyncio.Queue()
        self.refused = 0
        self._server: WsServer | None = None
        self.ssl: ssl.SSLContext | None = None
        self.fingerprint = ""
        if tls:
            self.ssl, self.fingerprint = self_signed()

    @property
    def url(self) -> str:
        return f"{'wss' if self.ssl else 'ws'}://{local_ip()}:{self.port}/surface"

    async def pair(self, bridge: Bridge, code: str) -> str:
        """Confirm the bridge's code: it gets a token, keeps it and connects again with it."""
        token = secrets.token_urlsafe(24)
        self.tokens.add(token)
        await bridge.send(p.paired(token, code))
        return token

    async def _handler(self, ws: ServerConnection) -> None:
        auth = (ws.request.headers.get("Authorization", "") if ws.request else "").removeprefix("Bearer ")
        key = auth.startswith("dai_")  # as Deck Assistant: a link's key pairs once, it is no token
        if auth and not key and auth not in self.tokens:
            self.refused += 1
            await ws.close(4001, "unknown token")
            return
        bridge = Bridge(ws)
        task = asyncio.create_task(bridge.run())
        for _ in range(500):  # HELLO comes first; a bridge is filed under its board id
            if bridge.hello or bridge.closed.is_set():
                break
            await asyncio.sleep(0.01)
        cache = bridge.hello.get("cache", {})
        if not cache.get("slots") or cache.get("bytes", 0) < 64 * 1024:
            await ws.close(4002, "no usable hello")
            await task
            return
        if key and not bridge.pairing:
            self.refused += 1
            await ws.close(4001, "unknown token")
            await task
            return
        if auth in self.invites:
            self.invites.discard(auth)
            await self.pair(bridge, auth)
        elif bridge.pairing and self.auto_pair:
            await self.pair(bridge, await asyncio.to_thread(self.pair_code))
        self.bridges[bridge.id] = bridge
        await self.connected.put(bridge)
        await task
        if self.bridges.get(bridge.id) is bridge:
            del self.bridges[bridge.id]

    async def start(self) -> "Server":
        self._server = await serve(
            self._handler,
            "0.0.0.0",
            self.port,
            subprotocols=[Subprotocol("deckassistant")],
            max_size=2**22,
            ping_interval=2 if self.ping else None,
            ping_timeout=6,
            ssl=self.ssl,
        )
        return self

    async def stop(self) -> None:
        if self._server:
            self._server.close()
            with contextlib.suppress(Exception):
                await asyncio.wait_for(self._server.wait_closed(), 3)

    async def wait_bridge(self, timeout: float = 30, paired: bool = True) -> Bridge:
        """The next bridge to connect; with `paired`, the next one that came with a token."""
        end = asyncio.get_running_loop().time() + timeout
        while True:
            bridge = await asyncio.wait_for(self.connected.get(), end - asyncio.get_running_loop().time())
            if not paired or not bridge.pairing:
                return bridge
