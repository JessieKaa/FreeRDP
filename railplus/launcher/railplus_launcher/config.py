"""Strict profile loading and validation.

Only a fixed schema is accepted. Unknown keys, credentials of any kind and
values that could break out of the generated xfreerdp3 arguments are rejected.
"""

from __future__ import annotations

import json
import os
import re
from dataclasses import dataclass, field
from typing import Any, Optional, Tuple

SCHEMA_VERSION = 1

_PROFILE_NAME_RE = re.compile(r"^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$")
_HOST_RE = re.compile(r"^[A-Za-z0-9](?:[A-Za-z0-9.-]{0,251}[A-Za-z0-9])?$")
_USERNAME_RE = re.compile(r"^[A-Za-z0-9._@\\-]{1,256}$")
_CERT_NAME_RE = re.compile(r"^[A-Za-z0-9._ -]{1,256}$")
_FINGERPRINT_RE = re.compile(r"^(sha1|sha256|sha512):[0-9A-Fa-f]{40,128}$")

# Key names (case-insensitive) that must never appear in a profile.
_SECRET_KEY_PARTS = (
    "password",
    "passwd",
    "passphrase",
    "pwd",
    "secret",
    "token",
    "credential",
    "pin",
)

# Explicitly forbidden keys at any level. (remote_app.args is allowed by its
# own schema and is the only place a token list is accepted.)
_FORBIDDEN_KEYS = frozenset(
    {
        "arguments",
        "argv",
        "cmdline",
        "commandline",
        "extra_args",
        "options",
        "flags",
        "env",
        "environment",
        "shell",
        "pre_command",
        "post_command",
    }
)

_ALLOWED_TOP_KEYS = frozenset(
    {
        "schema",
        "profile",
        "description",
        "target",
        "remote_app",
        "display",
        "audio",
        "clipboard",
        "certificate",
        "username",
        "shadow",
    }
)


class ConfigError(ValueError):
    """Raised when a profile is invalid or attempts an unsafe construct."""


@dataclass(frozen=True)
class Target:
    host: str
    port: int


@dataclass(frozen=True)
class RemoteApp:
    program: str
    args: Tuple[str, ...] = ()
    name: Optional[str] = None


@dataclass(frozen=True)
class Audio:
    output: bool = False
    microphone: bool = False


@dataclass(frozen=True)
class Certificate:
    # interactive: no /cert option, xfreerdp prompts the user.
    # name/fingerprint: pin a server certificate identity.
    mode: str = "interactive"
    name: Optional[str] = None
    fingerprint: Optional[str] = None


@dataclass(frozen=True)
class Profile:
    profile: str
    target: Target
    remote_app: RemoteApp
    gdi: str = "sw"
    audio: Audio = field(default_factory=Audio)
    clipboard: bool = False
    certificate: Certificate = field(default_factory=Certificate)
    username: Optional[str] = None
    shadow_mode: Optional[str] = None
    source_path: Optional[str] = None


def _is_control_or_unsafe_char(ch: str) -> bool:
    o = ord(ch)
    return o < 0x20 or o == 0x7F


def _check_no_unsafe_chars(value: str, what: str, *, allow_comma: bool = False) -> None:
    if not isinstance(value, str):
        raise ConfigError(f"{what}: must be a string")
    if not value:
        raise ConfigError(f"{what}: must not be empty")
    if len(value) > 1024:
        raise ConfigError(f"{what}: too long")
    for ch in value:
        if _is_control_or_unsafe_char(ch):
            raise ConfigError(f"{what}: control characters are not allowed")
        if ch in ('"', "'"):
            raise ConfigError(f"{what}: quote characters are not allowed")
        if not allow_comma and ch == ",":
            raise ConfigError(f"{what}: comma is not allowed")


def _reject_secret_or_unknown_keys(obj: Any, path: str = "profile") -> None:
    if isinstance(obj, dict):
        for key, value in obj.items():
            if not isinstance(key, str):
                raise ConfigError(f"{path}: keys must be strings")
            low = key.lower()
            if any(part in low for part in _SECRET_KEY_PARTS):
                raise ConfigError(
                    f"{path}.{key}: credential fields are not allowed in configuration"
                )
            if low in _FORBIDDEN_KEYS:
                raise ConfigError(f"{path}.{key}: arbitrary argument/environment fields are not allowed")
            _reject_secret_or_unknown_keys(value, f"{path}.{key}")
    elif isinstance(obj, list):
        for idx, value in enumerate(obj):
            _reject_secret_or_unknown_keys(value, f"{path}[{idx}]")


def _require_dict(value: Any, what: str, allowed: frozenset) -> dict:
    if not isinstance(value, dict):
        raise ConfigError(f"{what}: must be an object")
    unknown = set(value) - allowed
    if unknown:
        raise ConfigError(f"{what}: unknown keys: {', '.join(sorted(unknown))}")
    return value


def _require_bool(value: Any, what: str) -> bool:
    if not isinstance(value, bool):
        raise ConfigError(f"{what}: must be a boolean")
    return value


def _require_str(value: Any, what: str) -> str:
    if not isinstance(value, str):
        raise ConfigError(f"{what}: must be a string")
    return value


def _parse_target(raw: Any) -> Target:
    data = _require_dict(raw, "target", frozenset({"host", "port"}))
    if "host" not in data or "port" not in data:
        raise ConfigError("target: host and port are required")
    host = _require_str(data["host"], "target.host")
    if not _HOST_RE.match(host):
        raise ConfigError("target.host: invalid host name")
    port = data["port"]
    if isinstance(port, bool) or not isinstance(port, int):
        raise ConfigError("target.port: must be an integer")
    if not (1 <= port <= 65535):
        raise ConfigError("target.port: out of range")
    return Target(host=host, port=port)


