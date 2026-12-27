"""Read-only local Katmed integration; requires agreed firmware snapshot endpoint."""
from asyncio import CancelledError
import ssl
from functools import partial
import aiohttp
from homeassistant.exceptions import ConfigEntryNotReady
from homeassistant.const import EVENT_HOMEASSISTANT_STOP
from .client import KatmedClient, _finish_session_operation
from .const import DOMAIN, PLATFORMS, CONF_CA_FILE, CONF_TLS_NAME
from .coordinator import KatmedCoordinator

async def _close_session(client, session):
    async def close():
        try:
            if client is not None:
                await client.logout()
        finally:
            await session.close()

    # The HTTP connector can still be closing after logout has completed.
    await _finish_session_operation(close())

async def async_setup_entry(hass, entry):
    try:
        context = await hass.async_add_executor_job(partial(ssl.create_default_context, cafile=entry.data.get(CONF_CA_FILE) or None))
    except OSError:
        raise ConfigEntryNotReady("TLS trust configuration unavailable") from None
    session = aiohttp.ClientSession(cookie_jar=aiohttp.DummyCookieJar(), trust_env=False)
    client = None
    try:
        client = KatmedClient(session, entry.data["host"], entry.data["password"], context, entry.data.get(CONF_TLS_NAME))
        coordinator = KatmedCoordinator(hass, entry, client)
        await coordinator.async_config_entry_first_refresh()
        hass.data.setdefault(DOMAIN, {})[entry.entry_id] = (coordinator, session)
        await hass.config_entries.async_forward_entry_setups(entry, PLATFORMS)
        async def close_on_stop(_event):
            await _close_session(client, session)
        entry.async_on_unload(hass.bus.async_listen_once(EVENT_HOMEASSISTANT_STOP, close_on_stop))
    except BaseException as setup_error:
        hass.data.get(DOMAIN, {}).pop(entry.entry_id, None)
        try:
            await _close_session(client, session)
        except (Exception, CancelledError) as close_error:
            setup_error.add_note(f"Session close failed during setup ({type(close_error).__name__})")
        raise
    return True

async def async_unload_entry(hass, entry):
    if not await hass.config_entries.async_unload_platforms(entry, PLATFORMS):
        return False
    coordinator, session = hass.data[DOMAIN].pop(entry.entry_id)
    await _close_session(coordinator.client, session)
    return True
