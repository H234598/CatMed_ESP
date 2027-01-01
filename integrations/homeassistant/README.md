# Katmed ESP: local read-only Home Assistant adapter

This HA-side adapter targets firmware containing the v1 `GET /api/ha/status`
endpoint. The firmware source in this tree registers that route and implements
its authenticated snapshot handler; the firmware installed on any device has
not been verified. Do not assume that an older or experimental device build
contains this endpoint.
The isolated lifecycle fixture passes on Home Assistant Core 2026.12.3,
2026.12.2 and 2026.10.2. Testing with a deployed HA instance and the displays
remains open.

## Scope

Copy `custom_components/katmed_esp` to HA's `custom_components` only for a
device running compatible firmware with the v1 endpoint, an existing web
password and a valid, trusted TLS certificate. Configure a literal device
IPv4 address, its existing web password, and optionally the path of a trusted CA
PEM file **inside HA's filesystem**. The existing web password must already have
been set with the on-display setup code. This integration never performs first
password setup, provisioning, reset, or medication acknowledgment.

TLS certificate/hostname validation is always enabled. The configured CA must trust the device certificate. The current firmware creates a DNS SAN (katmed-…local), not an IP SAN. Configure its independently verified certificate name as the TLS server name when connecting to the literal IPv4. This changes TLS SNI/hostname validation only, not HTTP Host/Origin or DNS routing. There is no `verify_ssl=false`
escape hatch. No credentials or actual deployment addresses are included here.
Passwords are stored in HA config entries like other local integrations; protect
HA's configuration and backups. Session cookies stay in volatile client memory.
Do not enable HTTP request/body debug logging around credentials.

If the display gets a new IP address, use **Reconfigure** in the existing
Katmed ESP integration entry. Enter the new IPv4 address and the web password
again. Home Assistant checks the TLS connection and the device identity before
updating the entry, so the existing entities keep their IDs.

A single shared 30-second coordinator poll supplies alarm, boot notice, severity,
next due and last dose entities. Unknown UTC is `null`, never a guessed date.
`last_dose_known` distinguishes a dose whose clock time is unknown from no known
dose. A transport, schema or identity failure makes coordinator entities
unavailable. Boot notices are not doses or confirmations.

The event entity exposes only an **observed local emergency-menu click** on the
separate large red `Alarm` button in `ALARM_MENU`, captioned
`Nur im Notfall. Drücken kostet!`. This is NOT medication acknowledgment in a red
alarm phase. Firmware owns counting one accepted local click once, excluding
long-press/swipe duplicate events. Medication acknowledgment, boot dismissal,
red rendering, clock changes and remote GETs must not increment this counter.
An emergency click must not change last dose, next due, pending medication or
history. The HA event type is `pressed`, never a dose `confirmed` event.

The first sample, an HA restart and a device boot establish a baseline and emit
no event. An increasing per-boot emergency sequence emits one observed edge;
a missed gap is not replayed as guessed multiple presses. Polling is best effort
and cannot guarantee every emergency click, exactly-once delivery or its exact
time. This integration is not an emergency transport guarantee. No HA service,
button or automation command sends a medication acknowledgment.

## Firmware snapshot v1 (implemented in source; device response unverified)

Authenticated `GET /api/ha/status`; the HA client accepts JSON responses of at
most 4096 bytes. The firmware reads a snapshot through the existing main bridge
without mutating Store or initiating an alarm.
The response contains exactly:

| Field | Meaning |
| --- | --- |
| `schema_version` | integer `1` |
| `device_id` | stable nonsecret identity, exactly 12 lowercase hex characters |
| `boot_id` | decimal string of a nonzero uint64 boot domain, equality only |
| `alarm_active` | boolean; corresponds to severity other than `none` |
| `alarm_severity` | `none`, `blue`, `yellow`, `red`; computed by product rules; `none` for boot notice |
| `boot_notice` | separate boolean; never a dose |
| `next_due` | UTC ISO8601 timestamp or null when unavailable |
| `last_dose` | UTC ISO8601 timestamp or null when unavailable |
| `last_dose_known` | boolean; false requires null `last_dose` |
| `emergency_button_sequence` | firmware uint32 counter, 0..2^32-1 per boot, saturated at its maximum; HA parser accepts exact JSON integers through 2^53-1 |

