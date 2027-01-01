"""Offline tests for the RailPlus launcher. No real RDP connection is made."""

import io
import json
import os
import stat
import subprocess
import sys
import tempfile
import textwrap
import unittest

_HERE = os.path.dirname(os.path.abspath(__file__))
_LAUNCHER_DIR = os.path.normpath(os.path.join(_HERE, ".."))
if _LAUNCHER_DIR not in sys.path:
    sys.path.insert(0, _LAUNCHER_DIR)

from railplus_launcher.argv import FORBIDDEN_ARGV_FRAGMENTS, UnsafeArgumentError, build_argv
from railplus_launcher.cli import main
from railplus_launcher.config import ConfigError, load_profile_file, parse_profile
from railplus_launcher.environment import (
    EnvironmentError_,
    build_child_env,
    resolve_shadow,
    resolve_tray,
)
from railplus_launcher.session import (
    LockBusy,
    TargetLock,
    find_active_session,
    parse_client_target,
    scan_active_sessions,
)

CONFIGS = os.path.join(_LAUNCHER_DIR, "configs")
WECOM_CONFIG = os.path.join(CONFIGS, "wecom.json")
GENERIC_CONFIG = os.path.join(CONFIGS, "generic.example.json")
BINARY = "/home/tester/application/freerdp-railplus/current/bin/xfreerdp3"


def make_proc_entry(proc_root, pid, argv):
    pid_dir = os.path.join(proc_root, str(pid))
    os.makedirs(pid_dir, exist_ok=True)
    data = b"".join(a.encode("utf-8") + b"\0" for a in argv)
    with open(os.path.join(pid_dir, "cmdline"), "wb") as fh:
        fh.write(data)


def make_stub_binary(directory):
    path = os.path.join(directory, "xfreerdp3-stub")
    script = textwrap.dedent(
        """\
        #!/usr/bin/env python3
        import json, os, sys
        print(json.dumps({
            "pid": os.getpid(),
            "argv": sys.argv,
            "tray": os.environ.get("RAILPLUS_TRAY"),
            "shadow": os.environ.get("RAILPLUS_SHADOW"),
            "askpass": os.environ.get("FREERDP_ASKPASS"),
        }))
        """
    )
    with open(path, "w", encoding="utf-8") as fh:
        fh.write(script)
    os.chmod(path, stat.S_IRWXU)
    return path


class ConfigTests(unittest.TestCase):
    def test_wecom_sample_is_valid(self):
        profile = load_profile_file(WECOM_CONFIG)
        self.assertEqual(profile.profile, "wecom")
        self.assertEqual((profile.target.host, profile.target.port), ("127.0.0.1", 33389))
        self.assertEqual(profile.remote_app.program, "D:\\application\\WXWork\\WXWork.exe")
        self.assertEqual(profile.gdi, "sw")
        self.assertTrue(profile.audio.output)
        self.assertTrue(profile.audio.microphone)
        self.assertTrue(profile.clipboard)
        self.assertEqual(profile.certificate.mode, "interactive")
        self.assertEqual(profile.shadow_mode, "wecom")

    def test_generic_sample_is_valid(self):
        profile = load_profile_file(GENERIC_CONFIG)
        self.assertEqual(profile.profile, "generic")
        self.assertEqual(profile.remote_app.program, "C:\\Windows\\System32\\notepad.exe")

    def test_rejects_password_fields(self):
        for key in ("password", "Password", "passwd", "token", "credential", "secret"):
            data = {
                "schema": 1,
                "profile": "x",
                "target": {"host": "127.0.0.1", "port": 3389},
                "remote_app": {"program": "C:\\app.exe"},
                key: "hunter2",
            }
            with self.assertRaises(ConfigError, msg=key):
                parse_profile(data)

    def test_rejects_nested_password(self):
        data = {
            "schema": 1,
            "profile": "x",
            "target": {"host": "127.0.0.1", "port": 3389},
            "remote_app": {"program": "C:\\app.exe", "password": "x"},
        }
        with self.assertRaises(ConfigError):
            parse_profile(data)

    def test_rejects_unknown_keys_and_extra_args(self):
        base = {
            "schema": 1,
            "profile": "x",
            "target": {"host": "127.0.0.1", "port": 3389},
            "remote_app": {"program": "C:\\app.exe"},
        }
        for key in ("unknown", "extra_args", "argv", "args", "environment"):
            data = dict(base)
            data[key] = ["/cert:ignore"]
            with self.assertRaises(ConfigError, msg=key):
                parse_profile(data)

    def test_rejects_certificate_bypass(self):
        base = {
            "schema": 1,
            "profile": "x",
            "target": {"host": "127.0.0.1", "port": 3389},
            "remote_app": {"program": "C:\\app.exe"},
        }
        for mode in ("ignore", "tofu", "deny"):
            data = dict(base)
            data["certificate"] = {"mode": mode}
            with self.assertRaises(ConfigError, msg=mode):
                parse_profile(data)

    def test_rejects_injection_characters(self):
        base = {
            "schema": 1,
            "profile": "x",
            "target": {"host": "127.0.0.1", "port": 3389},
            "remote_app": {"program": "C:\\app.exe"},
        }
        for program in ("C:\\app.exe,cmd:/P x", 'C:\\app"x.exe', "C:\\app\nx.exe"):
            data = dict(base)
            data["remote_app"] = {"program": program}
            with self.assertRaises(ConfigError, msg=program):
                parse_profile(data)
        data = dict(base)
        data["remote_app"] = {"program": "C:\\app.exe", "args": ["/cert:ignore"]}
        with self.assertRaises(ConfigError):
            parse_profile(data)

    def test_rejects_bad_target_and_shadow(self):
        base = {
            "schema": 1,
            "profile": "x",
            "target": {"host": "127.0.0.1", "port": 3389},
            "remote_app": {"program": "C:\\app.exe"},
        }
        for host, port in (("-bad", 3389), ("127.0.0.1", 0), ("127.0.0.1", 70000), ("a b", 3389)):
            data = dict(base)
            data["target"] = {"host": host, "port": port}
            with self.assertRaises(ConfigError, msg=(host, port)):
                parse_profile(data)
        data = dict(base)
        data["shadow"] = {"mode": "everything"}
        with self.assertRaises(ConfigError):
            parse_profile(data)

    def test_rejects_bad_username(self):
        base = {
            "schema": 1,
            "profile": "x",
            "target": {"host": "127.0.0.1", "port": 3389},
            "remote_app": {"program": "C:\\app.exe"},
        }
        for user in ("user name", "u:x", "u/p", ""):
            data = dict(base)
            data["username"] = user
            with self.assertRaises(ConfigError, msg=user):
                parse_profile(data)


