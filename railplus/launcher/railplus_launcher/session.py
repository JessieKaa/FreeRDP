"""Active-session detection and per-target mutual exclusion.

Detection reads /proc/net/tcp and /proc/net/tcp6 and looks for active
(ESTABLISHED / SYN_SENT) connections whose remote endpoint is the target
host:port. This is client agnostic, so it also catches Remmina and other RDP
clients. Failure to read the connection tables is reported explicitly.

Exclusion uses an advisory file lock per target which is kept open across
exec(), so the lock lives exactly as long as the launched xfreerdp3 process.
"""

from __future__ import annotations

import errno
import fcntl
import ipaddress
import os
import re
import socket
from dataclasses import dataclass
from typing import List, Optional, Set, Tuple

DEFAULT_RDP_PORT = 3389

# TCP states treated as active connections (from include/net/tcp_states.h).
_ACTIVE_TCP_STATES = {
    "01": "ESTABLISHED",
    "02": "SYN_SENT",
}
_TCP_FILES = ("tcp", "tcp6")


class SessionConflict(RuntimeError):
    """Raised when an active local session already targets the profile target."""


class LockBusy(SessionConflict):
    """Raised when another launcher instance holds the target lock."""


class SessionProbeError(RuntimeError):
    """Raised when active-connection detection is not possible."""


@dataclass(frozen=True)
class ActiveConnection:
    proto: str
    remote_ip: str
    remote_port: int
    state: str


def _decode_v4(hexstr: str) -> str:
    raw = int(hexstr, 16).to_bytes(4, "little")
    return str(ipaddress.IPv4Address(raw))


def _decode_v6(hexstr: str) -> str:
    if len(hexstr) != 32:
        raise ValueError("invalid IPv6 address")
    raw = b"".join(
        int(hexstr[i : i + 8], 16).to_bytes(4, "little") for i in range(0, 32, 8)
    )
    return str(ipaddress.IPv6Address(raw))


def _canonical_ip(addr: str) -> Optional[str]:
    try:
        ip = ipaddress.ip_address(addr)
    except ValueError:
        return None
    if isinstance(ip, ipaddress.IPv6Address) and ip.ipv4_mapped is not None:
        return "::ffff:" + str(ip.ipv4_mapped)
    return str(ip)


def _with_mapped(addr: str) -> Set[str]:
    result = {addr}
    ip = ipaddress.ip_address(addr)
    if isinstance(ip, ipaddress.IPv4Address):
        result.add("::ffff:" + str(ip))
    elif ip.ipv4_mapped is not None:
        result.add(str(ip.ipv4_mapped))
    return result


def resolve_target_addresses(host: str, port: int) -> Set[str]:
    """Resolve host to canonical IP strings, including IPv4-mapped forms."""
    host = host.strip()
    if host.lower() == "localhost":
        return {"127.0.0.1", "::1", "::ffff:127.0.0.1"}
    try:
        ip = ipaddress.ip_address(host)
    except ValueError:
        try:
            infos = socket.getaddrinfo(host, port, type=socket.SOCK_STREAM)
        except OSError as exc:
            raise SessionProbeError(
                f"cannot resolve target host '{host}' for connection detection: {exc}"
            ) from exc
        result: Set[str] = set()
        for info in infos:
            addr = info[4][0]
            canonical = _canonical_ip(addr)
            if canonical:
                result |= _with_mapped(canonical)
        if not result:
            raise SessionProbeError(f"target host '{host}' resolved to no usable address")
        return result
    return _with_mapped(str(ip))


def _read_tcp_table(proc_root: str, name: str) -> Optional[str]:
    path = os.path.join(proc_root, "net", name)
    try:
        with open(path, "r", encoding="ascii", errors="replace") as fh:
            return fh.read()
    except FileNotFoundError:
        return None
    except OSError as exc:
        raise SessionProbeError(f"cannot read {path}: {exc}") from exc


