"""Existing HTTPS password session; no medical commands or raw error logging."""
import asyncio
import json
import re
import aiohttp
from .protocol import Snapshot, InvalidSnapshot, endpoint

_LOGIN_PATH = "/api/login"
_LOGOUT_PATH = "/api/logout"
_TOKEN = re.compile(r"[0-9a-fA-F]{64}")

class CannotConnect(Exception):
    """Transport or unsupported peer."""

class InvalidAuth(Exception):
    """Existing web login is required."""


async def _read_json(response):
    raw = bytearray()
    while True:
        chunk = await response.content.read(4097 - len(raw))
        if not chunk:
            break
        raw.extend(chunk)
        if len(raw) > 4096:
            raise CannotConnect

    def unique_object(pairs):
        value = {}
        for key, item in pairs:
            if key in value:
                raise ValueError("Duplicate field")
            value[key] = item
        return value

    try:
        return json.loads(raw, object_pairs_hook=unique_object)
    except RecursionError:
        raise CannotConnect from None


async def _finish_session_operation(operation):
    """Wait for the session transition and then propagate caller cancellation."""
    task = asyncio.create_task(operation)
    cancellation = None
    while not task.done():
        try:
            await asyncio.wait((task,))
        except asyncio.CancelledError as error:
            if cancellation is None:
                cancellation = error
    if cancellation is not None:
        if not task.cancelled():
            task.exception()
        raise cancellation
    task.result()


async def close_session(client, session):
    """Release both the device session and its HTTP transport before returning."""
    async def close():
        try:
            if client is not None:
                await client.logout()
        finally:
            await session.close()

    # The HTTP connector can still be closing after logout has completed.
    await _finish_session_operation(close())


class KatmedClient:
    def __init__(self, session, host, password, ssl_context, tls_server_name=None):
        self.session = session
        self.base = endpoint(host)
        self._password = password
        self._ssl = ssl_context
        if tls_server_name and (len(tls_server_name) > 253 or any(
            re.fullmatch(r"[A-Za-z0-9](?:[A-Za-z0-9-]{0,61}[A-Za-z0-9])?", label) is None
            for label in tls_server_name.split(".")
        )):
            raise ValueError("Invalid TLS server name")
        self._tls_server_name = tls_server_name or host
        self._token = None
        self._csrf = None
        self._session_lock = asyncio.Lock()
        self._closed = False

    def _accept_login(self, response, value):
        cookie = response.cookies.get("katmed_session")
        token = cookie.value if cookie else ""
        if not isinstance(value, dict) or value.get("authenticated") is not True or value.get("setup_required") is not False:
            raise InvalidAuth
        if not _TOKEN.fullmatch(token):
            raise InvalidAuth
        self._token = token
        csrf = value.get("csrf_token")
        self._csrf = csrf if isinstance(csrf, str) and _TOKEN.fullmatch(csrf) else None

    async def _request(self, method, path, body=None):
        headers = {"Origin": self.base}
        if self._token:
            headers["Cookie"] = f"katmed_session={self._token}"
        if path == _LOGOUT_PATH:
            headers["X-Katmed-CSRF"] = self._csrf
        try:
            async with self.session.request(
                method, self.base + path, json=body, headers=headers,
                ssl=self._ssl, server_hostname=self._tls_server_name, allow_redirects=False,
                timeout=aiohttp.ClientTimeout(total=10),
            ) as response:
                # The device uses 403 for Host/Origin checks and unfinished setup.
                if response.status == 401:
                    raise InvalidAuth
                if response.status != 200 or response.content_type != "application/json":
                    raise CannotConnect
                value = await _read_json(response)
                if path == _LOGIN_PATH:
                    self._accept_login(response, value)
                return value
        except (aiohttp.ClientError, asyncio.TimeoutError, ValueError):
            raise CannotConnect from None

    async def _login(self):
        # The device may already have allocated a session when setup is
        # cancelled. Finish its bounded response so cleanup can use the CSRF
        # token, then propagate the original cancellation without polling.
        await _finish_session_operation(self._request(
            "POST", _LOGIN_PATH, {"method": "password", "password": self._password}))

    async def read(self):
        async with self._session_lock:
            if self._closed:
                raise CannotConnect
            return await self._read_snapshot()

    async def _read_snapshot(self):
        if not self._token:
            await self._login()
        try:
            value = await self._request("GET", "/api/ha/status")
        except InvalidAuth:
            # A single session renewal; never retry a medical operation.
            self._token = self._csrf = None
            await self._login()
            value = await self._request("GET", "/api/ha/status")
        try:
            return Snapshot.parse(value)
        except InvalidSnapshot:
            raise CannotConnect from None

    async def logout(self):
        self._closed = True
        # A caller may close its HTTP client as soon as cancellation propagates.
        await _finish_session_operation(self._close_authenticated_session())

    async def _close_authenticated_session(self):
        # If a poll is renewing its login, release the resulting session too.
        async with self._session_lock:
            try:
                if self._token and self._csrf:
                    await self._request("POST", _LOGOUT_PATH, {})
            except (CannotConnect, InvalidAuth):
                # The device may already have expired this session.
                pass
            finally:
                self._token = self._csrf = None
