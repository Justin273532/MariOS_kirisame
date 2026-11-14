#!/usr/bin/env python3
"""Verify debugger readiness and stopping without affecting a second guest."""
import hashlib
import json
import os
from pathlib import Path
import re
import selectors
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from evidence import ROOT, source_manifest
from run_user_tests import Guest, image, insert, require


def main():
    parent = ROOT / 'bin/tests'
    parent.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix='debug-', dir=parent))
    report = {'passed': False, 'sources': source_manifest()}
    print(f'Debugger test artifacts: {run}', flush=True)
    guest = launcher = None
    try:
        task_path = ROOT / '.vscode/tasks.json'
        config = json.loads(re.sub(r',\s*([}\]])', r'\1', task_path.read_text()))
        tasks = {task['label']: task for task in config['tasks']}
        task = tasks['Launch QEMU']
        matcher = task['problemMatcher']
        pattern = matcher['pattern'][0]
        require(task['type'] == 'process' and pattern['kind'] == 'file' and
                pattern['file'] == 1 and pattern['message'] == 2 and matcher['fileLocation'] == 'absolute',
                'Invalid file/message task matcher')
        report['tasks_sha256'] = hashlib.sha256(task_path.read_bytes()).hexdigest()
        other = run / 'other'
        other.mkdir()
        other_disk = other / 'filesystem.bin'
        image(other_disk, '4M')
        insert(ROOT / 'bin/shell', other_disk)
        other_hash = hashlib.sha256(other_disk.read_bytes()).hexdigest()
        guest = Guest(other, other_disk)
        disk = run / 'debug-disk.bin'
        image(disk, '4M')
        before = hashlib.sha256(disk.read_bytes()).hexdigest()
        # Exercise the same QEMU/GDB backend with local pipes: no network needed.
        transport = run / 'gdb'
        for suffix in ('.in', '.out'):
            os.mkfifo(str(transport) + suffix)
        state = run / 'session.json'
        command = [sys.executable, '-B', *[a.replace('${workspaceFolder}', str(ROOT)) for a in task['args']],
                   '--headless', '--gdb', f'pipe:{transport}', '--state', str(state), '--disk', str(disk)]
        report['command'] = command
        with (run / 'launcher.stderr.log').open('xb') as errors:
            def launch():
                proc = subprocess.Popen(command, cwd=ROOT, stdout=subprocess.PIPE, stderr=errors, bufsize=0)
                # Retain the process for the outer cleanup, including failed startup.
                nonlocal launcher
                launcher = proc
                lines = []
                for expected in (b'QEMU debugger starting\n', b'QEMU debugger ready\n'):
                    with selectors.DefaultSelector() as selector:
                        selector.register(proc.stdout, selectors.EVENT_READ)
                        require(bool(selector.select(15)), 'Debugger readiness marker timed out')
                        line = proc.stdout.readline()
                    lines.append(line.decode())
                    require(line == expected, f'Unexpected debugger readiness output: {line!r}')
                report['readiness'] = lines
                for key, line in zip(('beginsPattern', 'endsPattern'), lines):
                    require(re.search(matcher['background'][key], line) is not None,
                            f'Actual launcher output does not match VS Code {key}')
                return proc
            launcher = launch()
            require(state.is_file(), 'Debugger session control file missing')
            value = state.read_bytes()
            duplicate = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=15)
            require(duplicate.returncode != 0 and state.read_bytes() == value,
                    'Duplicate launch replaced or removed an active debugger session')
            stop = [sys.executable, '-B', *[a.replace('${workspaceFolder}', str(ROOT))
                    for a in tasks['Exit QEMU']['args']], '--state', str(state)]
            subprocess.run(stop, cwd=ROOT, check=True, timeout=15)
            require(launcher.wait(timeout=15) == 0, 'Debugger did not exit cleanly after stop')
            launcher.stdout.close()
            launcher = None
            require(not state.exists() and not list(run.glob('session.json.stop-*')), 'Debugger leaked control files')
            subprocess.run(stop, cwd=ROOT, check=True, timeout=15)
            launcher = launch()
            launcher.terminate()
            require(launcher.wait(timeout=15) == 143, 'Debugger cancellation did not handle SIGTERM')
            launcher.stdout.close()
            launcher = None
            require(not state.exists(), 'Cancelled debugger leaked its session state')
            failed = subprocess.run([*command, '--gdb', 'invalid-debug-backend'], cwd=ROOT,
                                    capture_output=True, text=True, timeout=15)
            report['failed_start'] = {'exit': failed.returncode, 'output': failed.stdout + failed.stderr}
            require(failed.returncode != 0 and not state.exists(), 'Failed debugger startup leaked session state')
            matches = [re.match(pattern['regexp'], line) for line in failed.stderr.splitlines()]
            require(any(match and Path(match[pattern['file']]) == ROOT / 'tools/debug_qemu.py'
                        for match in matches), 'Runtime launch error does not match VS Code file/message pattern')
        require(hashlib.sha256(disk.read_bytes()).hexdigest() == before, 'Paused debug guest modified its disk')
        require(guest.proc.poll() is None, 'Stopping debugger terminated an unrelated QEMU')
        guest.wait(lambda screen: screen.endswith('/ $'))
        require('shell' in guest.command('ls').splitlines(), 'Unrelated guest stopped processing keyboard/syscalls')
        guest.close()
        guest = None
        require(hashlib.sha256(other_disk.read_bytes()).hexdigest() == other_hash, 'Unrelated guest disk changed')
        report['passed'] = True
    except Exception as error:
        report['error'] = str(error)
        raise
    finally:
        if launcher is not None:
            launcher.terminate()
            launcher.wait(timeout=15)
            launcher.stdout.close()
        if guest is not None:
            guest.close()
        (run / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS debugger readiness, duplicate refusal and owned stop; second QEMU unaffected; evidence: {run}', flush=True)


if __name__ == '__main__':
    main()
