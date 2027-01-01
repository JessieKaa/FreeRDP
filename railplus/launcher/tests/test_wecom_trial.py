"""Exercise the actual trial wrapper without a network connection or an RDP process.

Every launch runs ``wecom-rp8`` in a child process with a temporary HOME and a
fake xfreerdp3 client.  The fake client only reports what it received on
stdout; secrets are never written to disk by the test.
"""
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import textwrap
import unittest

HERE = Path(__file__).resolve().parents[1]
SCRIPT = HERE / 'wecom-rp8'

# Runs the real script through runpy while keeping the /proc probe isolated.
# The script is expected to exec the fake client; that real exec is what lets
# us verify the inherited /args-from pipe descriptor and the scrubbed env.
RUNNER = textwrap.dedent(
    """
    import os
    import runpy
    import sys
    from unittest.mock import patch

    script = sys.argv[1]
    extra = sys.argv[2:]
    sys.path.insert(0, os.path.dirname(os.path.abspath(script)))
    from railplus_launcher import cli
    sys.argv = [script] + extra
    with patch.object(cli, 'find_active_connections', return_value=[]):
        runpy.run_path(script, run_name='__main__')
    """
)

STUB_CLIENT = r'''
import json
import os
import re
import sys

args = sys.argv[1:]
fds = []
for arg in args:
    match = re.fullmatch(r'/args-from:fd:([0-9]+)', arg)
    if match:
        fds.append(int(match.group(1)))

pipe_lines = None
if fds:
    data = b''
    while True:
        chunk = os.read(fds[0], 65536)
        if not chunk:
            break
        data += chunk
    os.close(fds[0])
    text = data.decode('utf-8')
    pipe_lines = text.split('\n')
    if pipe_lines and pipe_lines[-1] == '':
        pipe_lines.pop()

payload = {
    'argv': args,
    'args_from_fds': fds,
    'pipe_lines': pipe_lines,
    'railplus_env': {k: v for k, v in os.environ.items() if k.startswith('RAILPLUS_')},
}
sys.stdout.write('\n__STUB__' + json.dumps(payload) + '\n')
if os.environ.get('RAILPLUS_PERF') == '1':
    print('diagnostic detail that must stay off disk')
    print('RAILPLUS_PERF ms=10000 mapped=1 untrusted=free-text')
    print('RAILPLUS_PERF ms=10000 mapped=1 sync_us=12.5 frame_us=abc')
    print('[INFO][client] - [xf_perf_poll]: RAILPLUS_PERF ms=10000 mapped=1 hidden=0 sync_us=1234 frame_us=5678')
sys.stdout.flush()
'''

PERF_LINE = re.compile(
    r'^\d{4}-\d{2}-\d{2}T\S+ RAILPLUS_PERF ms=10000 mapped=1 hidden=0 sync_us=1234 frame_us=5678$'
)


