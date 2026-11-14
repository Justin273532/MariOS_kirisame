"""Start one owned debugger guest; stop it through its private control file."""
import argparse
import json
import os
from pathlib import Path
import re
import secrets
import selectors
import signal
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[1]


def read_qmp(proc, timeout=10):
    with selectors.DefaultSelector() as selector:
        selector.register(proc.stdout, selectors.EVENT_READ)
        if not selector.select(timeout):
            raise RuntimeError('QEMU QMP startup/response timeout')
        line = proc.stdout.readline()
    if not line:
        raise RuntimeError('QEMU closed its control stream; see its error output')
    return json.loads(line)


def qmp(proc, command):
    proc.stdin.write(json.dumps({'execute': command}).encode() + b'\n')
    proc.stdin.flush()
    while True:
        value = read_qmp(proc)
        if 'error' in value:
            raise RuntimeError(f'QEMU rejected {command}: {value["error"]}')
        if 'return' in value:
            return value['return']


def stop_marker(state, token):
    if not isinstance(token, str) or not re.fullmatch(r'[0-9a-f]{32}', token):
        raise ValueError('Invalid debugger session state')
    return state.with_name(state.name + '.stop-' + token)


def start(args):
    for path in (args.disk, ROOT / 'bin/OS2025.iso', ROOT / 'bin/shell.elf'):
        if not path.is_file():
            raise ValueError(f'Missing {path}; build and prepare the disk first')
    if args.swap is not None and not args.swap.is_file():
        raise ValueError(f'Missing swap image: {args.swap}')
    args.state.parent.mkdir(parents=True, exist_ok=True)
    token = secrets.token_hex(16)
    marker = stop_marker(args.state, token)
    # Refuse another launch rather than taking over an existing session.
    with args.state.open('x') as state:
        json.dump({'token': token, 'launcher_pid': os.getpid()}, state)
    proc = None
    try:
        command = ['qemu-system-i386', '-S', '-gdb', args.gdb, '-m', args.memory,
                   '-boot', 'd', '-drive', f'file={args.disk},format=raw,if=ide,index=0,media=disk',
                   '-cdrom', str(ROOT / 'bin/OS2025.iso'), '-qmp', 'stdio']
        if args.swap is not None:
            command += ['-drive', f'file={args.swap},format=raw,if=ide,index=1,media=disk']
        if args.headless:
            command += ['-display', 'none', '-serial', 'none', '-monitor', 'none', '-accel', 'tcg']
        print('QEMU debugger starting', flush=True)
        proc = subprocess.Popen(command, cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0)
        if 'QMP' not in read_qmp(proc):
            raise RuntimeError('Missing QMP greeting')
        qmp(proc, 'qmp_capabilities')
        if qmp(proc, 'query-status')['status'] != 'prelaunch':
            raise RuntimeError('Debugger guest did not start paused')
        print('QEMU debugger ready', flush=True)
        with selectors.DefaultSelector() as selector:
            selector.register(proc.stdout, selectors.EVENT_READ)
            while proc.poll() is None and not marker.exists():
                if selector.select(0.1) and not proc.stdout.readline():
                    return proc.wait(timeout=5)
        return proc.returncode or 0
    finally:
        try:
            if proc is not None:
                try:
                    if proc.poll() is None:
                        qmp(proc, 'quit')
                        proc.wait(timeout=5)
                finally:
                    if proc.poll() is None:
                        proc.terminate()
                        try:
                            proc.wait(timeout=3)
                        except subprocess.TimeoutExpired:
                            proc.kill()
                            proc.wait()
                    proc.stdin.close()
                    proc.stdout.close()
        finally:
            marker.unlink(missing_ok=True)
            args.state.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=('start', 'stop'))
    parser.add_argument('--state', type=Path, default=ROOT / 'bin/debug-qemu.json')
    parser.add_argument('--disk', type=Path, default=ROOT / 'bin/storage.bin')
    parser.add_argument('--swap', type=Path)
    parser.add_argument('--memory', default='64M')
    parser.add_argument('--gdb', default='tcp:127.0.0.1:1234')
    parser.add_argument('--headless', action='store_true')
    args = parser.parse_args()
    if args.action == 'stop':
        if args.state.exists():
            value = json.loads(args.state.read_text())
            stop_marker(args.state, value.get('token')).touch(exist_ok=True)
        return 0

    def terminate(signum, _frame):
        raise SystemExit(128 + signum)
    signal.signal(signal.SIGTERM, terminate)
    return start(args)


if __name__ == '__main__':
    try:
        raise SystemExit(main())
    except (OSError, ValueError, RuntimeError) as error:
        print(f'{Path(__file__).resolve()}: {error}', file=sys.stderr)
        raise SystemExit(1)
