"""Simulated presses reach Companion and the Elgato App only with "to": "app". Without a "host" that is for a person
at the web UI. Tools name the host, from dbtools.safety.real_input_target, which allows only a host on this machine,
and the bridge forwards a press only while that host draws (see dbtools/safety.py)."""

import re
from ipaddress import ip_address
from pathlib import Path

import pytest

from dbtools.safety import NOBODY, UnsafeBridge, real_input_target
from dbtools.server import local_ip

pytestmark = pytest.mark.sim

TOOLS = Path(__file__).resolve().parents[1]
# "to": "app" and the host right after it, in Python or JSON
SENT = re.compile(r"""["']to["']\s*:\s*["'](app|matter|all)["'](?:\s*,\s*["']host["']\s*:\s*([^\s,}]+))?""")
# "to" set in a way the first pattern cannot follow
HIDDEN = re.compile(r"""\[\s*["']to["']\s*\]\s*=(?!=)|[(,]\s*to\s*=(?!=)|["']to["']\s*:\s*[^\s"']""")


# the same in JavaScript, where the key needs no quotes
SCRIPT = re.compile(r"""\bto\s*:(?!\s*["'`]board\b)|\.to\s*=(?!=)|[{,]\s*to\s*[,}]""")


def sources():
    for pattern in ("*.py", "*.mjs", "*.sh"):
        for f in TOOLS.rglob(pattern):
            if not {".venv", "node_modules"} & set(f.parts) and f.name not in ("safety.py", Path(__file__).name):
                yield f, f.read_text()


def nobody(value: str) -> bool:
    literal = re.match(r"""["']([^"']*)["']""", value)
    try:
        return bool(literal) and ip_address(literal[1]) in NOBODY
    except ValueError:
        return False


def allowed(f: Path, text: str, to: str, host: str | None) -> bool:
    if to != "app":  # no host bounds Matter; the emulated decks have no controller but the test
        return f.parent == TOOLS / "simdeck"
    if not host or nobody(host):
        return bool(host)
    # a literal address can only be someone's real host; anything else must come from the check
    return not re.match(r"""["']""", host) and "real_input_target(" in text


def test_nothing_sends_real_presses_without_the_check():
    offenders = [
        f"{f.relative_to(TOOLS)}: {m[0]}"
        for f, text in sources()
        for m in [*SENT.finditer(text), *HIDDEN.finditer(text), *(SCRIPT.finditer(text) if f.suffix == ".mjs" else [])]
        if f.name != "conftest.py" and (m.re is not SENT or not allowed(f, text, m[1], m[2]))  # conftest: the guard
    ]
    assert not offenders, f"sends real presses without dbtools.safety.real_input_target: {offenders}"


def test_the_scan_sees_every_form():
    tool, checked = TOOLS / "dbtools/x.py", "real_input_target("
    for text, ok in (
        ('{"key": 1, "to": "app", "host": me}', True),
        ('{"to": "app", "host": "192.0.2.1"}', True),
        ('{"to": "app", "host": "192.168.1.15"}', False),
        ('{"to": "app"}', False),
        ('{"to": "app", "key": 1}', False),
        ("{'to': 'matter'}", False),
        ('{"to": "all", "host": me}', False),
    ):
        m = SENT.search(text)
        assert m and allowed(tool, checked, m[1], m[2]) is ok, text
    assert not allowed(tool, "", "app", "me"), "a host nobody checked"
    assert HIDDEN.search('body["to"] = "app"') and HIDDEN.search('dict(key=1, to="app")')
    assert HIDDEN.search("dict(key=1, to=side)")
    assert HIDDEN.search('{"key": 1, "to": side}')
    for text in ("{ key: 1, to: 'app' }", "{ key: 1, to: side }", "{ key: 1, to }", "body.to = 'app'"):
        assert SCRIPT.search(text), text
    assert not SCRIPT.search("{ to: 'board' }")
    assert not SENT.search('{"to": "board"}') and not HIDDEN.search('{"to": "board"}')


@pytest.mark.parametrize("host", ["companion.local:16622", "ws://studio.lan:8765/x", "192.168.1.15"])
@pytest.mark.parametrize("locked", [False, True])
def test_only_this_machine_by_address_is_a_real_target(host, locked):
    source = {"drawing": not locked, "chosen": True, "host": host, "kind": "companion", "via": "satellite"}
    status = {"simulated_input": "local", "sources": [source], "decks": [{"locked": locked}]}
    with pytest.raises(UnsafeBridge):
        real_input_target(status)


def test_a_locked_satellite_on_this_machine_takes_the_pin():
    source = {"drawing": False, "chosen": True, "host": f"{local_ip()}:16622", "kind": "companion", "via": "satellite"}
    status = {"simulated_input": "local", "sources": [source], "decks": [{"locked": False}]}
    with pytest.raises(UnsafeBridge):
        real_input_target(status)
    status["decks"][0]["locked"] = True
    assert real_input_target(status) == local_ip()
    source["chosen"] = False  # a dock host draws: the lock is not this Satellite's to answer
    with pytest.raises(UnsafeBridge):
        real_input_target(status)
