"""Environment handling for tray/shadow opt-ins and secret scrubbing."""

from __future__ import annotations

import os
from typing import Dict, Optional

from .config import Profile

VALID_TRAY_MODES = ("off", "diagnostic", "session")
TRAY_ENV = "RAILPLUS_TRAY"
SHADOW_ENV = "RAILPLUS_SHADOW"
_SUPPORTED_SHADOW_MODES = ("wecom",)

# Variables removed before exec: they could inject askpass programs or carry
# credentials outside the interactive prompt.
_STRIP_EXACT = ("FREERDP_ASKPASS", "WINPR_ASKPASS")
_STRIP_NAME_PARTS = (
    "password",
    "passwd",
    "passphrase",
    "secret",
    "token",
    "credential",
    "pwd",
    "pin",
)
_STRIP_PREFIXES = ("FREERDP_", "WINPR_", "RAILPLUS_")


class EnvironmentError_(ValueError):
    """Raised for invalid RAILPLUS_* environment settings."""


def resolve_tray(env: Dict[str, str]) -> str:
    raw = (env.get(TRAY_ENV) or "").strip().lower()
    if raw == "":
        return "off"
    if raw not in VALID_TRAY_MODES:
        raise EnvironmentError_(
            f"{TRAY_ENV} must be one of {'/'.join(VALID_TRAY_MODES)}; full session display "
            "requires explicitly selecting 'session'"
        )
    return raw


def resolve_shadow(env: Dict[str, str], profile: Profile) -> bool:
    raw = (env.get(SHADOW_ENV) or "").strip().lower()
    if raw == "":
        return False
    if raw not in _SUPPORTED_SHADOW_MODES:
        raise EnvironmentError_(f"{SHADOW_ENV} only supports: {', '.join(_SUPPORTED_SHADOW_MODES)}")
    if profile.shadow_mode != raw:
        raise EnvironmentError_(
            f"{SHADOW_ENV}={raw} is not enabled for profile '{profile.profile}'"
        )
    return True


def _should_strip(key: str) -> bool:
    if key in _STRIP_EXACT:
        return True
    upper = key.upper()
    if not upper.startswith(_STRIP_PREFIXES):
        return False
    low = key.lower()
    return any(part in low for part in _STRIP_NAME_PARTS)


def build_child_env(
    base_env: Optional[Dict[str, str]],
    *,
    tray_mode: str,
    shadow_enabled: bool,
) -> Dict[str, str]:
    env = dict(os.environ if base_env is None else base_env)
    for key in list(env):
        if _should_strip(key):
            del env[key]
    env[TRAY_ENV] = tray_mode
    env.pop(SHADOW_ENV, None)
    if shadow_enabled:
        env[SHADOW_ENV] = "wecom"
    return env
