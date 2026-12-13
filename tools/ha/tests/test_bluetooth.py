import asyncio
import base64
import json

from aioesphomeapi.core import (
    APIConnectionError,
    BluetoothConnectionDroppedError,
    BluetoothConnectionParamsAPIError,
    BluetoothGATTAPIError,
    TimeoutAPIError,
)
from aioesphomeapi.model import BluetoothScannerMode, BluetoothScannerState
import pytest
from test_setup import setup

from conftest import PLUS, status
from custom_components.deckconnector.bluetooth import BluetoothProxy

PEER = 0xDC1ED59639C6


class Board:
    """The board's side of the socket: what the proxy sent, and answers fed back."""

    def __init__(self, hass, entry):
        self.sent: list[dict] = []
        self.new = asyncio.Event()
        self.proxy = BluetoothProxy(hass, entry, "14:c1:9f:02:11:5e", self.receive)

    def receive(self, text: str) -> None:
        self.sent.append(json.loads(text))
        self.new.set()

    async def asked(self, m: str, **fields) -> dict:
        """The last message sent, once it is `m` with these fields. Taken: the next call waits for a new one."""
        async with asyncio.timeout(2):
            while not (self.sent and self.sent[-1]["m"] == m and fields.items() <= self.sent[-1].items()):
                self.new.clear()
                await self.new.wait()
        found = self.sent[-1]
        self.sent.clear()
        return found

    def answer(self, m: str, **fields):
        self.proxy.handle({"t": "ble", "m": m, **fields})


@pytest.fixture
def board(hass, entry):
    return Board(hass, entry)


async def connected(board, cache=False):
    states = []
    task = asyncio.create_task(
        board.proxy.bluetooth_device_connect(PEER, lambda *s: states.append(s), has_cache=cache, address_type=0)
    )
    ask = await board.asked("BluetoothDeviceRequest")
    assert ask["request_type"] == (4 if cache else 5) and ask["address_type"] == 0
    board.answer("BluetoothDeviceConnectionResponse", address=PEER, connected=True, mtu=247, error=0)
    await task
    return states


async def test_connect_reports_the_state_and_a_drop(board):
    states = await connected(board)
    assert states == [(True, 247, 0)]
    board.answer("BluetoothDeviceConnectionResponse", address=PEER, connected=False, mtu=0, error=0x13)
    assert states[-1] == (False, 0, 0x13)


async def test_a_connect_that_times_out_disconnects(board):
    connect = board.proxy.bluetooth_device_connect(PEER, lambda *s: None, timeout=0.05, address_type=0)
    task = asyncio.create_task(connect)
    await board.asked("BluetoothDeviceRequest", request_type=5)
    await board.asked("BluetoothDeviceRequest", request_type=1)  # once the connect timed out
    board.answer("BluetoothDeviceConnectionResponse", address=PEER, connected=False, mtu=0, error=0)
    with pytest.raises(TimeoutAPIError):
        await task


async def test_services_come_in_parts(board):
    await connected(board)
    task = asyncio.create_task(board.proxy.bluetooth_gatt_get_services(PEER))
    await board.asked("BluetoothGATTGetServicesRequest")
    gap = {"short_uuid": 0x1800, "handle": 1, "characteristics": []}
    custom = {
        "uuid": [11579880552922959201, 11015677541996188595],
        "handle": 20,
        "characteristics": [
            {"uuid": [1, 2], "handle": 22, "properties": 0x1E, "descriptors": [{"short_uuid": 0x2902, "handle": 23}]}
        ],
    }
    board.answer("BluetoothGATTGetServicesResponse", address=PEER, services=[gap])
    board.answer("BluetoothGATTGetServicesResponse", address=PEER, services=[custom])
    board.answer("BluetoothGATTGetServicesDoneResponse", address=PEER)
    services = (await task).services
    assert [s.uuid for s in services] == [
        "00001800-0000-1000-8000-00805f9b34fb",
        "a0b40002-926d-4d61-98df-8c5c62ee53b3",
    ]
    chr = services[1].characteristics[0]
    assert (chr.handle, chr.properties, chr.descriptors[0].uuid) == (22, 0x1E, "00002902-0000-1000-8000-00805f9b34fb")


