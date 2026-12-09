"""1-click connect: ``POST http://<3DS-IP>:8080/login``.

Wire contract (mirrors YTM-3DS v1.1.0):

* ``Content-Type: application/x-www-form-urlencoded``
* Exact ``Host: <3DS-IP>:8080`` header
* Fields: ``pin`` (6 digits), ``proxy_url`` (no trailing slash),
  ``proxy_token``, ``cookies``

Expected replies: ``200`` connected, ``403`` wrong PIN, ``400``
bad request. Anything else (or a network error) is reported cleanly
in the returned :class:`ConnectResult` instead of raising.
"""

from __future__ import annotations

import http.client
import re
import socket
from dataclasses import dataclass
from typing import Optional
from urllib.parse import urlencode

from .network import is_valid_ipv4

PIN_RE = re.compile(r"^\d{6}$")
LOGIN_PORT = 8080
LOGIN_PATH = "/login"
DEFAULT_TIMEOUT = 15.0


@dataclass
class ConnectResult:
    ok: bool
    status: Optional[int]  # HTTP status, None on network error
    message: str


def normalize_proxy_url(proxy_url: str) -> str:
    """Strip trailing slashes — the 3DS expects no trailing slash."""
    return proxy_url.strip().rstrip("/")


def build_login_body(
    pin: str,
    proxy_url: str = "",
    proxy_token: str = "",
    cookies: str = "",
    include_proxy: bool = True,
    include_cookies: bool = True,
) -> bytes:
    """Encode the exact form fields for the login POST."""
    fields: list[tuple[str, str]] = [("pin", pin)]
    if include_proxy:
        fields.append(("proxy_url", normalize_proxy_url(proxy_url)))
        fields.append(("proxy_token", proxy_token))
    if include_cookies:
        fields.append(("cookies", cookies))
    return urlencode(fields).encode("utf-8")


def send_connect(
    ip: str,
    pin: str,
    proxy_url: str = "",
    proxy_token: str = "",
    cookies: str = "",
    include_proxy: bool = True,
    include_cookies: bool = True,
    timeout: float = DEFAULT_TIMEOUT,
) -> ConnectResult:
    """POST the login form to the 3DS; never raises for expected failures."""
    ip = ip.strip()
    pin = pin.strip()
    if not is_valid_ipv4(ip):
        return ConnectResult(False, None, f"invalid 3DS IP address: {ip!r}")
    if not PIN_RE.match(pin):
        return ConnectResult(False, None, "PIN must be exactly 6 digits")
    if include_proxy and not normalize_proxy_url(proxy_url):
        return ConnectResult(False, None, "proxy URL is empty (start the proxy first)")

    body = build_login_body(
        pin, proxy_url, proxy_token, cookies,
        include_proxy=include_proxy, include_cookies=include_cookies,
    )
    headers = {
        "Content-Type": "application/x-www-form-urlencoded",
        "Content-Length": str(len(body)),
        "Host": f"{ip}:{LOGIN_PORT}",
    }
    try:
        conn = http.client.HTTPConnection(ip, LOGIN_PORT, timeout=timeout)
        try:
            conn.request("POST", LOGIN_PATH, body=body, headers=headers)
            response = conn.getresponse()
            raw = response.read().decode("utf-8", errors="replace").strip()
            status = response.status
        finally:
            conn.close()
    except (OSError, socket.timeout, http.client.HTTPException) as exc:
        return ConnectResult(False, None, f"could not reach 3DS at {ip}: {exc}")

    if status == 200:
        return ConnectResult(True, 200, raw or "connected")
    if status == 403:
        return ConnectResult(False, 403, raw or "wrong PIN (403)")
    if status == 400:
        return ConnectResult(False, 400, raw or "bad request (400) — check IP/PIN fields")
    return ConnectResult(False, status, raw or f"unexpected reply ({status})")
