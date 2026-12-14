from __future__ import annotations

import asyncio
from collections.abc import Mapping
import contextlib
import ipaddress
import logging
from typing import Any
from urllib.parse import urlsplit

import aiohttp
from homeassistant.config_entries import (
    SOURCE_REAUTH,
    SOURCE_RECONFIGURE,
    SOURCE_USER,
    ConfigEntry,
    ConfigFlow,
    ConfigFlowResult,
)
from homeassistant.const import CONF_HOST, CONF_PASSWORD, CONF_TOKEN
from homeassistant.helpers import instance_id
from homeassistant.helpers.aiohttp_client import async_get_clientsession
from homeassistant.helpers.service_info.zeroconf import ZeroconfServiceInfo
import probatio as vol

from .api import (
    Api,
    AuthError,
    DeckConnectorError,
    HttpsOnlyError,
    NoDeckError,
    PausedError,
    TokenLimitError,
    create_token,
    login_cancel,
    login_request,
    login_state,
)
from .const import DOMAIN

_LOGGER = logging.getLogger(__name__)

ASK_S = 70
POLL_S = 1.0


class NotAccepted(DeckConnectorError):
    pass


class DeckConnectorConfigFlow(ConfigFlow, domain=DOMAIN):
    VERSION = 1

    host: str
    token: str
    name: str = ""
    _pairing: asyncio.Task[str] | None = None
    _moved: ConfigEntry
    _error: str | None = None

    async def async_step_user(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        errors: dict[str, str] = {}
        if user_input is not None:
            self.host = host_of(user_input[CONF_HOST])
            errors["base"] = "cannot_connect"
            try:
                await Api(async_get_clientsession(self.hass), self.host, "").status()
            except AuthError:
                return await self.async_step_auth()
            except HttpsOnlyError:
                errors["base"] = "https_only"
            except DeckConnectorError as err:
                _LOGGER.debug("cannot reach %s: %s", self.host, err)
            else:
                errors["base"] = "not_deckconnector"
        return self.async_show_form(
            step_id="user",
            data_schema=self.add_suggested_values_to_schema(vol.Schema({vol.Required(CONF_HOST): str}), user_input),
            errors=errors,
        )

    async def async_step_zeroconf(self, discovery_info: ZeroconfServiceInfo) -> ConfigFlowResult:
        port = discovery_info.port or 80
        self.host = discovery_info.host if port == 80 else f"{discovery_info.host}:{port}"
        self.name = discovery_info.name.removesuffix(f".{discovery_info.type}")
        self.context["title_placeholders"] = {"name": self.name}
        if board_id := discovery_info.properties.get("id"):
            await self.async_set_unique_id(board_id)
            if entry := self.hass.config_entries.async_entry_for_domain_unique_id(DOMAIN, board_id):
                self._moved = entry
                return await self.async_step_moved()
        return await self.async_step_auth()

    async def async_step_moved(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        """A known board announced at another address. Anyone on the network can announce that, and the API
        key goes out in the clear: so only when the board is gone from the old address, and only after the
        user said so."""
        entry = self._moved
        old = entry.data.get(CONF_HOST)  # an ignored board has none
        if old in (None, self.host) or await self._still_at(entry, old) is not False:
            return self.async_abort(reason="already_configured")
        if user_input is None:
            return self.async_show_form(
                step_id="moved", description_placeholders={"name": entry.title, "host": self.host}
            )
        if await self._still_at(entry, self.host) is not True:
            return self.async_abort(reason="cannot_connect")
        return self.async_update_reload_and_abort(
            entry, data_updates={CONF_HOST: self.host}, reason="reconfigure_successful"
        )

    async def _still_at(self, entry: ConfigEntry, host: str) -> bool | None:
        """True: the board answers there to its key. None: something answers that says neither way, like a
        board that is busy or allows HTTPS only. False: nothing there, another board, or one that does not
        know the key, and a key no board knows is no loss."""
        try:
            status = await Api(async_get_clientsession(self.hass), host, entry.data[CONF_TOKEN]).status()
        except AuthError:
            return False
        except DeckConnectorError as err:
            _LOGGER.debug("%s at %s: %s", entry.title, host, err)
            # ValueError: no JSON, so another device took the address
            gone = (aiohttp.ClientConnectionError, TimeoutError, ValueError)
            return False if isinstance(err.__cause__, gone) else None
        return isinstance(status, dict) and status.get("id") == entry.unique_id

    async def async_step_reauth(self, entry_data: Mapping[str, Any]) -> ConfigFlowResult:
        self.host = entry_data[CONF_HOST]
        self.name = self._get_reauth_entry().title
        return await self.async_step_auth()

    async def async_step_reconfigure(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        entry = self._get_reconfigure_entry()
        self.name = entry.title
        errors: dict[str, str] = {}
        if user_input is not None:
            self.host = host_of(user_input[CONF_HOST])
            self.token = entry.data[CONF_TOKEN]
            try:
                await Api(async_get_clientsession(self.hass), self.host, self.token).status()
            except AuthError:
                return await self.async_step_auth()
            except HttpsOnlyError:
                errors["base"] = "https_only"
            except DeckConnectorError as err:
                _LOGGER.debug("cannot reach %s: %s", self.host, err)
                errors["base"] = "cannot_connect"
            else:
                return await self.async_step_finish()
        return self.async_show_form(
            step_id="reconfigure",
            data_schema=self.add_suggested_values_to_schema(
                vol.Schema({vol.Required(CONF_HOST): str}), user_input or {CONF_HOST: entry.data[CONF_HOST]}
            ),
            errors=errors,
            description_placeholders={"name": self.name},
        )

    async def async_step_auth(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        return self.async_show_menu(
            step_id="auth",
            menu_options=["pair", "password"],
            description_placeholders={"name": self.name or self.host},
        )

    async def async_step_pair(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        if self._pairing is None:
            self._pairing = self.hass.async_create_task(self._pair())
        if not self._pairing.done():
            return self.async_show_progress(
                step_id="pair",
                progress_action="pair",
                progress_task=self._pairing,
                description_placeholders={"name": self.name or self.host},
            )
        task, self._pairing = self._pairing, None
        try:
            self.token = task.result()
        except NoDeckError:
            self._error = "no_deck"
        except TokenLimitError:
            self._error = "too_many_keys"
        except NotAccepted, PausedError:
            self._error = "not_accepted"
        except DeckConnectorError as err:
            _LOGGER.debug("pairing with %s failed: %s", self.host, err)
            self._error = "cannot_connect"
        else:
            return self.async_show_progress_done(next_step_id="finish")
        return self.async_show_progress_done(next_step_id="password")

    async def _pair(self) -> str:
        session = async_get_clientsession(self.hass)
        request = await login_request(session, self.host)
        try:
            for _ in range(ASK_S):
                await asyncio.sleep(POLL_S)
                state, cookie = await login_state(session, self.host, request)
                if state == "accepted" and cookie:
                    break
                if state != "pending":
                    raise NotAccepted
            else:
                raise NotAccepted
        except BaseException:
            await login_cancel(session, self.host, request)
            raise
        return await create_token(session, self.host, await self._token_name(), cookie=cookie)

    async def async_step_password(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        errors = {"base": self._error} if self._error else {}
        self._error = None
        if user_input and CONF_PASSWORD in user_input:
            try:
                self.token = await create_token(
                    async_get_clientsession(self.hass),
                    self.host,
                    await self._token_name(),
                    password=user_input[CONF_PASSWORD],
                )
            except AuthError:
                errors["base"] = "invalid_auth"
            except TokenLimitError:
                errors["base"] = "too_many_keys"
            except DeckConnectorError as err:
                _LOGGER.debug("login at %s failed: %s", self.host, err)
                errors["base"] = "cannot_connect"
            else:
                return await self.async_step_finish()
        return self.async_show_form(
            step_id="password",
            data_schema=vol.Schema({vol.Required(CONF_PASSWORD): str}),
            errors=errors,
            description_placeholders={"name": self.name or self.host},
        )

    async def async_step_finish(self, user_input: dict[str, Any] | None = None) -> ConfigFlowResult:
        try:
            status = await Api(async_get_clientsession(self.hass), self.host, self.token).status()
        except DeckConnectorError as err:
            _LOGGER.warning("cannot read the status of %s: %s", self.host, err)
            return self.async_abort(reason="cannot_connect")
        await self.async_set_unique_id(status["id"], raise_on_progress=False)
        data = {CONF_HOST: self.host, CONF_TOKEN: self.token}
        if self.source in (SOURCE_REAUTH, SOURCE_RECONFIGURE):
            self._abort_if_unique_id_mismatch()
            entry = self._get_reauth_entry() if self.source == SOURCE_REAUTH else self._get_reconfigure_entry()
            return self.async_update_reload_and_abort(entry, data_updates=data)
        # only an address the user typed moves a known board: an announcement could come from anyone
        self._abort_if_unique_id_configured(updates=data if self.source == SOURCE_USER else None)
        return self.async_create_entry(title=status["name"], data=data)

    def async_remove(self) -> None:
        if self._pairing:
            self._pairing.cancel()

    async def _token_name(self) -> str:
        return f"home-assistant-{(await instance_id.async_get(self.hass))[:8]}"


def host_of(text: str) -> str:
    text = text.strip()
    with contextlib.suppress(ValueError):
        return f"[{ipaddress.IPv6Address(text)}]"
    with contextlib.suppress(ValueError):  # an unclosed [
        return urlsplit(text if "://" in text else f"//{text}").netloc.rpartition("@")[2]
    return text
