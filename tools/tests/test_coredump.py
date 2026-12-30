"""The coredump over the API. The crash itself needs a test build, see .github/CONTRIBUTING.md."""

import json
import time

import pytest
from conftest import api, status, wait_for_bridge


def test_a_dump_can_be_read_and_cleared():
    code, body = api("GET", "/api/coredump")
    assert code in (200, 404), body
    assert api("DELETE", "/api/coredump")[0] == 200
    assert api("GET", "/api/coredump")[0] == 404


def test_a_crash_leaves_a_dump_and_no_rollback():
    routes = json.loads(api("GET", "/api")[1])
    if not any(r["path"] == "/api/debug/crash" for r in routes):
        pytest.skip("not a DB_DEBUG_CRASH test build")
    before = status()["firmware"]
    api("DELETE", "/api/coredump")
    api("POST", "/api/debug/crash")
    time.sleep(5)
    wait_for_bridge(60)
    dump = json.loads(api("GET", "/api/coredump")[1])
    assert dump["task"] == "httpd" and dump["mcause"] == 7, dump  # the store to address 0
    assert status()["firmware"] == before, "a crash on a confirmed image must not roll back"
    assert status()["boot"]["reason"] == "crash"
    assert api("GET", "/api/log?boot=prev")[0] == 200, "the log before the crash is gone"


def test_a_silent_wlan_chip_restarts_the_bridge():
    routes = json.loads(api("GET", "/api")[1])
    if not any(r["path"] == "/api/debug/wlan-chip" for r in routes):
        pytest.skip("not a DB_DEBUG_CRASH test build")
    if not status()["network"].get("wlan", {}).get("ip"):
        pytest.skip("the bridge notices a silent chip by asking it for the WLAN signal: needs a joined WLAN")
    start = time.time()
    api("POST", "/api/debug/wlan-chip")
    while time.time() - start < 90:  # three RSSI requests in a row time out (5 s each), then it restarts
        try:
            s = status()
            if s["uptime_s"] < time.time() - start:
                break
        except OSError:
            pass
        time.sleep(1)
    else:
        api("POST", "/api/reboot")  # frees the chip's reset line, so the bench keeps its WLAN
        raise AssertionError("still on the boot from before the WLAN chip went silent")
    assert s["boot"]["reason"] in ("restart", "crash"), s["boot"]
    if "the WLAN chip stopped answering" not in api("GET", "/api/log?boot=prev")[1].decode(errors="replace"):
        pytest.skip("esp_hosted restarted the bridge first: the restart path did not run")
