from __future__ import annotations

from typing import Any

from homeassistant.components.switch import SwitchEntity
from homeassistant.const import EntityCategory
from homeassistant.core import HomeAssistant
from homeassistant.helpers.entity_platform import AddConfigEntryEntitiesCallback

from .coordinator import DeckConnectorConfigEntry
from .entity import BoardEntity

PARALLEL_UPDATES = 1


async def async_setup_entry(
    hass: HomeAssistant, entry: DeckConnectorConfigEntry, async_add_entities: AddConfigEntryEntitiesCallback
) -> None:
    coordinator = entry.runtime_data
    switches: list[SwitchEntity] = [ScreenSwitch(coordinator, "screen")]
    if "bluetooth_proxy" in coordinator.data:
        switches.append(ProxySwitch(coordinator, "bluetooth_proxy"))
    async_add_entities(switches)


class ScreenSwitch(BoardEntity, SwitchEntity):
    @property
    def is_on(self) -> bool:
        return not self.coordinator.data.get("screen_off")

    async def async_turn_on(self, **kwargs: Any) -> None:
        await self.call("POST", "/api/screen", {"on": True})

    async def async_turn_off(self, **kwargs: Any) -> None:
        await self.call("POST", "/api/screen", {"on": False})


class ProxySwitch(BoardEntity, SwitchEntity):
    """Home Assistant's Bluetooth proxy on the board; the board restarts to turn it on or off."""

    _attr_entity_category = EntityCategory.CONFIG

    @property
    def is_on(self) -> bool:
        proxy: dict[str, str] = self.coordinator.data.get("bluetooth_proxy") or {}
        return proxy.get("state", "off") != "off"

    async def async_turn_on(self, **kwargs: Any) -> None:
        await self.call("PUT", "/api/config", {"bluetooth_proxy": True})

    async def async_turn_off(self, **kwargs: Any) -> None:
        await self.call("PUT", "/api/config", {"bluetooth_proxy": False})
