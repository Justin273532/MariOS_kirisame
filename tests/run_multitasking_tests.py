#!/usr/bin/env python3
"""Production ISO: Chapter 4 multitasking, PIT timer stability, clock, hello, fault containment, low-RAM boot."""
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
from run_qemu_tests import ROOT, qmp, key_chord
from run_user_tests import DEFAULT_PROMPT, Guest, KEYS, image, insert, require
from evidence import source_manifest

CLOCK_RE = re.compile(r'^\d{2}:\d{2}:\d{2}$')


class MultitaskingGuest(Guest):
    """Guest wrapper that separates the bottom-right clock overlay (row 24, cols 72..79) from shell output."""

    def raw_cells(self):
        result = qmp(self.proc, 'human-monitor-command', {'command-line': 'xp /2000hx 0xb8000'})
        cells = []
        for line in result['return'].splitlines():
            if ':' in line:
                cells.extend(int(n, 16) for n in re.findall(r'0x[0-9a-fA-F]+', line.split(':', 1)[1]))
        return cells

    def clock_region(self):
        cells = self.raw_cells()
        if len(cells) < 2000:
            return ''
        start = 24 * 80 + 72
        return ''.join(chr(c & 255) if c & 255 else ' ' for c in cells[start:start + 8])

    def screen(self):
        cells = self.raw_cells()
        lines = []
        for row in range(25):
            row_cells = cells[row * 80:(row + 1) * 80]
            if len(row_cells) == 80:
                tail = ''.join(chr(c & 255) if c & 255 else ' ' for c in row_cells[72:80])
                if CLOCK_RE.match(tail):
                    row_cells = row_cells[:72]
            lines.append(''.join(chr(c & 255) if c & 255 else ' ' for c in row_cells).rstrip())
        return '\n'.join(lines).rstrip()

    def type_command(self, cmd):
        for ch in cmd:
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


def test_low_ram_no_swap(folder):
    """Verify demand-zero BSS allows shell to boot cleanly at 8M & 16M RAM without a swap drive."""
    for mem in ('8M', '16M'):
        run = folder / f'lowram-{mem}'
        run.mkdir()
        disk = run / 'filesystem.bin'
        image(disk, '4M')
        insert(ROOT / 'bin/shell', disk)
        insert(ROOT / 'bin/hello', disk)
        guest = MultitaskingGuest(run, disk, memory=mem, swap_enabled=False)
        try:
            guest.wait(lambda s: s.endswith(DEFAULT_PROMPT), timeout=30)
            ps_out = guest.command('ps')
            require('shell' in ps_out and 'RUNNING' in ps_out, f'ps failed at {mem}: {ps_out!r}')
            guest.type_command('exec hello')
            guest.wait(lambda s: 'Hello World!' in s, timeout=15)
            print(f'PASS low-RAM {mem} without swap drive: shell + exec hello', flush=True)
        finally:
            guest.close()


