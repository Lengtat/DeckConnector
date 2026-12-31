# Bench rules

The bench bridge may also be someone's production deck. Companion and the Elgato App behind it can switch real
lights, scenes and more through Home Assistant, MQTT and HTTP. Bench values (bridge address, camera, test Companion,
production settings, switch) live in `~/.config/deckbridge/bench.json`, read by `tools/dbtools/site.py`. Private
bench facts go in `CLAUDE.local.md`, never in the repo.

- Simulated presses (`POST /api/input`, `{"t": "input"}` on `/api/ws`, encoder turns, touches) must never reach a real
  host. Firmware that reports `simulated_input: "local"` in `/api/status` keeps them away from Companion, the Elgato
  App, Satellite and Matter unless the request names them in `"to"`.
- Never send `"to": "app"` without a `"host"` from a test, tool or script: that is for a person at the web UI. Tools
  send `"to": "app", "host": "<ip>"` with the address from `dbtools.safety.real_input_target`, which allows only a
  host on this machine, and the firmware forwards each press only while that host draws.
- `"to": "matter"` and `"to": "all"` reach every controller the bridge is paired with, and no `"host"` limits that.
  Tests send them only to the simulator. `tests/test_input_safety.py` and `conftest.api` enforce this and the rule
  above.
- Never press anything on firmware without that gate: `dbtools.safety.require_input_gate` before the first press.
  `tests/conftest.py` ends the whole run when the bridge lacks it, also after a slot switch.
- Ad-hoc scripts follow the same rules as tests. When in doubt, point them at a dock host or test Companion on this
  machine (`tools/companion-check`, a local Companion container), never at the production Companion.
- After any test, the bridge goes back to its production settings (`production` in the bench file), and the
  production host draws again.