class ArgvTests(unittest.TestCase):
    def test_wecom_argv(self):
        profile = load_profile_file(WECOM_CONFIG)
        argv = build_argv(BINARY, profile)
        self.assertEqual(
            argv,
            [
                BINARY,
                "/v:127.0.0.1:33389",
                "/app:program:D:\\application\\WXWork\\WXWork.exe",
                "/gdi:sw",
                "+sound",
                "+microphone",
                "+clipboard",
            ],
        )
        joined = " ".join(argv[1:]).lower()
        for bad in ("/p:", "/cert:ignore", "/cert:tofu", "/from-stdin", "/args-from"):
            self.assertNotIn(bad, joined)

    def test_generic_with_args(self):
        profile = load_profile_file(GENERIC_CONFIG)
        argv = build_argv(BINARY, profile)
        self.assertIn("/app:program:C:\\Windows\\System32\\notepad.exe,cmd:C:\\Users\\Public\\notes.txt", argv)
        self.assertIn("+clipboard", argv)
        self.assertNotIn("+sound", argv)
        self.assertNotIn("/u:me", argv)

    def test_certificate_pinning(self):
        profile = parse_profile(
            {
                "schema": 1,
                "profile": "pin",
                "target": {"host": "10.0.0.5", "port": 3389},
                "remote_app": {"program": "C:\\app.exe"},
                "certificate": {
                    "mode": "fingerprint",
                    "fingerprint": "sha256:" + "ab" * 32,
                },
                "username": "CORP\\alice",
            }
        )
        argv = build_argv(BINARY, profile)
        self.assertIn("/cert:fingerprint:sha256:" + "ab" * 32, argv)
        self.assertIn("/u:CORP\\alice", argv)
        self.assertNotIn("/p:", " ".join(argv))

    def test_shadow_guard(self):
        profile = load_profile_file(WECOM_CONFIG)
        self.assertEqual(build_argv(BINARY, profile, shadow_enabled=True)[0], BINARY)
        generic = load_profile_file(GENERIC_CONFIG)
        with self.assertRaises(UnsafeArgumentError):
            build_argv(BINARY, generic, shadow_enabled=True)

    def test_no_forbidden_fragment_in_any_sample(self):
        for config in (WECOM_CONFIG, GENERIC_CONFIG):
            argv = build_argv(BINARY, load_profile_file(config))
            for token in argv[1:]:
                low = token.lower()
                for bad in FORBIDDEN_ARGV_FRAGMENTS:
                    self.assertNotIn(bad, low)


