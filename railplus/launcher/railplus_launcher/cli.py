"""Command line entry for the RailPlus user-space launcher."""

from __future__ import annotations

import argparse
import json
import os
import sys
from typing import Callable, Dict, List, Optional, Sequence

from . import __version__
from .argv import UnsafeArgumentError, build_argv
from .config import ConfigError, Profile, load_profile_file
from .environment import (
    EnvironmentError_,
    TRAY_ENV,
    build_child_env,
    resolve_shadow,
    resolve_tray,
)
from .session import (
    LockBusy,
    SessionProbeError,
    TargetLock,
    default_state_dir,
    find_active_connections,
)

EXIT_OK = 0
EXIT_CONFIG = 2
EXIT_SESSION_EXISTS = 3
EXIT_LOCK_BUSY = 4
EXIT_BINARY_MISSING = 5
EXIT_EXEC_FAILED = 126
EXIT_SESSION_PROBE = 6


def default_binary() -> str:
    return os.path.expanduser("~/application/freerdp-railplus/current/bin/xfreerdp3")


def profiles_dir() -> str:
    here = os.path.dirname(os.path.abspath(__file__))
    return os.path.normpath(os.path.join(here, "..", "configs"))


def list_profiles() -> List[str]:
    directory = profiles_dir()
    try:
        names = []
        for entry in sorted(os.listdir(directory)):
            if entry.endswith(".json") and not entry.startswith("."):
                names.append(entry[: -len(".json")])
        return names
    except OSError:
        return []


def _resolve_profile_path(name_or_path: Optional[str], explicit_config: Optional[str]) -> str:
    if explicit_config:
        path = os.path.abspath(explicit_config)
        if not os.path.isfile(path):
            raise ConfigError(f"config file not found: {explicit_config}")
        return path
    if not name_or_path:
        raise ConfigError("a profile name or --config <path> is required")
    if "/" in name_or_path or "\\" in name_or_path or ".." in name_or_path:
        raise ConfigError("profile name must be a bare profile name; use --config for paths")
    if not name_or_path.replace("-", "").replace("_", "").replace(".", "").isalnum():
        raise ConfigError("invalid profile name")
    path = os.path.join(profiles_dir(), f"{name_or_path}.json")
    if not os.path.isfile(path):
        raise ConfigError(f"unknown profile: {name_or_path}")
    return path


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        prog="railplus-launch",
        description="Launch an xfreerdp3 RailPlus session from a validated profile.",
    )
    parser.add_argument("profile", nargs="?", help="profile name from the configs directory")
    parser.add_argument("--config", help="explicit path to a JSON profile")
    parser.add_argument("--list", action="store_true", help="list available profiles and exit")
    parser.add_argument(
        "--dry-run",
        action="store_true",
        help="print the validated argv and environment summary without launching",
    )
    parser.add_argument("--version", action="version", version=f"railplus-launch {__version__}")
    return parser


def main(
    argv: Optional[Sequence[str]] = None,
    *,
    binary: Optional[str] = None,
    proc_root: Optional[str] = None,
    state_dir: Optional[str] = None,
    env: Optional[Dict[str, str]] = None,
    exec_func: Optional[Callable[[str, List[str], Dict[str, str]], None]] = None,
    stdout=None,
    stderr=None,
) -> int:
    out = sys.stdout if stdout is None else stdout
    err = sys.stderr if stderr is None else stderr
    base_env = dict(os.environ if env is None else env)
    binary_path = os.path.abspath(binary or default_binary())
    proc_root = proc_root or "/proc"
    state_dir = state_dir or default_state_dir(base_env)
    exec_func = exec_func or os.execve

    parser = _build_parser()
    try:
        args = parser.parse_args(list(argv) if argv is not None else None)
    except SystemExit as exc:
        code = exc.code if isinstance(exc.code, int) else EXIT_CONFIG
        return code

    if args.list:
        for name in list_profiles():
            print(name, file=out)
        return EXIT_OK

    try:
        tray_mode = resolve_tray(base_env)
        path = _resolve_profile_path(args.profile, args.config)
        profile: Profile = load_profile_file(path)
        shadow_enabled = resolve_shadow(base_env, profile)
        child_argv = build_argv(binary_path, profile, shadow_enabled=shadow_enabled)
        child_env = build_child_env(
            base_env, tray_mode=tray_mode, shadow_enabled=shadow_enabled
        )
    except (ConfigError, EnvironmentError_, UnsafeArgumentError) as exc:
        print(f"railplus-launch: {exc}", file=err)
        return EXIT_CONFIG

    if not (os.path.isfile(binary_path) and os.access(binary_path, os.X_OK)):
        print(f"railplus-launch: xfreerdp3 binary not found or not executable: {binary_path}", file=err)
        return EXIT_BINARY_MISSING

    lock = TargetLock(state_dir, profile.target.host, profile.target.port)
    try:
        lock.acquire()
    except LockBusy as exc:
        print(f"railplus-launch: {exc}", file=err)
        return EXIT_LOCK_BUSY
    except OSError as exc:
        print(f"railplus-launch: cannot acquire session lock: {exc}", file=err)
        return EXIT_LOCK_BUSY

    try:
        active = find_active_connections(
            proc_root,
            profile.target.host,
            profile.target.port,
        )
    except SessionProbeError as exc:
        print(f"railplus-launch: {exc}", file=err)
        lock.release()
        return EXIT_SESSION_PROBE

    if active:
        first = active[0]
        print(
            "railplus-launch: an active local RDP connection to "
            f"{profile.target.host}:{profile.target.port} already exists "
            f"({first.proto} {first.remote_ip}:{first.remote_port} {first.state}); "
            "refusing to disturb it",
            file=err,
        )
        lock.release()
        return EXIT_SESSION_EXISTS

    try:
        if args.dry_run:
            print(
                json.dumps(
                    {
                        "argv": child_argv,
                        "tray": child_env.get(TRAY_ENV),
                        "shadow": child_env.get("RAILPLUS_SHADOW", ""),
                    },
                    ensure_ascii=False,
                ),
                file=out,
            )
            lock.release()
            return EXIT_OK

        try:
            # exec replaces this process image, keeping the same PID and the
            # inherited target lock fd.
            exec_func(binary_path, child_argv, child_env)
        except OSError as exc:
            print(f"railplus-launch: failed to exec {binary_path}: {exc}", file=err)
            lock.release()
            return EXIT_EXEC_FAILED
    except BaseException:
        lock.release()
        raise
    return EXIT_OK
