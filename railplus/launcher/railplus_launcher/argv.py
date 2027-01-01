"""Build and verify the xfreerdp3 command line.

Arguments are generated only from the validated profile. A final safety check
rejects any credential/certificate-bypass/indirect-loading option.
"""

from __future__ import annotations

from typing import List

from .config import Profile

FORBIDDEN_ARGV_FRAGMENTS = (
    "/p:",
    "/cert:ignore",
    "/cert-ignore",
    "/cert:tofu",
    "/cert-tofu",
    "/from-stdin",
    "/args-from",
    "/app:command-pipe",
    "/app:pipe",
    "/command-pipe",
    "/gateway",
    "/proxy",
    "/pth",
    "/reconnect-cookie",
)


class UnsafeArgumentError(ValueError):
    """Raised if a generated argument violates the safety policy."""


def _app_option(profile: Profile) -> str:
    parts = [f"program:{profile.remote_app.program}"]
    if profile.remote_app.name:
        parts.append(f"name:{profile.remote_app.name}")
    if profile.remote_app.args:
        parts.append("cmd:" + " ".join(profile.remote_app.args))
    return "/app:" + ",".join(parts)


def _certificate_option(profile: Profile) -> List[str]:
    cert = profile.certificate
    if cert.mode == "interactive":
        # No /cert option: xfreerdp3 prompts the user to validate the
        # certificate interactively. Never pass ignore or tofu.
        return []
    if cert.mode == "name":
        return [f"/cert:name:{cert.name}"]
    if cert.mode == "fingerprint":
        return [f"/cert:fingerprint:{cert.fingerprint}"]
    raise UnsafeArgumentError("unsupported certificate mode")


def _validate_argv(binary: str, argv: List[str]) -> None:
    if not argv or argv[0] != binary:
        raise UnsafeArgumentError("argv[0] must be the xfreerdp3 binary")
    for token in argv[1:]:
        if not isinstance(token, str):
            raise UnsafeArgumentError("non-string argument")
        if any(ord(ch) < 0x20 or ord(ch) == 0x7F for ch in token):
            raise UnsafeArgumentError("control characters are not allowed in arguments")
        low = token.lower()
        for bad in FORBIDDEN_ARGV_FRAGMENTS:
            if bad in low:
                raise UnsafeArgumentError(f"forbidden argument fragment: {bad}")
        if low == "/p" or low.startswith("/p "):
            raise UnsafeArgumentError("password arguments are not allowed")


def build_argv(binary: str, profile: Profile, *, shadow_enabled: bool = False) -> List[str]:
    """Return the complete xfreerdp3 argv (argv[0] included)."""

    argv: List[str] = [binary]
    argv.append(f"/v:{profile.target.host}:{profile.target.port}")
    argv.append(_app_option(profile))
    argv.append(f"/gdi:{profile.gdi}")
    if profile.audio.output:
        argv.append("/sound")
    if profile.audio.microphone:
        argv.append("/microphone")
    # Clipboard redirection defaults to enabled in xfreerdp3, so disabling it
    # must be explicit with -clipboard.
    argv.append("/clipboard" if profile.clipboard else "-clipboard")
    argv.extend(_certificate_option(profile))
    if profile.username:
        argv.append(f"/u:{profile.username}")
    # Credentials are never placed in argv; xfreerdp3 prompts interactively
    # for user name and password when they are absent.
    if shadow_enabled and profile.shadow_mode != "wecom":
        raise UnsafeArgumentError("shadow mode is not enabled for this profile")
    _validate_argv(binary, argv)
    return argv
