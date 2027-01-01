"""Active-session detection and per-target mutual exclusion.

Detection works by scanning process command lines (default /proc) for
FreeRDP-family clients that are connected to the same host:port. Exclusion
uses an advisory file lock per target which is kept open across exec(), so the
lock lives exactly as long as the launched xfreerdp3 process.
"""

from __future__ import annotations

import errno
import fcntl
import os
import re
from dataclasses import dataclass
from typing import Iterable, List, Optional, Set, Tuple

DEFAULT_RDP_PORT = 3389

# Client executables treated as local RDP/RAIL clients during detection.
_CLIENT_BASENAMES = frozenset(
    {
        "xfreerdp",
        "xfreerdp3",
        "wlfreerdp",
        "wlfreerdp3",
        "sdl-freerdp",
        "sdl-freerdp3",
        "railplus-launch",
        "railplus-launch.py",
    }
)
_CLIENT_PREFIXES = ("xfreerdp", "wlfreerdp", "sdl-freerdp")


class SessionConflict(RuntimeError):
    """Raised when an active local session already targets the profile target."""


class LockBusy(SessionConflict):
    """Raised when another launcher instance holds the target lock."""


@dataclass(frozen=True)
class ActiveSession:
    pid: int
    host: str
    port: int
    client: str


def normalize_host(host: str) -> str:
    h = host.strip().lower()
    if h in ("localhost", "::1"):
        return "127.0.0.1"
    return h


def _is_client_name(name: str) -> bool:
    base = os.path.basename(name).lower()
    if base in _CLIENT_BASENAMES:
        return True
    return any(base.startswith(prefix) for prefix in _CLIENT_PREFIXES)


def _parse_host_port(value: str) -> Optional[Tuple[str, int]]:
    value = value.strip()
    if not value:
        return None
    host = value
    port = DEFAULT_RDP_PORT
    if ":" in value and not value.startswith("["):
        host, _, port_str = value.rpartition(":")
        if not port_str.isdigit():
            return None
        port = int(port_str)
    elif value.startswith("[") and "]:" in value:
        host, _, port_str = value.partition("]:")
        host = host[1:]
        if not port_str.isdigit():
            return None
        port = int(port_str)
    if not host or not (1 <= port <= 65535):
        return None
    return normalize_host(host), port


def parse_client_target(argv: Iterable[str]) -> Optional[Tuple[str, int]]:
    """Extract (host, port) from an xfreerdp-family command line, if present."""
    tokens = list(argv)
    if not tokens or not _is_client_name(tokens[0]):
        return None
    for token in tokens[1:]:
        if not isinstance(token, str):
            continue
        raw = token
        if raw.startswith("/v:"):
            raw = raw[3:]
        elif raw.startswith("v:"):
            raw = raw[2:]
        elif raw.startswith("--v:"):
            raw = raw[4:]
        else:
            continue
        parsed = _parse_host_port(raw)
        if parsed is not None:
            return parsed
    return None


def _read_cmdline(proc_root: str, pid: int) -> Optional[List[str]]:
    path = os.path.join(proc_root, str(pid), "cmdline")
    try:
        with open(path, "rb") as fh:
            data = fh.read()
    except OSError:
        return None
    if not data:
        return None
    parts = [p.decode("utf-8", "surrogateescape") for p in data.split(b"\0") if p]
    return parts or None


def _iter_pids(proc_root: str) -> Iterable[int]:
    try:
        entries = os.scandir(proc_root)
    except OSError:
        return
    with entries:
        for entry in entries:
            if entry.name.isdigit():
                yield int(entry.name)


def scan_active_sessions(proc_root: str = "/proc") -> List[ActiveSession]:
    sessions: List[ActiveSession] = []
    for pid in sorted(_iter_pids(proc_root)):
        argv = _read_cmdline(proc_root, pid)
        if not argv:
            continue
        target = parse_client_target(argv)
        if target is None:
            continue
        sessions.append(
            ActiveSession(
                pid=pid,
                host=target[0],
                port=target[1],
                client=os.path.basename(argv[0]),
            )
        )
    return sessions


def _ancestor_pids(proc_root: str, pid: int) -> Set[int]:
    result: Set[int] = set()
    current = pid
    for _ in range(64):
        stat_path = os.path.join(proc_root, str(current), "stat")
        try:
            with open(stat_path, "r", encoding="utf-8", errors="replace") as fh:
                data = fh.read()
        except OSError:
            break
        # Format: pid (comm) state ppid ...
        idx = data.rfind(")")
        if idx < 0:
            break
        fields = data[idx + 2 :].split()
        if len(fields) < 2:
            break
        try:
            ppid = int(fields[1])
        except ValueError:
            break
        if ppid <= 1 or ppid == current:
            break
        if ppid in result:
            break
        result.add(ppid)
        current = ppid
    return result


def find_active_session(
    proc_root: str,
    host: str,
    port: int,
    *,
    exclude_pids: Optional[Set[int]] = None,
) -> Optional[ActiveSession]:
    want_host = normalize_host(host)
    excluded = set(exclude_pids or ())
    for session in scan_active_sessions(proc_root):
        if session.pid in excluded:
            continue
        if session.port == port and session.host == want_host:
            return session
    return None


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
    safe_host = re.sub(r"[^A-Za-z0-9._-]", "_", normalize_host(host))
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
