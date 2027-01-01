"""Exercise the actual trial wrapper without a network connection or an RDP process."""
import os
from pathlib import Path
import runpy
import sys
import tempfile
import unittest
from unittest.mock import patch

HERE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(HERE))
from railplus_launcher import cli


class TestTrial(unittest.TestCase):
    def test_launch_switches(self):
        with tempfile.TemporaryDirectory() as home:
            client = Path(home) / 'application/freerdp-railplus/releases/3.35.1-rp7/bin/xfreerdp3'
            client.parent.mkdir(parents=True)
            client.touch(mode=0o700)
            settings = {'HOME': home, 'RAILPLUS_LAUNCHER_STATE_DIR': home, 'RAILPLUS_TRAY': 'off',
                        'RAILPLUS_PERF': '1'}
            with patch.dict(os.environ, settings), patch.object(sys, 'argv', ['wecom-rp7']), \
                 patch.object(cli, 'find_active_connections', return_value=[]) as probe, \
                 patch('os.execve') as execute, self.assertRaises(SystemExit) as stop:
                runpy.run_path(str(HERE / 'wecom-rp7'), run_name='__main__')
            self.assertEqual(stop.exception.code, 0)
            probe.assert_called_once_with('/proc', '127.0.0.1', 33389)
            execute.assert_called_once()
            binary, args, env = execute.call_args.args
            self.assertEqual(binary, str(client))
            self.assertEqual([env['RAILPLUS_' + k] for k in ('TRAY', 'FOCUS', 'SHADOW')],
                             ['session', 'sync', 'wecom'])
            self.assertEqual(env['RAILPLUS_IME'], 'wecom')
            self.assertEqual(env['RAILPLUS_RESTORE'], 'wecom')
            self.assertEqual(env['RAILPLUS_PERF'], '1')
            self.assertTrue({'/wm-class:wxwork', '+auto-reconnect', '+dynamic-resolution',
                             '/sound', '/microphone', '/clipboard', '/gdi:sw'}.issubset(args))
            self.assertFalse(any(arg.startswith(('/p:', '/cert:ignore')) for arg in args))