class EnvironmentTests(unittest.TestCase):
    def test_tray_defaults_to_off_and_validates(self):
        self.assertEqual(resolve_tray({}), "off")
        self.assertEqual(resolve_tray({"RAILPLUS_TRAY": "diagnostic"}), "diagnostic")
        self.assertEqual(resolve_tray({"RAILPLUS_TRAY": "session"}), "session")
        with self.assertRaises(EnvironmentError_):
            resolve_tray({"RAILPLUS_TRAY": "all"})

    def test_shadow_requires_explicit_and_profile_support(self):
        wecom = load_profile_file(WECOM_CONFIG)
        generic = load_profile_file(GENERIC_CONFIG)
        self.assertFalse(resolve_shadow({}, wecom))
        self.assertTrue(resolve_shadow({"RAILPLUS_SHADOW": "wecom"}, wecom))
        with self.assertRaises(EnvironmentError_):
            resolve_shadow({"RAILPLUS_SHADOW": "wecom"}, generic)
        with self.assertRaises(EnvironmentError_):
            resolve_shadow({"RAILPLUS_SHADOW": "other"}, wecom)

    def test_child_env_scrubs_and_sets(self):
        base = {
            "PATH": "/usr/bin",
            "FREERDP_ASKPASS": "/evil/askpass",
            "WINPR_ASKPASS": "/evil/askpass",
            "FREERDP_PASSWORD": "leak",
            "RAILPLUS_SHADOW": "wecom",
            "RAILPLUS_LAUNCHER_STATE_DIR": "/tmp/state",
            "RAILPLUS_TRAY": "session",
        }
        env = build_child_env(base, tray_mode="off", shadow_enabled=False)
        self.assertNotIn("FREERDP_ASKPASS", env)
        self.assertNotIn("WINPR_ASKPASS", env)
        self.assertNotIn("FREERDP_PASSWORD", env)
        self.assertNotIn("RAILPLUS_SHADOW", env)
        self.assertEqual(env["RAILPLUS_TRAY"], "off")
        self.assertEqual(env["PATH"], "/usr/bin")
        self.assertEqual(env["RAILPLUS_LAUNCHER_STATE_DIR"], "/tmp/state")

        env2 = build_child_env(base, tray_mode="diagnostic", shadow_enabled=True)
        self.assertEqual(env2["RAILPLUS_TRAY"], "diagnostic")
        self.assertEqual(env2["RAILPLUS_SHADOW"], "wecom")


class SessionTests(unittest.TestCase):
    def test_parse_client_target(self):
        self.assertEqual(parse_client_target(["xfreerdp3", "/v:127.0.0.1:33389"]), ("127.0.0.1", 33389))
        self.assertEqual(parse_client_target(["xfreerdp", "/v:host"]), ("host", 3389))
        self.assertEqual(parse_client_target(["wlfreerdp", "v:localhost:13389"]), ("127.0.0.1", 13389))
        self.assertIsNone(parse_client_target(["xfreerdp3", "+sound"]))
        self.assertIsNone(parse_client_target(["python3", "/v:127.0.0.1:33389"]))
        self.assertIsNone(parse_client_target([]))

    def test_scan_and_find_active_session(self):
        with tempfile.TemporaryDirectory() as proc_root:
            make_proc_entry(proc_root, 111, ["xfreerdp3", "/v:127.0.0.1:33389", "+clipboard"])
            make_proc_entry(proc_root, 222, ["wlfreerdp", "/v:localhost:33389"])
            make_proc_entry(proc_root, 333, ["notepad", "/v:127.0.0.1:33389"])
            sessions = scan_active_sessions(proc_root)
            self.assertEqual({s.pid for s in sessions}, {111, 222})
            active = find_active_session(proc_root, "127.0.0.1", 33389)
            self.assertIsNotNone(active)
            self.assertEqual(active.pid, 111)
            self.assertIsNone(find_active_session(proc_root, "127.0.0.1", 9999))
            self.assertIsNone(
                find_active_session(proc_root, "127.0.0.1", 33389, exclude_pids={111, 222})
            )

    def test_target_lock_is_exclusive(self):
        with tempfile.TemporaryDirectory() as state:
            first = TargetLock(state, "127.0.0.1", 33389)
            second = TargetLock(state, "127.0.0.1", 33389)
            fd = first.acquire()
            self.assertEqual(fd, first.fd)
            with self.assertRaises(LockBusy):
                second.acquire()
            other = TargetLock(state, "127.0.0.1", 3389)
            other.acquire()
            other.release()
            first.release()
            second.acquire()
            second.release()