def test_multitasking_suite(folder):
    """Verify Book 4.2.3 (>10s timer stability), 4.3.1 exit, 4.3.2 exec/ps/kill, 4.3.3 clock, 4.3.4 hello, fault isolation."""
    run = folder / 'multitasking'
    run.mkdir()
    disk = run / 'filesystem.bin'
    image(disk, '4M')
    insert(ROOT / 'bin/shell', disk)
    insert(ROOT / 'bin/clock', disk)
    insert(ROOT / 'bin/hello', disk)
    insert(ROOT / 'bin/pacman', disk)
    insert(ROOT / 'bin/doom', disk)
    shutil.copyfile(ROOT / 'bin/protect-memory', run / 'badmem')
    shutil.copyfile(ROOT / 'bin/protect-io', run / 'badio')
    insert(run / 'badmem', disk)
    insert(run / 'badio', disk)
    (run / 'notrail').write_bytes(b'no-newline-here')
    (run / 'tabfile').write_bytes(b'a\tb\r\nc\n')
    insert(run / 'notrail', disk)
    insert(run / 'tabfile', disk)

    wad_file = ROOT / 'bin/doom1.wad'
    guest = MultitaskingGuest(run, disk, memory='32M', swap_enabled=True,
                              wad_path=wad_file if wad_file.is_file() else None)
    try:
        guest.wait(lambda s: s.endswith(DEFAULT_PROMPT), timeout=30)

        # 1. Book 4.2.3: Single-process timer interrupt stability (>10s)
        time.sleep(10.5)
        ps_initial = guest.command('ps')
        require('1    RUNNING  shell' in ps_initial, f'Initial ps mismatch after 10s timer: {ps_initial!r}')
        print('PASS Book 4.2.3: >10s single-process PIT IRQ0 timer stability', flush=True)

        # 2. Formatting fixes: cat without trailing newline & tab/CRLF expansion
        require(guest.command('cat notrail') == 'no-newline-here', 'cat without trailing newline failed')
        tab_out = guest.command('cat tabfile')
        require('\t' not in tab_out and '\r' not in tab_out and 'a   b' in tab_out, f'tab/CR expansion failed: {tab_out!r}')
        print('PASS framebuffer tab/CR expansion and trailing-LF cat handling', flush=True)

        # 3. Book 4.3.4 & 4.3.1: External app "Hello World!" + automatic SYS_EXIT via crt0.s
        guest.type_command('exec hello')
        guest.wait(lambda s: 'Hello World!' in s, timeout=15)
        # Press Enter once so shell displays a clean fresh prompt after async Hello World! output
        key_chord(guest.proc, ['ret'])
        guest.wait(lambda s: s.endswith(DEFAULT_PROMPT), timeout=15)
        deadline = time.monotonic() + 5
        ps_after_hello = ''
        while time.monotonic() < deadline:
            ps_after_hello = guest.command('ps')
            if 'hello' not in ps_after_hello:
                break
            time.sleep(0.1)
        require('hello' not in ps_after_hello and 'shell' in ps_after_hello,
                f'hello did not exit cleanly: {ps_after_hello!r}')
        print('PASS Book 4.3.1 & 4.3.4: external app "Hello World!" ran and exited cleanly', flush=True)

        # 3b. External Game App: Google Pac-Man in VGA Mode 13h -> pixel render -> input -> clean text-mode restore
        guest.type_command('exec pacman')
        gfx_drawn = False
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            res = qmp(guest.proc, 'human-monitor-command', {'command-line': 'xp /64bx 0xa0000'})['return']
            # Check row 16 of Mode 13h (maze top blue wall at 0xA0000 + 16*320 + 4 = 0xA1404)
            res_maze = qmp(guest.proc, 'human-monitor-command', {'command-line': 'xp /64bx 0xa1404'})['return']
            vals = [int(n, 16) for line in res_maze.splitlines() if ':' in line
                    for n in re.findall(r'0x[0-9a-fA-F]+', line.split(':', 1)[1])]
            if any(v != 0 for v in vals):
                gfx_drawn = True
                break
            time.sleep(0.1)
        require(gfx_drawn, 'Pac-Man did not render VGA Mode 13h pixels into 0xA0000')
        # Send gameplay inputs (left, right, pause, unpause) then quit cleanly with 'q'
        for k in (['left'], ['right'], ['p'], ['p'], ['q']):
            key_chord(guest.proc, k)
            time.sleep(0.12)
        guest.wait(lambda s: s.endswith(DEFAULT_PROMPT), timeout=15)
        ps_after_pac = guest.command('ps')
        require('pacman' not in ps_after_pac and 'shell' in ps_after_pac,
                f'pacman did not exit cleanly back to shell: {ps_after_pac!r}')
        print('PASS Book 4.3.4: Google Pac-Man VGA Mode 13h rendered, accepted input, and restored text shell cleanly', flush=True)

        # 3c. Real 1993 DOOM (official id Software doomgeneric + Shareware doom1.wad) in VGA Mode 13h
        if wad_file.is_file():
            guest.type_command('exec doom')
            doom_drawn = False
            deadline = time.monotonic() + 20
            while time.monotonic() < deadline:
                res_vram = qmp(guest.proc, 'human-monitor-command', {'command-line': 'xp /64bx 0xA4000'})['return']
                vals = [int(n, 16) for line in res_vram.splitlines() if ':' in line
                        for n in re.findall(r'0x[0-9a-fA-F]+', line.split(':', 1)[1])]
                if any(v != 0 for v in vals):
                    doom_drawn = True
                    break
                time.sleep(0.15)
            require(doom_drawn, 'Real DOOM 1993 did not render Title/Game screen into VGA Mode 13h 0xA0000')
            # Open menu (Esc), wrap up to Quit Game (Up -> Enter -> 'y') to trigger real I_Quit()!
            time.sleep(0.4)
            for k in (['esc'], ['up'], ['ret'], ['y']):
                key_chord(guest.proc, k)
                time.sleep(0.35)
            guest.wait(lambda s: s.endswith(DEFAULT_PROMPT), timeout=15)
            ps_after_doom = guest.command('ps')
            require('doom' not in ps_after_doom and 'shell' in ps_after_doom,
                    f'Real DOOM 1993 did not exit cleanly back to shell: {ps_after_doom!r}')
            print('PASS Book 4.3.4: Real 1993 DOOM (doomgeneric + doom1.wad) rendered in Mode 13h and quit cleanly via menu', flush=True)

        # 4. Book 4.3.3 & 4.3.2: Background clock program (row 24, cols 72..79), live ticking, ps | grep, kill, re-exec
        guest.command('exec clock')
        t1 = ''
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            val = guest.clock_region()
            if CLOCK_RE.match(val):
                t1 = val
                break
            time.sleep(0.1)
        require(bool(t1), f'Clock did not appear at bottom-right (row 24 col 72..79): {guest.clock_region()!r}')

        t2 = t1
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            val = guest.clock_region()
            if CLOCK_RE.match(val) and val != t1:
                t2 = val
                break
            time.sleep(0.15)
        require(t2 != t1, f'Clock did not advance from {t1} to {t2}')
        print(f'PASS Book 4.3.3: clock ticked live at bottom-right ({t1} -> {t2})', flush=True)

        ps_clock = guest.command('ps | grep clock')
        m = re.search(r'^(\d+)\s+\w+\s+clock$', ps_clock.strip())
        require(m is not None, f'ps | grep clock failed: {ps_clock!r}')
        clock_pid = m.group(1)

        # Kill clock, verify it disappears from ps and stops updating
        require(not guest.command(f'kill {clock_pid}'), f'kill {clock_pid} failed')
        ps_after_kill = guest.command('ps')
        require('clock' not in ps_after_kill, f'clock still in ps after kill: {ps_after_kill!r}')
        require('error:' in guest.command(f'kill {clock_pid}'), 'double kill should fail')
        frozen_before = guest.clock_region()
        time.sleep(1.5)
        frozen_after = guest.clock_region()
        require(frozen_after == frozen_before, f'Clock kept ticking after kill ({frozen_before} -> {frozen_after})')

        # Re-exec clock and verify it resumes ticking (Book 4.3.3 requirement)
        guest.command('exec clock')
        t3 = guest.clock_region()
        t4 = t3
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            val = guest.clock_region()
            if CLOCK_RE.match(val) and val != t3:
                t4 = val
                break
            time.sleep(0.15)
        require(t4 != t3, f'Re-exec clock did not tick ({t3} -> {t4})')
        ps_reexec = guest.command('ps | grep clock')
        require('clock' in ps_reexec, f're-exec clock not in ps: {ps_reexec!r}')
        print(f'PASS Book 4.3.2 & 4.3.3: kill, freeze check & re-exec clock verified ({t3} -> {t4})', flush=True)

        # 5. Ring-3 fault containment: faulting child apps (#PF 0x0E and #GP 0x0D) terminate cleanly
        for app, vec in (('badmem', '0x0E'), ('badio', '0x0D')):
            guest.type_command(f'exec {app}')
            deadline = time.monotonic() + 10
            while time.monotonic() < deadline:
                diag = guest.log.read_text(errors='replace') if guest.log.exists() else ''
                if vec in diag:
                    break
                time.sleep(0.1)
            require(vec in guest.log.read_text(errors='replace'), f'{app} did not trigger {vec}')
            before_ps = guest.screen()
            guest.type_command('ps')
            deadline = time.monotonic() + 10
            survived = False
            while time.monotonic() < deadline:
                sc = guest.screen()
                if sc != before_ps and 'PID  STATE    NAME' in sc:
                    ps_tail = sc.rsplit('PID  STATE    NAME', 1)[1]
                    if '1    RUNNING  shell' in ps_tail and 'clock' in ps_tail and app not in ps_tail and ps_tail.rstrip().endswith(DEFAULT_PROMPT):
                        survived = True
                        break
                time.sleep(0.1)
            require(survived, f'Shell/clock did not survive {app} ({vec}): {guest.screen()!r}')
        print('PASS Ring-3 fault containment: badmem (0x0E) & badio (0x0D) isolated while shell & clock survived', flush=True)
    finally:
        guest.close()
    subprocess.run([sys.executable, '-B', 'tests/check_image.py', str(disk)], cwd=ROOT, check=True)


def main():
    parent = ROOT / 'bin/tests'
    parent.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix='multitasking-', dir=parent))
    print(f'Multitasking test artifacts: {folder}', flush=True)
    report = {'passed': False, 'sources': source_manifest()}
    try:
        test_low_ram_no_swap(folder)
        test_multitasking_suite(folder)
        report['passed'] = True
    except Exception as error:
        report['error'] = str(error)
        raise
    finally:
        (folder / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS multitasking suite; evidence: {folder}', flush=True)


if __name__ == '__main__':
    main()