async def test_read_write_and_their_errors(board):
    await connected(board)
    read = asyncio.create_task(board.proxy.bluetooth_gatt_read(PEER, 22))
    await board.asked("BluetoothGATTReadRequest")
    board.answer("BluetoothGATTReadResponse", address=PEER, handle=21, data=base64.b64encode(b"other").decode())
    board.answer("BluetoothGATTReadResponse", address=PEER, handle=22, data=base64.b64encode(b"\x01\x02").decode())
    assert await read == bytearray(b"\x01\x02")

    write = asyncio.create_task(board.proxy.bluetooth_gatt_write(PEER, 22, b"hi", True))
    ask = await board.asked("BluetoothGATTWriteRequest")
    assert base64.b64decode(ask["data"]) == b"hi" and ask["response"] is True
    board.answer("BluetoothGATTErrorResponse", address=PEER, handle=22, error=3)
    with pytest.raises(BluetoothGATTAPIError, match="3"):
        await write

    sent = len(board.sent)
    await board.proxy.bluetooth_gatt_write(PEER, 22, b"x", False)  # no answer to wait for
    assert len(board.sent) == sent + 1

    read = asyncio.create_task(board.proxy.bluetooth_gatt_read(PEER, 22))
    await board.asked("BluetoothGATTReadRequest")
    board.answer("BluetoothDeviceConnectionResponse", address=PEER, connected=False, mtu=0, error=0x08)
    with pytest.raises(BluetoothConnectionDroppedError):
        await read


async def test_notifications_until_stopped_or_dropped(board):
    await connected(board)
    got = []
    task = asyncio.create_task(board.proxy.bluetooth_gatt_start_notify(PEER, 22, lambda h, d: got.append((h, d))))
    ask = await board.asked("BluetoothGATTNotifyRequest")
    assert ask["enable"] is True
    board.answer("BluetoothGATTNotifyResponse", address=PEER, handle=22)
    stop, _ = await task
    board.answer("BluetoothGATTNotifyDataResponse", address=PEER, handle=22, data=base64.b64encode(b"\x07").decode())
    board.answer("BluetoothGATTNotifyDataResponse", address=PEER, handle=30, data=base64.b64encode(b"\x08").decode())
    assert got == [(22, bytearray(b"\x07"))]
    await stop()
    assert (await board.asked("BluetoothGATTNotifyRequest"))["enable"] is False
    board.answer("BluetoothGATTNotifyDataResponse", address=PEER, handle=22, data=base64.b64encode(b"\x09").decode())
    assert len(got) == 1


async def test_adverts_and_slots_reach_their_subscribers(board):
    adverts, slots = [], []
    board.proxy.subscribe_bluetooth_le_raw_advertisements(adverts.append)
    board.proxy.subscribe_bluetooth_connections_free(lambda *s: slots.append(s))
    assert [m["m"] for m in board.sent] == [
        "SubscribeBluetoothLEAdvertisementsRequest",
        "SubscribeBluetoothConnectionsFreeRequest",
    ]
    board.answer("adv", a=[[PEER, 0, -60, base64.b64encode(b"\x02\x01\x06").decode()]])
    board.answer("BluetoothConnectionsFreeResponse", free=2, limit=3, allocated=[PEER])
    adv = adverts[0].advertisements[0]
    assert (adv.address, adv.address_type, adv.rssi, adv.data) == (PEER, 0, -60, b"\x02\x01\x06")
    assert type(adv.data) is bytes  # habluetooth's compiled parser takes bytes only
    assert slots == [(2, 3, [PEER])]


async def test_a_lost_socket_fails_what_waits(board):
    await connected(board)
    read = asyncio.create_task(board.proxy.bluetooth_gatt_read(PEER, 22))
    await board.asked("BluetoothGATTReadRequest")
    board.proxy.stop()
    with pytest.raises(APIConnectionError):
        await read


