"""The Bluetooth proxy against hostile and broken messages on /api/ws: the bridge keeps running, the proxy keeps
working, the heap holds. Run with -m ble."""

import asyncio
import contextlib
import json
import random
import time

import pytest
from conftest import status
from test_ble import PEER, listener, peer, proxy_on  # noqa: F401 (pytest uses the fixtures by name)
from websockets.exceptions import ConnectionClosed

pytestmark = pytest.mark.ble

NAMES = [
    "SubscribeBluetoothLEAdvertisementsRequest",
    "UnsubscribeBluetoothLEAdvertisementsRequest",
    "SubscribeBluetoothConnectionsFreeRequest",
    "BluetoothDeviceRequest",
    "BluetoothGATTGetServicesRequest",
    "BluetoothGATTReadRequest",
    "BluetoothGATTReadDescriptorRequest",
    "BluetoothGATTWriteRequest",
    "BluetoothGATTWriteDescriptorRequest",
    "BluetoothGATTNotifyRequest",
    "BluetoothScannerSetModeRequest",
    "BluetoothSetConnectionParamsRequest",
]
FIELDS = ["address", "handle", "request_type", "address_type", "data", "response", "enable", "mode",
          "min_interval", "max_interval", "latency", "timeout"]  # fmt: skip
ODD = [
    None, True, -1, 0, 1, 2**16, 2**48 - 1, 2**64, -(2**63), 1e308, "x", "", "%s%n%s", "A" * 600, [], {},
    [1, [2, [3]]], "////", "====", "AAAA" * 200, str(PEER),
]  # fmt: skip

BROKEN = [
    "not json",
    "{",
    '{"t":"ble"}',
    '{"t":"ble","m":42}',
    json.dumps({"t": "ble", "m": "BluetoothGATTWriteRequest", "address": str(PEER), "handle": 3, "data": "!!!!"}),
    json.dumps({"t": "ble", "m": "BluetoothGATTWriteRequest", "address": PEER, "handle": 3, "data": "A" * 1400}),
    json.dumps({"t": "ble", "m": "BluetoothDeviceRequest", "address": PEER, "request_type": 255}),
    '{"t":"ble","m":"BluetoothDeviceRequest","address":0,"request_type":5}',
    '{"t":"ble","m":"BluetoothDeviceRequest","address":-5,"request_type":5,"address_type":9}',
    json.dumps(
        {"t": "ble", "m": "BluetoothSetConnectionParamsRequest", "address": PEER, "min_interval": -1, "timeout": 99999}
    ),
    "[" * 200 + "]" * 200,
    '{"t":"ble","m":"' + "B" * 1500 + '"}',
]


def message(rnd: random.Random) -> str:
    msg = {"t": "ble", "m": rnd.choice(NAMES)}
    for key in rnd.sample(FIELDS, rnd.randint(0, 6)):
        msg[key] = rnd.choice(ODD) if rnd.random() < 0.6 else rnd.randint(0, 300)
    if rnd.random() < 0.3:
        msg["address"] = PEER
    return json.dumps(msg)


def test_broken_and_random_messages_leave_the_proxy_working(peer):  # noqa: F811
    async def fuzz() -> None:
        # the board may close this client over its garbage; what counts is how the board does afterwards
        with contextlib.suppress(ConnectionClosed, ConnectionResetError):
            await attack()
        await asyncio.sleep(3)
        async with listener() as b:  # the proxy still does its job
            assert (await b.connect())["connected"]
            await b.disconnect()

    async def attack() -> None:
        async with listener() as a:
            reader = asyncio.create_task(a.listen(600))  # a client that reads: one that does not is closed
            for text in BROKEN:
                await a.ws.send(text)
            rnd = random.Random(1234)
            for _ in range(1500):  # under the proxy's 50 a second, or it drops them unread
                await a.ws.send(message(rnd))
                await asyncio.sleep(0.025)
            await asyncio.sleep(5)
            reader.cancel()

    before = status()
    asyncio.run(fuzz())
    time.sleep(3)
    after = status()
    assert after["uptime_s"] > before["uptime_s"], "no restart"
    assert after["bluetooth_proxy"]["state"] == "on"
    assert after["memory"]["heap_free"] > before["memory"]["heap_free"] - 4096, (before["memory"], after["memory"])
    assert after["memory"]["heap_min_free"] > 20000, after["memory"]


def test_a_flood_closes_only_that_socket():
    async def flood() -> None:
        with contextlib.suppress(ConnectionClosed, ConnectionResetError):  # it is closed, that is the point
            async with listener() as a:
                for _ in range(2000):
                    await a.ws.send(
                        json.dumps({"t": "ble", "m": "BluetoothGATTReadRequest", "address": PEER, "handle": 3})
                    )
                await asyncio.sleep(3)
        async with listener() as b:
            assert (await b.connect())["connected"], "the next client is served"
            await b.disconnect()

    before = status()["uptime_s"]
    asyncio.run(flood())
    assert status()["uptime_s"] > before


def test_a_frame_over_the_limit_closes_only_that_socket():
    async def big() -> None:
        async with listener() as a:
            await a.ws.send(json.dumps({"t": "ble", "m": "BluetoothGATTWriteRequest", "data": "A" * 4000}))
            with pytest.raises(Exception):  # noqa: B017 (the board closes the socket; how websockets reports it varies)
                await a.listen(3)
                await a.ws.send("{}")
                await a.ws.recv()

    before = status()["uptime_s"]
    asyncio.run(big())
    assert status()["uptime_s"] >= before
