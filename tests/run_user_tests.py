#!/usr/bin/env python3
"""Production ISO: real ring-3 programs, syscall validation, protection and shell."""
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time
sys.dont_write_bytecode = True
from run_qemu_tests import ROOT, qmp, wait_qmp_line, key_chord
from evidence import source_manifest
from run_boot_test import production_boot
from check_image import Image

KEYS = {' ': ('spc',), '/': ('slash',), '.': ('dot',), '-': ('minus',),
        '_': ('shift', 'minus'), '|': ('shift', 'backslash'),
        '"': ('shift', 'apostrophe'), "'": ('apostrophe',)}

def image(path, size):
    subprocess.run(['qemu-img', 'create', '-f', 'raw', str(path), size], cwd=ROOT, check=True, capture_output=True)

def insert(source, disk):
    subprocess.run([str(ROOT / 'bin/inserter'), str(source), '1', str(disk)], cwd=ROOT, check=True, capture_output=True)

class Guest:
    def __init__(self, folder, disk, memory='8M', swap_enabled=True, iso=None):
        self.folder = folder
        self.log = folder / 'debug.log'
        swap = folder / 'swap.bin'
        if swap_enabled:
            image(swap, '32M')
        self.errors = (folder / 'stderr.log').open('xb')
        command = ['qemu-system-i386', '-accel', 'tcg', '-m', memory, '-display', 'none',
                   '-serial', 'none', '-monitor', 'none', '-no-reboot', '-boot', 'd',
                   '-cdrom', str(iso or ROOT / 'bin/OS2025.iso'), '-drive',
                   f'file={disk},format=raw,if=ide,index=0,media=disk',
                   '-debugcon', f'file:{self.log}', '-global', 'isa-debugcon.iobase=0xe9', '-qmp', 'stdio']
        if swap_enabled:
            command += ['-drive', f'file={swap},format=raw,if=ide,index=1,media=disk']
        (folder / 'command.json').write_text(json.dumps(command, indent=2) + '\n')
        self.proc = subprocess.Popen(command, cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=self.errors, bufsize=0)
        self.evidence = []
        if 'QMP' not in wait_qmp_line(self.proc):
            raise RuntimeError('Missing QMP greeting')
        qmp(self.proc, 'qmp_capabilities')
    def screen(self):
        result = qmp(self.proc, 'human-monitor-command', {'command-line': 'xp /2000hx 0xb8000'})
        cells = []
        for line in result['return'].splitlines():
            if ':' in line:
                cells.extend(int(n, 16) for n in re.findall(r'0x[0-9a-fA-F]+', line.split(':', 1)[1]))
        return '\n'.join(''.join(chr(c & 255) if c & 255 else ' ' for c in cells[i:i+80]).rstrip()
                         for i in range(0, 2000, 80)).rstrip()
    def wait(self, predicate, timeout=120, expected_exception=None):
        deadline = time.monotonic() + timeout
        last = ''
        while time.monotonic() < deadline:
            last = self.screen()
            if predicate(last):
                self.evidence.append(last)
                return last
            if self.proc.poll() is not None:
                raise RuntimeError(f'Guest exited: {self.proc.returncode}')
            diagnostic = self.log.read_text(errors='replace') if self.log.exists() else ''
            if '\n' in diagnostic and (not expected_exception or expected_exception not in diagnostic):
                raise RuntimeError(f'Guest exception: {diagnostic}; screen={last!r}')
            time.sleep(0.03)
        raise RuntimeError(f'Guest timeout; screen={last!r}')
    def command(self, command, prompt='/ $', next_prompt=None):
        before = self.screen()
        for ch in command:
            if ch in KEYS:
                keys = KEYS[ch]
            elif ch.isupper():
                keys = ('shift', ch.lower())
            elif ch.isascii() and ch.isalnum():
                keys = (ch,)
            else:
                raise RuntimeError(f'No keyboard mapping for {ch!r}')
            key_chord(self.proc, list(keys))
        key_chord(self.proc, ['ret'])
        target = next_prompt if next_prompt is not None else prompt
        marker = prompt + ' ' + command
        result = self.wait(lambda s: s != before and marker in s and s.endswith(target))
        output = result.rsplit(marker, 1)[1]
        output = output[:-len(target)].strip()
        self.evidence.append({'command': command, 'output': output, 'prompt': target})
        return output
    def close(self):
        (self.folder / 'qmp-evidence.json').write_text(json.dumps(self.evidence, indent=2) + '\n')
        try:
            if self.proc.poll() is None:
                qmp(self.proc, 'quit')
                self.proc.wait(timeout=5)
        finally:
            if self.proc.poll() is None:
                self.proc.kill()
                self.proc.wait()
            self.proc.stdin.close()
            self.proc.stdout.close()
            self.errors.close()