def _parse_remote_app(raw: Any) -> RemoteApp:
    data = _require_dict(raw, "remote_app", frozenset({"program", "args", "name"}))
    if "program" not in data:
        raise ConfigError("remote_app.program: required")
    program = _require_str(data["program"], "remote_app.program")
    _check_no_unsafe_chars(program, "remote_app.program")
    if program.startswith("/"):
        raise ConfigError("remote_app.program: must be a remote application path")
    name = data.get("name")
    if name is not None:
        name = _require_str(name, "remote_app.name")
        _check_no_unsafe_chars(name, "remote_app.name")
    args_raw = data.get("args", [])
    if not isinstance(args_raw, list):
        raise ConfigError("remote_app.args: must be a list of strings")
    args = []
    for idx, token in enumerate(args_raw):
        what = f"remote_app.args[{idx}]"
        token = _require_str(token, what)
        _check_no_unsafe_chars(token, what)
        if token.startswith("/"):
            raise ConfigError(f"{what}: option-like tokens are not allowed")
        args.append(token)
    return RemoteApp(program=program, args=tuple(args), name=name)


def _parse_display(raw: Any) -> str:
    if raw is None:
        return "sw"
    data = _require_dict(raw, "display", frozenset({"gdi"}))
    gdi = data.get("gdi", "sw")
    if gdi not in ("sw", "hw"):
        raise ConfigError("display.gdi: must be 'sw' or 'hw'")
    return gdi


def _parse_audio(raw: Any) -> Audio:
    if raw is None:
        return Audio()
    data = _require_dict(raw, "audio", frozenset({"output", "microphone"}))
    output = _require_bool(data.get("output", False), "audio.output")
    microphone = _require_bool(data.get("microphone", False), "audio.microphone")
    return Audio(output=output, microphone=microphone)


def _parse_certificate(raw: Any) -> Certificate:
    if raw is None:
        return Certificate()
    data = _require_dict(raw, "certificate", frozenset({"mode", "name", "fingerprint"}))
    mode = data.get("mode", "interactive")
    if mode not in ("interactive", "name", "fingerprint"):
        raise ConfigError("certificate.mode: must be interactive, name or fingerprint")
    name = data.get("name")
    fingerprint = data.get("fingerprint")
    if mode == "name":
        if not isinstance(name, str) or not _CERT_NAME_RE.match(name):
            raise ConfigError("certificate.name: invalid certificate name")
    elif mode == "fingerprint":
        if not isinstance(fingerprint, str) or not _FINGERPRINT_RE.match(fingerprint):
            raise ConfigError("certificate.fingerprint: expected sha1/sha256/sha512:<hex>")
    else:
        if name is not None or fingerprint is not None:
            raise ConfigError(
                "certificate: interactive mode does not accept name or fingerprint"
            )
    return Certificate(mode=mode, name=name, fingerprint=fingerprint)


def _parse_shadow(raw: Any) -> Optional[str]:
    if raw is None:
        return None
    if isinstance(raw, str):
        mode = raw
    else:
        data = _require_dict(raw, "shadow", frozenset({"mode"}))
        mode = data.get("mode")
    if mode != "wecom":
        raise ConfigError("shadow.mode: only 'wecom' is supported")
    return mode


def parse_profile(data: Any, *, source_path: Optional[str] = None) -> Profile:
    if not isinstance(data, dict):
        raise ConfigError("profile: top-level JSON must be an object")
    _reject_secret_or_unknown_keys(data)
    unknown = set(data) - _ALLOWED_TOP_KEYS
    if unknown:
        raise ConfigError(f"profile: unknown keys: {', '.join(sorted(unknown))}")
    schema = data.get("schema")
    if schema != SCHEMA_VERSION:
        raise ConfigError(f"profile.schema: must be {SCHEMA_VERSION}")

    name = _require_str(data.get("profile"), "profile.profile")
    if not _PROFILE_NAME_RE.match(name):
        raise ConfigError("profile.profile: invalid profile name")

    if "description" in data:
        _require_str(data["description"], "profile.description")

    if "target" not in data:
        raise ConfigError("profile.target: required")
    target = _parse_target(data["target"])

    if "remote_app" not in data:
        raise ConfigError("profile.remote_app: required")
    remote_app = _parse_remote_app(data["remote_app"])

    gdi = _parse_display(data.get("display"))
    audio = _parse_audio(data.get("audio"))
    clipboard = _require_bool(data.get("clipboard", False), "profile.clipboard")
    certificate = _parse_certificate(data.get("certificate"))

    username = data.get("username")
    if username is not None:
        username = _require_str(username, "profile.username")
        if not _USERNAME_RE.match(username):
            raise ConfigError("profile.username: invalid user name")

    shadow_mode = _parse_shadow(data.get("shadow"))

    return Profile(
        profile=name,
        target=target,
        remote_app=remote_app,
        gdi=gdi,
        audio=audio,
        clipboard=clipboard,
        certificate=certificate,
        username=username,
        shadow_mode=shadow_mode,
        source_path=source_path,
    )


def load_profile_file(path: str) -> Profile:
    with open(path, "r", encoding="utf-8") as fh:
        try:
            data = json.load(fh)
        except json.JSONDecodeError as exc:
            raise ConfigError(f"{path}: invalid JSON: {exc.msg}") from exc
    profile = parse_profile(data, source_path=path)
    return profile