async def test_scanner_state_and_mode(board):
    states = []
    board.proxy.subscribe_bluetooth_scanner_state(states.append)
    assert not board.sent, "only a local handler: the board sends its state after an advert subscription"
    board.answer("BluetoothScannerStateResponse", state=2, mode=1, configured_mode=1)
    assert (states[0].state, states[0].mode, states[0].configured_mode) == (
        BluetoothScannerState.RUNNING,
        BluetoothScannerMode.ACTIVE,
        BluetoothScannerMode.ACTIVE,
    )
    board.proxy.bluetooth_scanner_set_mode(BluetoothScannerMode.PASSIVE)
    assert board.sent[-1] == {"t": "ble", "m": "BluetoothScannerSetModeRequest", "mode": 0}


async def test_pair_unpair_and_clear_cache(board):
    await connected(board)
    pair = asyncio.create_task(board.proxy.bluetooth_device_pair(PEER))
    await board.asked("BluetoothDeviceRequest", request_type=2)
    board.answer("BluetoothDevicePairingResponse", address=PEER, paired=True, error=0)
    assert (await pair).paired

    pair = asyncio.create_task(board.proxy.bluetooth_device_pair(PEER))
    await board.asked("BluetoothDeviceRequest", request_type=2)
    board.answer("BluetoothDeviceConnectionResponse", address=PEER, connected=False, mtu=0, error=0x13)
    with pytest.raises(BluetoothConnectionDroppedError):
        await pair

    for call, request_type, answer in (
        (board.proxy.bluetooth_device_unpair, 3, "BluetoothDeviceUnpairingResponse"),
        (board.proxy.bluetooth_device_clear_cache, 6, "BluetoothDeviceClearCacheResponse"),
    ):
        task = asyncio.create_task(call(PEER))
        await board.asked("BluetoothDeviceRequest", request_type=request_type)
        board.answer(answer, address=PEER, success=True, error=0)
        assert (await task).success


async def test_connection_params_and_their_error(board):
    await connected(board)
    task = asyncio.create_task(board.proxy.bluetooth_device_set_connection_params(PEER, 6, 12, 0, 400))
    ask = await board.asked("BluetoothSetConnectionParamsRequest")
    assert (ask["min_interval"], ask["max_interval"], ask["latency"], ask["timeout"]) == (6, 12, 0, 400)
    board.answer("BluetoothSetConnectionParamsResponse", address=PEER, error=0)
    await task
    task = asyncio.create_task(board.proxy.bluetooth_device_set_connection_params(PEER, 6, 12, 0, 400))
    await board.asked("BluetoothSetConnectionParamsRequest")
    board.answer("BluetoothSetConnectionParamsResponse", address=PEER, error=0x85)
    with pytest.raises(BluetoothConnectionParamsAPIError):
        await task


async def test_a_reload_for_new_firmware_leaves_no_proxy_behind(hass, entry, aioclient_mock, socket, monkeypatch):
    """The reload unloads at once, before the message that set it off has been handled to its end."""
    live = []

    class Proxy:
        def __init__(self, *args):
            self.address = args[2]

        def start(self, device_id):
            live.append(self)

        def stop(self):
            live.remove(self)

    monkeypatch.setattr("custom_components.deckconnector.bluetooth.BluetoothProxy", Proxy)
    hass.config.components.add("bluetooth")
    await setup(hass, entry, aioclient_mock, socket, PLUS)
    on = {"bluetooth_proxy": {"state": "on", "address": "14:c1:9f:02:11:5e"}}
    await socket.queue.put({"t": "state", **status(PLUS), **on})
    await hass.async_block_till_done()
    assert len(live) == 1
    await socket.queue.put({"t": "state", **status(PLUS), **on, "firmware": "v9.9.9"})
    await hass.async_block_till_done()
    assert live == []
