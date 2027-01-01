"""Launch the rp8 trial without exposing its credentials in the OS argument list."""
import os
from pathlib import Path
import stat
import subprocess
import sys


_SWITCH_DEFAULTS = (
    ('RAILPLUS_BATCH_SYNC', '1'),
    ('RAILPLUS_LAZY_PIXMAP', '0'),
    ('RAILPLUS_MERGE_DIRTY', '0'),
    ('RAILPLUS_PERF', '1'),
)


def resolve_switches(env):
    """Return effective rp8 switches; overrides must be exactly '0' or '1'."""
    resolved = {}
    for name, default in _SWITCH_DEFAULTS:
        raw = env.get(name)
        if raw is None:
            value = default
        elif raw in ('0', '1'):
            value = raw
        else:
            raise ValueError(f'{name} must be 0 or 1')
        resolved[name] = value
    return resolved


def _argument_pipe(args):
    # FreeRDP args_from_fp reads one complete argument per line, then closes the fd.
    if any(any(c in arg for c in '\r\n\0') for arg in args):
        raise ValueError('credentials and arguments must be single-line values')
    data = os.fsencode('\n'.join(args) + '\n')
    reader, writer = os.pipe()
    try:
        # The reader starts only after exec: a larger synchronous write could block.
        if len(data) > os.fpathconf(writer, 'PC_PIPE_BUF'):
            raise ValueError('credentials and arguments exceed the anonymous pipe limit')
        if os.write(writer, data) != len(data):
            raise OSError('incomplete argument pipe write')
        os.set_inheritable(reader, True)
        return reader
    except BaseException:
        os.close(reader)
        raise
    finally:
        os.close(writer)


def _open_log():
    base = Path(os.environ.get('XDG_STATE_HOME') or '')
    if not base.is_absolute():
        base = Path.home() / '.local/state'
    directory = base / 'freerdp-railplus'
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    name = 'wecom-rp8-perf.log'
    parent = os.open(directory, os.O_DIRECTORY | os.O_NOFOLLOW | os.O_RDONLY)
    try:
        info = os.fstat(parent)
        if info.st_uid != os.getuid() or info.st_mode & 0o022:
            raise OSError('unsafe performance log directory')
        flags = os.O_WRONLY | os.O_APPEND | os.O_CREAT | os.O_NOFOLLOW | os.O_NONBLOCK
        fd = os.open(name, flags, 0o600, dir_fd=parent)
    finally:
        os.close(parent)
    try:
        info = os.fstat(fd)
        if not stat.S_ISREG(info.st_mode) or info.st_uid != os.getuid() or info.st_nlink != 1:
            raise OSError('unsafe performance log file')
        os.fchmod(fd, 0o600)
        return fd, directory / name
    except BaseException:
        os.close(fd)
        raise


def _capture_stdout():
    log, path = _open_log()
    try:
        print(f'RailPlus performance log: {path}', flush=True)
        # The helper inherits only the log and standard streams, never the target
        # lock or argument pipe. Its stdout still points to the original terminal.
        helper = subprocess.Popen(
            [sys.executable, '-I', '-S', str(Path(__file__).with_name('perf_log.py')), str(log)],
            stdin=subprocess.PIPE, pass_fds=(log,), env={'PATH': '/usr/bin:/bin'},
        )
        with helper.stdin as stream:
            os.dup2(stream.fileno(), 1)
    finally:
        os.close(log)


def exec_client(binary, argv, env, domain, password):
    reader = None
    try:
        if domain or password:
            args = list(argv[1:])
            if domain:
                args.append('/d:' + domain)
            if password:
                args.append('/p:' + password)
            reader = _argument_pipe(args)
            argv = [binary, f'/args-from:fd:{reader}']
        if env.get('RAILPLUS_PERF') == '1':
            # ConsoleAppender uses stdout for INFO. Keep prompts and stderr interactive.
            _capture_stdout()
            argv = ['/usr/bin/stdbuf', '-oL', *argv]
        os.execve(argv[0], argv, env)
    finally:
        if reader is not None:
            os.close(reader)