def require(condition, message):
    if not condition:
        raise RuntimeError(message)

def probes(folder):
    for binary, expected, exception in [('flat-binary', 'FLAT BINARY PASS', None),
                                        ('probe', 'USER PROBE PASS', None),
                                        ('protect-memory', 'PROBE KERNEL READ', '0x0E'),
                                        ('protect-io', 'PROBE PORT IO', '0x0D')]:
        run = folder / binary
        run.mkdir()
        disk = run / 'filesystem.bin'
        image(disk, '4M')
        shutil.copyfile(ROOT / 'bin' / binary, run / 'shell')
        insert(run / 'shell', disk)
        if binary == 'probe':
            fixture = run / 'probe-data'
            fixture.write_bytes(bytes((i * 37 + 11) & 255 for i in range(1536 * 1024)))
            insert(fixture, disk)
        guest = Guest(run, disk)
        try:
            guest.wait(lambda s: expected in s, expected_exception=exception)
            if exception:
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline:
                    diagnostic = guest.log.read_text(errors='replace')
                    if exception in diagnostic:
                        break
                    time.sleep(0.02)
                require(exception in guest.log.read_text(errors='replace'), 'User protection did not fault')
                require('PROTECTION FAIL' not in guest.screen(), 'User accessed protected resource')
            else:
                registers = qmp(guest.proc, 'human-monitor-command', {'command-line': 'info registers'})['return']
                guest.evidence.append(registers)
                require(re.search(r'CPL=3\b', registers), f'Probe did not remain in ring 3: {registers}')
            print(f'PASS {binary}: CPL, ABI, swap or hardware protection', flush=True)
        finally:
            guest.close()
        if binary == 'probe':
            checker = Image(disk)
            checker.check()
            require(checker.files['/probe-data'] == fixture.read_bytes() and '/probe-copy' not in checker.files,
                    'Ring-3 filesystem/swap round trip damaged persistent data or leaked its copy')

