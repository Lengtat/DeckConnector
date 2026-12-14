"""Encoding of the deck protocol, see https://deckconnector.com/docs/own-server."""

import hashlib
import struct
from dataclasses import dataclass
from enum import IntEnum

import cbor2

PUT, EVICT, DISPLAY, PONG = 0x03, 0x04, 0x07, 0x0C
ROLE, DRAW, STREAM, PAIRED = 0x40, 0x41, 0x42, 0x43
HELLO, INPUT, SHOWN, PING = 0x80, 0x83, 0x86, 0x8E
CREDIT, DECK_ADDED, DECK_REMOVED, STATE, ERROR = 0xC0, 0xC1, 0xC2, 0xC3, 0xFF
BOARD = 0xFF
JPEG, PNG, BMP = 0, 1, 7
ALL = 0xFFFF

_HDR = struct.Struct("<BBH")
_SHOWN = struct.Struct("<II")
_CREDIT = struct.Struct("<BI")
_INPUT = struct.Struct("<IQBBhHHHH")


class InputKind(IntEnum):
    KEY_DOWN = 0
    KEY_UP = 1
    ENCODER_TURN = 2
    ENCODER_DOWN = 3
    ENCODER_UP = 4
    TOUCH_TAP = 5
    TOUCH_LONG = 6
    TOUCH_SWIPE = 7


@dataclass(frozen=True)
class Input:
    deck: int
    seq: int
    usb_time_us: int
    kind: InputKind
    index: int
    value: int
    x: int
    y: int
    x2: int
    y2: int


@dataclass(frozen=True)
class Shown:
    deck: int
    id: int
    us: int


@dataclass(frozen=True)
class Credit:
    deck: int
    display: int
    bytes: int


@dataclass(frozen=True)
class Ping:
    n: int


@dataclass(frozen=True)
class Message:
    """A CBOR message (HELLO, DECK_ADDED, STATE, ERROR) or DECK_REMOVED."""

    type: int
    deck: int
    body: dict


def digest(image: bytes) -> bytes:
    """The name of a picture in the board's cache."""
    return hashlib.sha256(image).digest()


def msg(kind: int, deck: int, payload: bytes = b"") -> bytes:
    return _HDR.pack(kind, deck, 0) + payload


def role(active: bool) -> bytes:
    return msg(ROLE, BOARD, bytes([int(active)]))


def put(image: bytes, kind: int = JPEG) -> bytes:
    return msg(PUT, BOARD, bytes([kind]) + digest(image) + image)


def evict(hashes: list[bytes] | None = None) -> bytes:
    """None: every picture."""
    if hashes is None:
        return msg(EVICT, BOARD, struct.pack("<H", ALL))
    return msg(EVICT, BOARD, struct.pack("<H", len(hashes)) + b"".join(hashes))


def draw(deck: int, draw_id: int, shots: list[tuple[int, bytes]]) -> bytes:
    """`shots` are (target, hash)."""
    items = b"".join(bytes([t]) + h for t, h in shots)
    return msg(DRAW, deck, struct.pack("<IH", draw_id, len(shots)) + items)


def stream(deck: int, target: int, seq: int, image: bytes, kind: int = JPEG) -> bytes:
    return msg(STREAM, deck, struct.pack("<BIB", target, seq, kind) + image)


def display(brightness: int, deck: int = BOARD) -> bytes:
    return msg(DISPLAY, deck, cbor2.dumps({"brightness": brightness, "asleep": False}))


def pong(n: int) -> bytes:
    return msg(PONG, BOARD, struct.pack("<I", n))


def paired(token: str, code: str) -> bytes:
    return msg(PAIRED, BOARD, cbor2.dumps({"token": token, "code": code}))


def parse(data: bytes) -> Input | Shown | Credit | Ping | Message | None:
    """None for a type this host does not know."""
    kind, deck, _ = _HDR.unpack_from(data)
    body = data[_HDR.size :]
    if kind == INPUT:
        if not 14 <= len(body) <= _INPUT.size or len(body) % 2:  # half a field is malformed
            raise ValueError(f"INPUT of {len(body)} bytes")
        seq, t, k, index, value, x, y, x2, y2 = _INPUT.unpack(body.ljust(_INPUT.size, b"\0"))
        return Input(deck, seq, t, InputKind(k), index, value, x, y, x2, y2)
    if kind == SHOWN:
        return Shown(deck, *_SHOWN.unpack(body))
    if kind == CREDIT:
        return Credit(deck, *_CREDIT.unpack(body))
    if kind == PING:
        return Ping(*struct.unpack("<I", body))
    if kind in (HELLO, DECK_ADDED, STATE, ERROR):
        return Message(kind, deck, cbor2.loads(body))
    if kind == DECK_REMOVED and not body:
        return Message(kind, deck, {})
    if kind == DECK_REMOVED:
        raise ValueError("DECK_REMOVED with a body")
    return None
