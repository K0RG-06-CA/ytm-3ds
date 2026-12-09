"""Small network helpers (LAN IPv4 detection)."""

from __future__ import annotations

import ipaddress
import socket


def detect_lan_ip() -> str:
    """Best-effort LAN IPv4 address of this machine.

    Uses a UDP ``connect`` (sends no traffic) to pick the outward-facing
    interface, falling back to the hostname address, then loopback.
    """
    try:
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
            sock.connect(("8.8.8.8", 80))
            ip = sock.getsockname()[0]
        if ipaddress.IPv4Address(ip).is_private or ip == "127.0.0.1":
            return ip
        return ip
    except OSError:
        pass
    try:
        ip = socket.gethostbyname(socket.gethostname())
        return ip or "127.0.0.1"
    except OSError:
        return "127.0.0.1"


def is_valid_ipv4(value: str) -> bool:
    try:
        ipaddress.IPv4Address(value.strip())
        return True
    except (ValueError, AttributeError):
        return False
