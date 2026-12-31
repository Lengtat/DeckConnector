"""Simulated presses must never reach a host whose buttons switch real devices.

On 2026-11-06 a test sent 150 presses while Companion drew, and Home Assistant switched lights, scenes and a vacuum
519 times in 40 s. Firmware that reports `simulated_input: "local"` keeps simulated input away from Companion, the
Elgato App, Satellite and Matter unless the request names them in "to". Every test and tool that presses checks
`require_input_gate` first, and sends "to": "app" only with the "host" from `real_input_target`.
"""

import ipaddress
from urllib.parse import urlparse

from dbtools.server import local_ip
from dbtools.site import PRODUCTION


class UnsafeBridge(RuntimeError):
    pass


# RFC 5737 documentation addresses: no host has one, so a press bound to it can reach nobody.
NOBODY = ipaddress.ip_network("192.0.2.0/24")


def require_input_gate(status: dict) -> None:
    if status.get("simulated_input") != "local":
        raise UnsafeBridge(
            f"firmware {status.get('firmware')} passes simulated presses on to Companion and the Elgato App. "
            "Deploy firmware that reports simulated_input=local before pressing anything."
        )


def host_addr(host: str) -> str:
    """The address in a source's host: "addr", "addr:port" or a ws:// or wss:// URL."""
    return (urlparse(host).hostname or "") if "://" in host else host.split(":")[0]


def real_input_target(status: dict) -> str:
    """The address of the drawing host, if presses may go to it: only a host on this test machine. A deck
    locked by Companion shows its own PIN pad, and its digits go to that Companion."""
    require_input_gate(status)
    locked = any(d.get("locked") for d in status.get("decks", []))
    pad = [s for s in status["sources"] if locked and s.get("via") == "satellite" and s.get("chosen")]
    drawing = pad or [s for s in status["sources"] if s.get("drawing")]
    if len(drawing) != 1:
        raise UnsafeBridge(f"no single drawing host: {drawing}")
    host = drawing[0]["host"]
    addr = host_addr(host)
    try:
        mine = bool(addr) and ipaddress.ip_address(addr) == ipaddress.ip_address(local_ip())
    except ValueError:  # a host name: it may resolve anywhere
        mine = False
    if not mine:
        raise UnsafeBridge(f"{drawing[0]['kind']} at {host} draws: real presses go only to a host on this machine")
    return addr


def settings_to_restore(cfg: dict) -> dict:
    """What a run sets back: what it found, unless that is a test controller a killed run left behind."""
    if cfg["controller"] == "server":
        return dict(PRODUCTION)
    return {k: cfg.get(k, "") for k in PRODUCTION}
