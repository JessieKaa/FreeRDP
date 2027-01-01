"""Tee stdout to the terminal; retain only numeric RailPlus performance records."""
import datetime
import os
import re
import signal
import sys


METRICS = re.compile(rb'\bRAILPLUS_PERF ms=[0-9]+(?: [a-z_]+=[0-9]+)+$')
COLOR = re.compile(rb'\x1b\[[0-9;]*m')


def relay(log):
    pending = b''
    terminal = True
    while True:
        chunk = os.read(0, 8192)
        if not chunk:
            return
        if terminal:
            try:
                sys.stdout.buffer.write(chunk)
                sys.stdout.buffer.flush()
            except OSError:
                terminal = False
        lines = (pending + chunk).split(b'\n')
        pending = lines.pop()[-4096:]
        for line in lines:
            match = METRICS.search(COLOR.sub(b'', line).rstrip())
            if not match or log is None:
                continue
            stamp = datetime.datetime.now().astimezone().isoformat(timespec='seconds')
            try:
                os.write(log, stamp.encode('ascii') + b' ' + match.group() + b'\n')
            except OSError:
                print('RailPlus: performance logging stopped (write error)', file=sys.stderr)
                log = None


if __name__ == '__main__':
    signal.signal(signal.SIGINT, signal.SIG_IGN)
    relay(int(sys.argv[1]))
