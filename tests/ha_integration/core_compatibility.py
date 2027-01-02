"""Actual Core lifecycle fixture for isolated Home Assistant environments.

No HA server is started. Device HTTP is replaced at the client boundary;
outbound connect/DNS operations are forbidden. Existing adapter tests remain separate.
"""
import asyncio
from dataclasses import replace
from datetime import datetime, timezone
from importlib.metadata import version
import json
from pathlib import Path
import shutil
import socket
import sys
import tempfile
import unittest
from unittest.mock import AsyncMock, patch

import aiohttp

from homeassistant import config_entries, loader
from homeassistant.core import HomeAssistant
from homeassistant.helpers import area_registry as ar, device_registry as dr, entity_registry as er
from homeassistant.helpers import frame

SOURCE = Path(__file__).resolve().parents[2] / 'integrations/homeassistant/custom_components'

class ActualCoreCompatibility(unittest.IsolatedAsyncioTestCase):
    async def test_actual_configflow_entities_events_failure_reauth_and_unload(self):
        self.assertIn(version('homeassistant'), ('2026.10.2', '2026.12.2', '2026.12.3'))
        with tempfile.TemporaryDirectory(prefix='katmed-ha-core-') as directory:
            shutil.copytree(SOURCE, Path(directory) / 'custom_components')
            sys.path.insert(0, directory)
            hass = HomeAssistant(directory)
            hass.config.skip_pip = True
            loader.async_setup(hass)
            frame.async_setup(hass)
            hass.config_entries = config_entries.ConfigEntries(hass, {})
            await hass.config_entries.async_initialize()
            dr.async_setup(hass)
            await ar.async_load(hass)
            await dr.async_load(hass)
            await er.async_load(hass)
            from custom_components.katmed_esp.client import KatmedClient, CannotConnect, InvalidAuth
            from custom_components.katmed_esp.protocol import Snapshot

            snapshot = Snapshot.parse({
                'schema_version': 1, 'device_id': '000000000001', 'boot_id': '1',
                'alarm_active': False, 'alarm_severity': 'none', 'boot_notice': True,
                'next_due': None, 'last_dose': None, 'last_dose_known': False,
                'emergency_button_sequence': 0,
            })
            data = {'host': '192.0.2.1', 'password': 'synthetic-only',
                    'tls_server_name': 'katmed-synthetic.local'}
            def no_network(*args, **kwargs):
                raise AssertionError('Live connection or DNS forbidden in Core fixture')

            try:
                with patch.object(socket.socket, 'connect', no_network), \
                     patch.object(socket.socket, 'connect_ex', no_network), \
                     patch.object(socket.socket, 'bind', no_network), \
                     patch.object(socket.socket, 'listen', no_network), \
                     patch.object(socket, 'create_connection', no_network), \
                     patch.object(socket, 'getaddrinfo', no_network), \
                     patch.object(KatmedClient, 'read', AsyncMock(return_value=snapshot)) as read:
                    flow = hass.config_entries.flow
                    abandoned = await flow.async_init('katmed_esp', context={'source': 'user'})
                    close_started = asyncio.Event()
                    release_connector = asyncio.Event()

                    class DelayedConnector(aiohttp.TCPConnector):
                        async def close(self, *, abort_ssl=False):
                            close_started.set()
                            await release_connector.wait()
                            await super().close(abort_ssl=abort_ssl)

                    connector = DelayedConnector()
                    probe_session = aiohttp.ClientSession(connector=connector)
                    try:
                        with patch.object(aiohttp, 'ClientSession', return_value=probe_session):
                            validation = asyncio.create_task(flow.async_configure(abandoned['flow_id'], data))
                            closing = asyncio.create_task(close_started.wait())
                            try:
                                await asyncio.wait((closing, validation), return_when=asyncio.FIRST_COMPLETED)
                                if validation.done():
                                    await validation
                                    self.fail('Validation ended before the connector started closing')
                                validation.cancel('wizard closed')
                                await asyncio.sleep(0)
                                validation.cancel('wizard still closing')
                                release_connector.set()
                                with self.assertRaisesRegex(asyncio.CancelledError, '^wizard closed$'):
                                    await validation
                            finally:
                                release_connector.set()
                                closing.cancel()
                                await asyncio.gather(closing, validation, return_exceptions=True)
                        self.assertIsNone(probe_session.connector)
                        self.assertEqual(hass.config_entries.async_entries('katmed_esp'), [])
                    finally:
                        if not probe_session.closed:
                            await probe_session.close()
                        if any(item['flow_id'] == abandoned['flow_id'] for item in flow.async_progress()):
                            flow.async_abort(abandoned['flow_id'])

                    # Real loader, flow manager, validation, entry setup and platforms.
                    form = await hass.config_entries.flow.async_init('katmed_esp', context={'source': 'user'})
                    self.assertEqual(form['type'], 'form')
                    self.assertEqual(form['step_id'], 'user')
                    class FailingCloseSession:
                        def __init__(self, session):
                            self.session = session

                        async def close(self):
                            await self.session.close()
                            raise OSError('synthetic transport cleanup failure')

                    for validation_error, expected in ((InvalidAuth, 'invalid_auth'), (None, 'cannot_connect')):
                        read.side_effect = validation_error
                        async with aiohttp.ClientSession() as failed_probe:
                            with patch.object(aiohttp, 'ClientSession', return_value=FailingCloseSession(failed_probe)):
                                rejected = await flow.async_configure(form['flow_id'], data)
                            self.assertTrue(failed_probe.closed)
                        self.assertEqual(rejected['errors'], {'base': expected})
                        self.assertEqual(hass.config_entries.async_entries('katmed_esp'), [])
                    read.side_effect = None
                    created = await hass.config_entries.flow.async_configure(form['flow_id'], data)
                    self.assertEqual(created['type'], 'create_entry')
                    entry = created['result']
                    await hass.async_block_till_done()
                    self.assertEqual(entry.state, config_entries.ConfigEntryState.LOADED)
                    self.assertEqual(len(hass.states.async_all()), 7)
                    coordinator, session = hass.data['katmed_esp'][entry.entry_id]
                    states = {state.entity_id: state for state in hass.states.async_all()}
                    event_id = next(key for key in states if key.startswith('event.'))
                    alarm_id = next(key for key in states if key.endswith('_alarm') and key.startswith('binary_sensor.'))
                    last_id = next(key for key in states if key.endswith('_last_dose') and key.startswith('sensor.'))
                    self.assertEqual(hass.states.get(event_id).state, 'unknown')
                    self.assertEqual(hass.states.get(last_id).state, 'unknown')
                    self.assertEqual(hass.states.get(alarm_id).state, 'off')

                    duplicate = await hass.config_entries.flow.async_init('katmed_esp', context={'source': 'user'})
                    duplicate = await hass.config_entries.flow.async_configure(duplicate['flow_id'], data)
                    self.assertEqual(duplicate['type'], 'abort')
                    self.assertEqual(duplicate['reason'], 'already_configured')

                    # No emergency from medical ACK, rendering, or clock-only state.
                    medical = replace(snapshot, boot_notice=False, last_dose_known=True,
                                      last_dose=datetime(2026, 10, 23, tzinfo=timezone.utc))
                    read.return_value = medical
                    await coordinator.async_refresh(); await hass.async_block_till_done()
                    self.assertEqual(hass.states.get(event_id).state, 'unknown')
                    read.return_value = replace(medical, alarm_active=True, alarm_severity='red')
                    await coordinator.async_refresh(); await hass.async_block_till_done()
                    self.assertEqual(hass.states.get(event_id).state, 'unknown')
                    emergency = replace(medical, emergency_button_sequence=1)
                    read.return_value = emergency
                    await coordinator.async_refresh(); await hass.async_block_till_done()
                    first_event = hass.states.get(event_id)
                    self.assertEqual(first_event.attributes['event_type'], 'pressed')
                    await coordinator.async_refresh(); await hass.async_block_till_done()
                    self.assertEqual(hass.states.get(event_id).state, first_event.state)
                    read.return_value = replace(emergency, boot_id='2', emergency_button_sequence=0)
                    await coordinator.async_refresh(); await hass.async_block_till_done()
                    self.assertEqual(hass.states.get(event_id).state, first_event.state)

                    # Real coordinator/platform availability propagation, not stale green.
                    read.side_effect = CannotConnect
                    await coordinator.async_refresh(); await hass.async_block_till_done()
                    self.assertTrue(all(s.state == 'unavailable' for s in hass.states.async_all()))
                    read.side_effect = None
                    read.return_value = replace(emergency, boot_id='2', emergency_button_sequence=0)
                    await coordinator.async_refresh(); await hass.async_block_till_done()
                    self.assertNotEqual(hass.states.get(alarm_id).state, 'unavailable')

                    read.return_value = replace(emergency, device_id='000000000002')
                    await coordinator.async_refresh(); await hass.async_block_till_done()
                    self.assertTrue(all(s.state == 'unavailable' for s in hass.states.async_all()))
                    wrong = await hass.config_entries.flow.async_init('katmed_esp',
                        context={'source': 'reauth', 'entry_id': entry.entry_id}, data=dict(entry.data))
                    wrong = await hass.config_entries.flow.async_configure(wrong['flow_id'], {'password': 'not-saved'})
                    self.assertEqual(wrong['type'], 'abort')
                    self.assertEqual(wrong['reason'], 'unique_id_mismatch')
                    self.assertEqual(entry.data['password'], 'synthetic-only')
                    read.return_value = replace(emergency, boot_id='2', emergency_button_sequence=0)

                    # Real reauth flow updates the same entry and reloads; no duplicate.
                    reauth = await hass.config_entries.flow.async_init('katmed_esp',
                        context={'source': 'reauth', 'entry_id': entry.entry_id}, data=dict(entry.data))
                    self.assertEqual(reauth['step_id'], 'reauth_confirm')
                    read.side_effect = InvalidAuth
                    denied = await hass.config_entries.flow.async_configure(reauth['flow_id'], {'password': 'synthetic-new'})
                    self.assertEqual(denied['errors'], {'base': 'invalid_auth'})
                    read.side_effect = None
                    result = await hass.config_entries.flow.async_configure(reauth['flow_id'], {'password': 'synthetic-new'})
                    self.assertEqual(result['type'], 'abort')
                    self.assertEqual(result['reason'], 'reauth_successful')
                    await hass.async_block_till_done()
                    self.assertEqual(len(hass.config_entries.async_entries('katmed_esp')), 1)
                    self.assertEqual(entry.data['password'], 'synthetic-new')
                    self.assertTrue(session.closed)
                    _, reauth_session = hass.data['katmed_esp'][entry.entry_id]
                    states_before = {state.entity_id for state in hass.states.async_all()}
                    reconfigure_context = {'source': 'reconfigure', 'entry_id': entry.entry_id}
                    settings = {**entry.data, 'host': '192.0.2.2'}
                    reconfigure = await hass.config_entries.flow.async_init('katmed_esp',
                        context=reconfigure_context)
                    self.assertEqual(reconfigure['step_id'], 'reconfigure')
                    fields = {field.schema: field.description or {}
                              for field in reconfigure['data_schema'].schema}
                    self.assertEqual(fields['host'].get('suggested_value'), '192.0.2.1')
                    self.assertNotIn('suggested_value', fields['password'])
                    read.side_effect = CannotConnect
                    unreachable = await hass.config_entries.flow.async_configure(
                        reconfigure['flow_id'], settings)
                    self.assertEqual(unreachable['errors'], {'base': 'cannot_connect'})
                    self.assertEqual(entry.data['host'], '192.0.2.1')
                    read.side_effect = None
                    read.return_value = replace(snapshot, device_id='000000000002')
                    wrong_device = await hass.config_entries.flow.async_configure(
                        reconfigure['flow_id'], settings)
                    self.assertEqual(wrong_device['reason'], 'unique_id_mismatch')
                    self.assertEqual(entry.data['host'], '192.0.2.1')
                    self.assertFalse(reauth_session.closed)
                    read.return_value = snapshot
                    reconfigure = await hass.config_entries.flow.async_init('katmed_esp',
                        context=reconfigure_context)
                    updated = await hass.config_entries.flow.async_configure(
                        reconfigure['flow_id'], settings)
                    self.assertEqual(updated['reason'], 'reconfigure_successful')
                    await hass.async_block_till_done()
                    self.assertEqual(hass.config_entries.async_entries('katmed_esp'), [entry])
                    self.assertEqual(entry.data['host'], '192.0.2.2')
                    self.assertTrue(reauth_session.closed)
                    self.assertEqual({state.entity_id for state in hass.states.async_all()}, states_before)
                    self.assertEqual(hass.data['katmed_esp'][entry.entry_id][0].client.base,
                                     'https://192.0.2.2')
                    _, current_session = hass.data['katmed_esp'][entry.entry_id]
                    original_close = aiohttp.ClientSession.close

                    async def close_with_transport_error(session):
                        await original_close(session)
                        if session is current_session:
                            raise OSError('synthetic transport error after close')

                    with patch.object(aiohttp.ClientSession, 'close', close_with_transport_error):
                        self.assertTrue(await hass.config_entries.async_unload(entry.entry_id))
                    await hass.async_block_till_done()
                    self.assertIs(entry.state, config_entries.ConfigEntryState.NOT_LOADED)
                    self.assertTrue(current_session.closed)
                    self.assertNotIn(entry.entry_id, hass.data['katmed_esp'])
                    self.assertFalse(any(s.state != 'unavailable' for s in hass.states.async_all()))
            finally:
                await hass.async_stop(force=True)
                sys.path.remove(directory)

            stored = json.loads((Path(directory) / '.storage/core.config_entries').read_text())
            entries = [item for item in stored['data']['entries']
                       if item['entry_id'] == entry.entry_id]
            self.assertEqual(len(entries), 1)
            self.assertEqual(entries[0]['data'], dict(entry.data))
            self.assertEqual(entries[0]['unique_id'], entry.unique_id)

if __name__ == '__main__':
    unittest.main(verbosity=2)