def shell(folder):
    run = folder / 'shell'
    run.mkdir()
    disk = run / 'filesystem.bin'
    image(disk, '4M')
    insert(ROOT / 'bin/shell', disk)
    (run / 'notes').write_text('alpha one\nbeta two\nalpha three\n')
    (run / 'empty').write_bytes(b'')
    (run / 'big').write_bytes(b'miss\n' * 19000 + b'needle-big one\n' + b'miss\n' * 2000)
    source = run / 'srcdir' / 'nested'
    source.mkdir(parents=True)
    (source / 'needle').write_text('deep\n')
    for fixture in ('notes', 'empty', 'big', 'srcdir'):
        insert(run / fixture, disk)
    guest = Guest(run, disk)
    try:
        guest.wait(lambda s: s.endswith('/ $'))
        listing = guest.command('ls')
        require(all(name in listing.splitlines() for name in ('shell', 'notes', 'empty', 'srcdir/')), 'Root listing')
        require(not guest.command('mkdir work'), 'mkdir output')
        guest.command('cd work', next_prompt='/work $')
        guest.command('cd ..', prompt='/work $', next_prompt='/ $')
        require(guest.command('cat notes') == 'alpha one\nbeta two\nalpha three', 'cat bytes/LF')
        require(not guest.command('cp notes copy'), 'cp failed')
        require(guest.command('grep alpha copy') == 'alpha one\nalpha three', 'grep file')
        require(guest.command('cat notes | grep alpha | grep three') == 'alpha three', 'three-stage pipeline')
        require(guest.command('cat notes|grep alpha|grep three') == 'alpha three', 'pipeline without spaces')
        require(guest.command('grep "alpha one" notes') == 'alpha one', 'quoted arguments')
        require(guest.command('ls | grep copy') == 'copy', 'ls pipeline')
        require(guest.command('cat big | grep needle-big') == 'needle-big one', 'double-indirect file pipeline')
        require(not guest.command('cp big bigcopy'), 'large copy')
        require(guest.command('grep needle-big bigcopy') == 'needle-big one', 'large copy exact text')
        guest.command('mkdir dst')
        require(not guest.command('mv copy dst/renamed'), 'move file')
        require(guest.command('cat dst/renamed') == 'alpha one\nbeta two\nalpha three', 'moved file contents')
        guest.command('cd srcdir/nested', next_prompt='/srcdir/nested $')
        require(guest.command('find renamed', prompt='/srcdir/nested $') == '/dst/renamed', 'find must start at root')
        guest.command('cd /', prompt='/srcdir/nested $', next_prompt='/ $')
        require(not guest.command('mv srcdir moved'), 'directory rename')
        require(not guest.command('mv moved dst'), 'directory move')
        guest.command('cd dst/moved/nested', next_prompt='/dst/moved/nested $')
        guest.command('cd ..', prompt='/dst/moved/nested $', next_prompt='/dst/moved $')
        guest.command('cd ..', prompt='/dst/moved $', next_prompt='/dst $')
        guest.command('cd /', prompt='/dst $', next_prompt='/ $')
        guest.command('cd dst/moved/nested', next_prompt='/dst/moved/nested $')
        require(not guest.command('mv /dst/moved /relocated', prompt='/dst/moved/nested $',
                                  next_prompt='/relocated/nested $'), 'moving active CWD ancestor')
        require(not guest.command('mv /relocated /dst/moved', prompt='/relocated/nested $',
                                  next_prompt='/dst/moved/nested $'), 'restoring active CWD ancestor')
        guest.command('cd /', prompt='/dst/moved/nested $', next_prompt='/ $')
        require('error:' in guest.command('mv dst dst/moved'), 'directory cycle accepted')
        require(guest.command('find needle') == '/dst/moved/nested/needle', 'find moved subtree')
        require(not guest.command('rm dst/renamed'), 'rm file')
        require(not guest.command('cp empty emptycopy'), 'empty copy')
        require(not guest.command('cat emptycopy'), 'empty read')
        require('error:' in guest.command('cat missing'), 'missing file status')
        require('error:' in guest.command('cat notes |'), 'empty pipeline stage accepted')
        require('error:' in guest.command('mkdir .'), 'reserved directory name accepted')
        require('error:' in guest.command('cp notes emptycopy'), 'duplicate file accepted')
        print('PASS production shell at 8 MiB: all mandatory commands, pipeline, CWD, errors', flush=True)
    finally:
        guest.close()
    subprocess.run([sys.executable, '-B', 'tests/check_image.py', str(disk)], cwd=ROOT, check=True)
    before = hashlib.sha256(disk.read_bytes()).hexdigest()
    reboot = run / 'reboot'
    reboot.mkdir()
    guest = Guest(reboot, disk, memory='64M', swap_enabled=False)
    try:
        guest.wait(lambda s: s.endswith('/ $'))
        require(guest.command('find needle') == '/dst/moved/nested/needle', 'persisted directory tree')
        require(not guest.command('cat emptycopy'), 'persisted empty file')
    finally:
        guest.close()
    require(hashlib.sha256(disk.read_bytes()).hexdigest() == before, 'Read-only reboot changed filesystem')
    print('PASS shell restart without swap at 64 MiB and unchanged filesystem image', flush=True)

def rejected_image_sizes(folder):
    # Headerless machine code has no magic or entry metadata to validate.
    # M3 rejects empty files and files above the configured 1 MiB executable limit.
    for kind, size in (('empty-image', 0), ('oversized-image', 0x100001)):
        run = folder / kind
        run.mkdir()
        disk = run / 'filesystem.bin'
        image(disk, '4M')
        (run / 'shell').write_bytes(bytes(size))
        insert(run / 'shell', disk)
        before = hashlib.sha256(disk.read_bytes()).hexdigest()
        production_boot(ROOT / 'bin/OS2025.iso', disk, run, kind, 'EXT2 ready', 45)
        require(hashlib.sha256(disk.read_bytes()).hexdigest() == before, 'Rejected executable changed filesystem')
    print('PASS executable size guards; echo fallback remains usable', flush=True)


def main():
    parent = ROOT / 'bin/tests'
    parent.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix='user-', dir=parent))
    print(f'User-mode artifacts: {folder}', flush=True)
    report = {'passed': False, 'sources': source_manifest()}
    try:
        probes(folder)
        shell(folder)
        rejected_image_sizes(folder)
        report['passed'] = True
    except Exception as error:
        report['error'] = str(error)
        raise
    finally:
        (folder / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS user-mode suite; evidence: {folder}', flush=True)

if __name__ == '__main__':
    main()