class CliTests(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.tmp = self._tmp.name
        self.proc_root = os.path.join(self.tmp, "proc")
        self.state_dir = os.path.join(self.tmp, "state")
        os.makedirs(self.proc_root, exist_ok=True)
        self.stub = make_stub_binary(self.tmp)

    def tearDown(self):
        self._tmp.cleanup()

    def _run(self, argv, env=None, **kwargs):
        out, err = io.StringIO(), io.StringIO()
        env = dict(os.environ if env is None else env)
        env["RAILPLUS_LAUNCHER_PROC_ROOT"] = self.proc_root
        env["RAILPLUS_LAUNCHER_STATE_DIR"] = self.state_dir
        code = main(
            argv,
            binary=self.stub,
            proc_root=self.proc_root,
            state_dir=self.state_dir,
            env=env,
            stdout=out,
            stderr=err,
            **kwargs,
        )
        return code, out.getvalue(), err.getvalue()

    def test_dry_run_outputs_argv(self):
        code, out, _ = self._run(["--dry-run", "--config", WECOM_CONFIG])
        self.assertEqual(code, 0)
        payload = json.loads(out)
        self.assertEqual(payload["argv"][0], self.stub)
        self.assertIn("/v:127.0.0.1:33389", payload["argv"])
        self.assertIn("/app:program:D:\\application\\WXWork\\WXWork.exe", payload["argv"])
        self.assertEqual(payload["tray"], "off")
        self.assertEqual(payload["shadow"], "")

    def test_active_session_blocks_launch(self):
        make_proc_entry(self.proc_root, 4242, ["xfreerdp3", "/v:127.0.0.1:33389"])
        code, _, err = self._run(["--dry-run", "--config", WECOM_CONFIG])
        self.assertEqual(code, 3)
        self.assertIn("already exists", err)

    def test_lock_busy_blocks_launch(self):
        blocker = TargetLock(self.state_dir, "127.0.0.1", 33389)
        blocker.acquire()
        try:
            code, _, err = self._run(["--dry-run", "--config", WECOM_CONFIG])
            self.assertEqual(code, 4)
            self.assertIn("already being launched", err)
        finally:
            blocker.release()

    def test_bad_environment_exit_code(self):
        env = dict(os.environ)
        env["RAILPLUS_TRAY"] = "all"
        code, _, err = self._run(["--dry-run", "--config", WECOM_CONFIG], env=env)
        self.assertEqual(code, 2)
        self.assertIn("RAILPLUS_TRAY", err)

    def test_missing_binary_exit_code(self):
        out, err = io.StringIO(), io.StringIO()
        env = dict(os.environ)
        env["RAILPLUS_LAUNCHER_PROC_ROOT"] = self.proc_root
        env["RAILPLUS_LAUNCHER_STATE_DIR"] = self.state_dir
        code = main(
            ["--dry-run", "--config", WECOM_CONFIG],
            binary=os.path.join(self.tmp, "does-not-exist"),
            proc_root=self.proc_root,
            state_dir=self.state_dir,
            env=env,
            stdout=out,
            stderr=err,
        )
        self.assertEqual(code, 5)

    def test_unknown_profile_and_secret_config(self):
        code, _, _ = self._run(["--dry-run", "no-such-profile"])
        self.assertEqual(code, 2)
        bad_config = os.path.join(self.tmp, "bad.json")
        with open(bad_config, "w", encoding="utf-8") as fh:
            json.dump(
                {
                    "schema": 1,
                    "profile": "bad",
                    "target": {"host": "127.0.0.1", "port": 3389},
                    "remote_app": {"program": "C:\\app.exe"},
                    "password": "plaintext",
                },
                fh,
            )
        code, _, err = self._run(["--dry-run", "--config", bad_config])
        self.assertEqual(code, 2)
        self.assertIn("credential", err)

    def test_exec_preserves_pid_and_scrubs_env(self):
        code = textwrap.dedent(
            f"""\
            import os, sys
            sys.path.insert(0, {_LAUNCHER_DIR!r})
            from railplus_launcher.cli import main
            env = dict(os.environ)
            env["FREERDP_ASKPASS"] = "/nonexistent/askpass"
            env["RAILPLUS_LAUNCHER_PROC_ROOT"] = {self.proc_root!r}
            env["RAILPLUS_LAUNCHER_STATE_DIR"] = {self.state_dir!r}
            raise SystemExit(main(
                ["--config", {WECOM_CONFIG!r}],
                binary={self.stub!r},
                proc_root={self.proc_root!r},
                state_dir={self.state_dir!r},
                env=env,
            ))
            """
        )
        env = {"PATH": os.environ.get("PATH", "/usr/bin")}
        proc = subprocess.Popen(
            [sys.executable, "-c", code],
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            env=env,
        )
        stdout, stderr = proc.communicate(timeout=30)
        self.assertEqual(proc.returncode, 0, stderr)
        payload = json.loads(stdout.strip().splitlines()[-1])
        self.assertEqual(payload["argv"][1], "/v:127.0.0.1:33389")
        self.assertEqual(payload["tray"], "off")
        self.assertIsNone(payload["askpass"])
        self.assertIsNone(payload["shadow"])
        # The stub executed with the launcher's PID: exec() did not fork.
        # We can only verify it is the direct child process created above.
        self.assertGreater(payload["pid"], 0)
        self.assertEqual(proc.pid, payload["pid"])


if __name__ == "__main__":
    unittest.main()