No SSID, private group/key, medication history, certificate private material,
firmware digest, IP diagnostics or mutable configuration is requested. The
existing `POST /api/login` password session is reused with its correct Origin,
secure cookie, no redirects, strict bounded body and verified TLS. No new
firmware auth mechanism or MQTT library is proposed. HA performs one renewal
when the status session expires; this never retries a medical write.
HA uses HTTP 401 to detect an expired session or rejected credentials.
HTTP 403 makes the integration report a connection failure without requesting a new password.
HA releases its web session after checking the connection in the setup flow,
and again when unloading a running integration. It uses the login response's
CSRF token with the existing logout endpoint, leaving other sessions available.

## Verification and remaining work

Run the synthetic adapter tests:

```
python3 -B -m unittest discover -s tests/ha_integration -v
```

The tests exercise the actual parser, event cursor and async client using fake
HTTP responses, including fragmented bodies, oversize/redirect rejection,
strict identity/UTC/schema checks, cookie injection rejection and bounded auth
renewal. They do not start HA, contact a host or trigger an automation.

The existing host Web test also compiles the real `ha_status_get`, `utc_json`,
response serializer and Main snapshot projection with pinned local cJSON and
LVGL sources. It passes the resulting cJSON wire bytes to `Snapshot.parse` and
keeps those bytes inside the test's temporary files. With a synthetic device
identity and boot domain, it checks rejection before the Main owner, absence
of a synthetic secret, no Store write from GET or emergency observation, a
boot notice without a last dose and a Main-counted local emergency click:

```
python3 -B -m unittest discover -s tests/host_web_ui -p 'test_setup_time_source.py' -v
```

The host test stubs the request/session ingress and does not perform an HTTPS
handshake, verify a real certificate or read an actual device response.

The standard HA config flow, coordinator and entity modules are included.
The actual loader, config-flow manager, seven entity platforms/states,
coordinator failure availability, emergency event, reauthentication,
reconfiguration, reload and unload have been exercised against Home Assistant
Core **2026.12.3**, **2026.12.2** and **2026.10.2** with Python 3.14.9.
The test blocks socket connect, DNS, bind and listen, replacing only the
device client read with synthetic snapshots. No HA server is started. Run with
a compatible isolated interpreter:

```
python -B tests/ha_integration/core_compatibility.py
```

The fixture checks the installed Core version and initializes the configuration
manager and registries as the Core startup does.
The browser frontend, TLS handshake with a real device, actual device response
and external automation delivery remain untested. The host wire test exercises
the firmware HTTP JSON serializer with synthetic Main state; the fake-HTTP
client tests and Main-only tests cover different boundaries. Independent
nonauthor review and real device acceptance remain open. No host packages were
downgraded or changed, and no firmware build was run.

Official sources consulted:

- https://contributors.home-assistant.io/core/integrations/fetching-data/
- https://contributors.home-assistant.io/core/integrations/config-flow/
- https://contributors.home-assistant.io/core/entities/event/
- https://contributors.home-assistant.io/core/integrations/manifest/
- https://docs.espressif.com/projects/esp-idf/en/v6.1/esp32c3/api-reference/protocols/esp_https_server.html

The HA design uses the documented coordinator/config-flow/event entity patterns;
the ESP-IDF reference confirms reuse of the existing HTTPS server rather than a
second transport stack. No HA instance, HA version or broker metadata was found
in the approved local inventory filename search. A real deployment target and
trust configuration remain unknown.