def parse_tcp_table(text: str, proto: str) -> List[ActiveConnection]:
    entries: List[ActiveConnection] = []
    decode = _decode_v4 if proto == "tcp" else _decode_v6
    for line in text.splitlines()[1:]:
        fields = line.split()
        if len(fields) < 4:
            continue
        try:
            _local_ip_hex, _local_port_hex = fields[1].split(":")
            rem_hex, rem_port_hex = fields[2].split(":")
            state_hex = fields[3]
            state = _ACTIVE_TCP_STATES.get(state_hex.upper())
            if state is None:
                continue
            remote_ip = decode(rem_hex)
            remote_port = int(rem_port_hex, 16)
        except (ValueError, IndexError):
            continue
        if not (1 <= remote_port <= 65535):
            continue
        try:
            canonical = _canonical_ip(remote_ip)
        except ValueError:
            continue
        if canonical is None:
            continue
        entries.append(
            ActiveConnection(
                proto=proto,
                remote_ip=canonical,
                remote_port=remote_port,
                state=state,
            )
        )
    return entries


def find_active_connections(
    proc_root: str,
    host: str,
    port: int,
) -> List[ActiveConnection]:
    """Return active TCP connections whose remote endpoint is host:port.

    Raises SessionProbeError when neither /proc/net/tcp nor /proc/net/tcp6 can
    be read, or when the target cannot be resolved.
    """
    tables: List[Tuple[str, str]] = []
    for name in _TCP_FILES:
        text = _read_tcp_table(proc_root, name)
        if text is not None:
            tables.append((name, text))
    if not tables:
        raise SessionProbeError(
            f"cannot read {os.path.join(proc_root, 'net', 'tcp')} or "
            f"{os.path.join(proc_root, 'net', 'tcp6')}; connection detection unavailable"
        )
    targets = resolve_target_addresses(host, port)
    matches: List[ActiveConnection] = []
    for proto, text in tables:
        for entry in parse_tcp_table(text, proto):
            if entry.remote_port == port and entry.remote_ip in targets:
                matches.append(entry)
    return matches


def default_state_dir(env: Optional[dict] = None) -> str:
    env = os.environ if env is None else env
    override = env.get("RAILPLUS_LAUNCHER_STATE_DIR")
    if override:
        return os.path.abspath(override)
    xdg = env.get("XDG_RUNTIME_DIR")
    if xdg:
        return os.path.join(xdg, "railplus-launcher")
    return os.path.join(os.path.expanduser("~"), ".cache", "railplus-launcher")


def _lock_path(state_dir: str, host: str, port: int) -> str:
    safe_host = re.sub(r"[^A-Za-z0-9._-]", "_", host.strip().lower())
    return os.path.join(state_dir, f"{safe_host}_{port}.lock")


class TargetLock:
    """Holds an exclusive lock for a target across exec()."""

    def __init__(self, state_dir: str, host: str, port: int):
        self.state_dir = state_dir
        self.host = host
        self.port = port
        self.fd: Optional[int] = None
        self.path = _lock_path(state_dir, host, port)

    def acquire(self) -> int:
        os.makedirs(self.state_dir, mode=0o700, exist_ok=True)
        fd = os.open(self.path, os.O_RDWR | os.O_CREAT | os.O_CLOEXEC, 0o600)
        try:
            fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as exc:
            os.close(fd)
            if exc.errno in (errno.EACCES, errno.EAGAIN):
                raise LockBusy(
                    f"another session to {self.host}:{self.port} is already being launched"
                ) from exc
            raise
        try:
            os.ftruncate(fd, 0)
            os.write(fd, f"{os.getpid()}\n".encode("ascii"))
        except OSError:
            pass
        # Keep the lock held by the process image after exec().
        os.set_inheritable(fd, True)
        self.fd = fd
        return fd

    def release(self) -> None:
        if self.fd is not None:
            try:
                os.close(self.fd)
            finally:
                self.fd = None
