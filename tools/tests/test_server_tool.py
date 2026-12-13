"""dbtools.server offline: the pairing code read from the bridge's API."""

import http.server
import json
import threading

import pytest

from dbtools.server import board_code

pytestmark = pytest.mark.sim


def board(answer: int, codes: list) -> str:
    class Api(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            ok = self.path == "/api/pairing/codes" and self.headers["Authorization"] == "Basic x"
            body = json.dumps(codes).encode() if ok and answer == 200 else b"{}"
            self.send_response(answer if ok else 401)
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, *a):
            pass

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Api)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    return f"127.0.0.1:{srv.server_address[1]}"


def test_the_code_of_this_port_and_no_other():
    codes = [
        {"host": "ws://10.0.0.2:8780/surface", "code": "111111"},
        {"host": "ws://10.0.0.2:8781/surface", "code": "222222"},
    ]
    assert board_code(board(200, codes), "Basic x", 8781)() == "222222"


def test_firmware_without_the_route_falls_back_to_the_environment(monkeypatch):
    monkeypatch.setenv("DECKBRIDGE_PAIR_CODE", "333333")
    assert board_code(board(404, []), "Basic x")() == "333333"