class TestTrial(unittest.TestCase):
    def make_home(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        home = Path(tmp.name)
        client = home / 'application/freerdp-railplus/releases/3.35.1-rp8/bin/xfreerdp3'
        client.parent.mkdir(parents=True)
        client.write_text('#!' + sys.executable + '\n' + STUB_CLIENT, encoding='utf-8')
        client.chmod(0o700)
        return home, client

    def run_trial(self, home, overrides=None, script_args=()):
        env = {
            'HOME': str(home),
            'PATH': os.environ.get('PATH', '/usr/bin:/bin'),
            'LANG': 'C.UTF-8',
            'LC_ALL': 'C.UTF-8',
            'PYTHONDONTWRITEBYTECODE': '1',
            'RAILPLUS_LAUNCHER_STATE_DIR': str(home),
            'RAILPLUS_TRAY': 'off',
        }
        env.update(overrides or {})
        command = [sys.executable, '-B', '-c', RUNNER, str(SCRIPT), *script_args]
        return subprocess.run(
            command,
            cwd=str(home),
            env=env,
            capture_output=True,
            text=True,
            encoding='utf-8',
            errors='replace',
            timeout=30,
        )

    def stub_payload(self, process):
        self.assertEqual(
            process.returncode,
            0,
            msg='unexpected exit code; stderr=%r' % process.stderr,
        )
        lines = [line for line in process.stdout.splitlines() if line.startswith('__STUB__')]
        self.assertEqual(len(lines), 1, msg='fake client did not report exactly once')
        return json.loads(lines[0][len('__STUB__'):])

    def assert_launch_env(self, payload, perf):
        env = payload['railplus_env']
        self.assertEqual(
            [env.get('RAILPLUS_' + key) for key in ('TRAY', 'FOCUS', 'SHADOW')],
            ['session', 'sync', 'wecom'],
        )
        self.assertEqual(env.get('RAILPLUS_IME'), 'wecom')
        self.assertEqual(env.get('RAILPLUS_RESTORE'), 'wecom')
        self.assertEqual(env.get('RAILPLUS_PERF'), perf)
        self.assertEqual(env.get('RAILPLUS_BATCH_SYNC'), '1')
        self.assertEqual(env.get('RAILPLUS_LAZY_PIXMAP'), '0')
        self.assertEqual(env.get('RAILPLUS_MERGE_DIRTY'), '0')

    def assert_common_switches(self, args):
        self.assertIn('/u:kai', args)
        self.assertTrue(
            {
                '/wm-class:wxwork',
                '+auto-reconnect',
                '+dynamic-resolution',
                '/sound',
                '/microphone',
                '/clipboard',
                '/gdi:sw',
            }.issubset(args)
        )

    def assert_log(self, log):
        self.assertTrue(log.is_file(), msg='missing perf log at %s' % log)
        self.assertEqual(log.stat().st_mode & 0o777, 0o600)
        content = log.read_text(encoding='utf-8')
        self.assertTrue(content.strip(), msg='perf log is empty')
        for line in content.splitlines():
            self.assertRegex(line, PERF_LINE)
        self.assertNotIn('RailPlus rp8', content)
        self.assertNotIn('RAILPLUS_TRAY', content)
        return content

    def test_default_launch_switches_and_perf_log(self):
        home, client = self.make_home()
        xdg = home / 'xdg-state'
        process = self.run_trial(home, {'XDG_STATE_HOME': str(xdg)})
        payload = self.stub_payload(process)
        self.assert_launch_env(payload, '1')

        argv = payload['argv']
        self.assertIsNone(payload['pipe_lines'])
        self.assertEqual(payload['args_from_fds'], [])
        self.assertFalse(any(arg.startswith('/args-from') for arg in argv))
        self.assert_common_switches(argv)
        self.assertFalse(
            any(
                arg.startswith(('/p:', '/d:', '/cert:ignore'))
                or '/args-from' in arg.lower()
                for arg in argv
            )
        )

        log = xdg / 'freerdp-railplus/wecom-rp8-perf.log'
        self.assertEqual(len(self.assert_log(log).splitlines()), 1)
        self.assertIn('diagnostic detail that must stay off disk', process.stdout)
        self.stub_payload(self.run_trial(home, {'XDG_STATE_HOME': str(xdg)}))
        self.assertEqual(len(self.assert_log(log).splitlines()), 2)

        for line in (
            'RAILPLUS_TRAY=session',
            'RAILPLUS_FOCUS=sync',
            'RAILPLUS_SHADOW=wecom',
            'RAILPLUS_IME=wecom',
            'RAILPLUS_RESTORE=wecom',
            'RAILPLUS_BATCH_SYNC=1',
            'RAILPLUS_LAZY_PIXMAP=0',
            'RAILPLUS_MERGE_DIRTY=0',
            'RAILPLUS_PERF=1',
        ):
            self.assertIn(line, process.stdout)

    def test_credentials_use_args_from_pipe_and_scrub_env(self):
        password = " p@ss:w0rd with spaces !#$%^&*()_+-=[]{};:'\"<>,.?/\\|~ "
        domain = 'CORP.example'
        home, client = self.make_home()
        process = self.run_trial(
            home,
            {'RAILPLUS_DOMAIN': domain, 'RAILPLUS_PASSWORD': password},
        )
        payload = self.stub_payload(process)
        self.assert_launch_env(payload, '1')

        argv = payload['argv']
        args_from = [arg for arg in argv if arg.startswith('/args-from')]
        self.assertEqual(len(args_from), 1, msg='expected exactly one /args-from argv')
        self.assertRegex(args_from[0], r'^/args-from:fd:[0-9]+$')
        self.assertEqual(len(payload['args_from_fds']), 1)
        self.assertFalse(
            any(arg.startswith(('/d:', '/p:')) or password in arg or domain in arg for arg in argv)
        )

        env = payload['railplus_env']
        self.assertNotIn('RAILPLUS_DOMAIN', env)
        self.assertNotIn('RAILPLUS_PASSWORD', env)
        for value in env.values():
            self.assertNotIn(password, value)
            self.assertNotIn(domain, value)

        pipe_lines = payload['pipe_lines']
        self.assertIsNotNone(pipe_lines)
        self.assertIn('/d:' + domain, pipe_lines)
        self.assertIn('/p:' + password, pipe_lines)
        self.assert_common_switches(argv + pipe_lines)

        log = home / '.local/state/freerdp-railplus/wecom-rp8-perf.log'
        content = self.assert_log(log)
        self.assertNotIn(password, content)
        self.assertNotIn(domain, content)

        # The test and the fake client must not leave the password on disk.
        secret = password.encode('utf-8')
        for path in home.rglob('*'):
            if path.is_file():
                self.assertNotIn(secret, path.read_bytes(), msg='password written to %s' % path)

    def test_domain_or_password_alone_uses_args_from(self):
        cases = (
            ('RAILPLUS_PASSWORD', 'only-pw:with space!@#', '/p:only-pw:with space!@#', '/d:'),
            ('RAILPLUS_DOMAIN', 'ONLY-DOMAIN', '/d:ONLY-DOMAIN', '/p:'),
        )
        for key, value, expected, absent_prefix in cases:
            with self.subTest(key=key):
                home, client = self.make_home()
                xdg = home / 'xdg-state'
                process = self.run_trial(
                    home,
                    {'XDG_STATE_HOME': str(xdg), key: value},
                )
                payload = self.stub_payload(process)
                self.assert_launch_env(payload, '1')
                args_from = [arg for arg in payload['argv'] if arg.startswith('/args-from')]
                self.assertEqual(len(args_from), 1)
                self.assertRegex(args_from[0], r'^/args-from:fd:[0-9]+$')
                self.assertNotIn(key, payload['railplus_env'])
                pipe_lines = payload['pipe_lines']
                self.assertIsNotNone(pipe_lines)
                self.assertIn(expected, pipe_lines)
                self.assertFalse(any(line.startswith(absent_prefix) for line in pipe_lines))
                self.assert_common_switches(payload['argv'] + pipe_lines)
                self.assert_log(xdg / 'freerdp-railplus/wecom-rp8-perf.log')

    def test_switch_overrides_are_printed_and_validated(self):
        home, client = self.make_home()
        xdg = home / 'xdg-state'
        process = self.run_trial(
            home,
            {
                'XDG_STATE_HOME': str(xdg),
                'RAILPLUS_BATCH_SYNC': '0',
                'RAILPLUS_LAZY_PIXMAP': '1',
                'RAILPLUS_MERGE_DIRTY': '1',
                'RAILPLUS_PERF': '0',
            },
        )
        payload = self.stub_payload(process)
        env = payload['railplus_env']
        self.assertEqual(env.get('RAILPLUS_BATCH_SYNC'), '0')
        self.assertEqual(env.get('RAILPLUS_LAZY_PIXMAP'), '1')
        self.assertEqual(env.get('RAILPLUS_MERGE_DIRTY'), '1')
        self.assertEqual(env.get('RAILPLUS_PERF'), '0')
        for line in (
            'RAILPLUS_BATCH_SYNC=0',
            'RAILPLUS_LAZY_PIXMAP=1',
            'RAILPLUS_MERGE_DIRTY=1',
            'RAILPLUS_PERF=0',
        ):
            self.assertIn(line, process.stdout)
        self.assertFalse((xdg / 'freerdp-railplus/wecom-rp8-perf.log').exists())

        for key in (
            'RAILPLUS_BATCH_SYNC',
            'RAILPLUS_LAZY_PIXMAP',
            'RAILPLUS_MERGE_DIRTY',
            'RAILPLUS_PERF',
        ):
            for value in ('', '2', 'true', ' 1', '01'):
                with self.subTest(key=key, value=value):
                    result = self.run_trial(home, {key: value})
                    self.assertNotEqual(result.returncode, 0)
                    self.assertNotIn('__STUB__', result.stdout)
                    self.assertIn(key, result.stderr)

    def test_perf_off_writes_no_log_but_keeps_terminal_output(self):
        home, client = self.make_home()
        xdg = home / 'xdg-state'
        process = self.run_trial(
            home,
            {'XDG_STATE_HOME': str(xdg), 'RAILPLUS_PERF': '0'},
        )
        payload = self.stub_payload(process)
        self.assert_launch_env(payload, '0')
        self.assertFalse((xdg / 'freerdp-railplus/wecom-rp8-perf.log').exists())
        self.assertFalse(
            (home / '.local/state/freerdp-railplus/wecom-rp8-perf.log').exists()
        )
        self.assertIn('RAILPLUS_PERF=0', process.stdout)

    def test_rejects_newline_injection(self):
        for key, value in (
            ('RAILPLUS_PASSWORD', 'fake\n/p:injected'),
            ('RAILPLUS_PASSWORD', 'fake\r/p:injected'),
            ('RAILPLUS_DOMAIN', 'CORP\n/p:injected'),
            ('RAILPLUS_DOMAIN', 'CORP\r'),
        ):
            with self.subTest(key=key, value=value):
                home, client = self.make_home()
                process = self.run_trial(home, {key: value})
                self.assertNotEqual(process.returncode, 0)
                self.assertNotIn('__STUB__', process.stdout)
                self.assertNotIn('__STUB__', process.stderr)

    def test_rejects_log_symlink(self):
        home, _ = self.make_home()
        log = home / '.local/state/freerdp-railplus/wecom-rp8-perf.log'
        log.parent.mkdir(parents=True)
        target = home / 'existing'
        target.write_text('original')
        log.symlink_to(target)
        result = self.run_trial(home)
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(target.read_text(), 'original')

    def test_rejects_positional_arguments(self):
        home, client = self.make_home()
        process = self.run_trial(home, script_args=('unexpected',))
        self.assertNotEqual(process.returncode, 0)
        output = process.stdout + process.stderr
        self.assertIn('without arguments', output)
        self.assertNotIn('__STUB__', process.stdout)


if __name__ == '__main__':
    unittest.main()
