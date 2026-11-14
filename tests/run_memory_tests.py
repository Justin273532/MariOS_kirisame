#!/usr/bin/env python3
"""Compile the kit's small SYSTEM_MEMORY_MB configuration and boot real guests."""
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from evidence import ROOT, source_manifest
from run_boot_test import production_boot
from run_qemu_tests import boot, qmp
from run_user_tests import Guest, image, insert, require


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parent = ROOT / 'bin/tests'
    parent.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix='memory-', dir=parent))
    report = {'passed': False, 'sources': source_manifest(), 'cases': []}
    print(f'Memory configuration artifacts: {run}', flush=True)
    try:
        def build(mode, cap=8):
            config = run / f'small-memory-{cap}.mk'
            config.write_text(f'CFLAGS += -DSYSTEM_MEMORY_MB={cap}\n')
            output = run / f'kernel-{cap}-{mode}'
            command = ['make', '-f', 'Makefile', '-f', str(config),
                       f'TEST_MODE={mode}', f'BUILD_DIR={output}', 'iso']
            result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=120)
            (run / f'build-{cap}-{mode}.log').write_text(result.stdout + result.stderr)
            require(result.returncode == 0, f'Small-memory kernel build failed; see {run}')
            return output / 'OS2025.iso'

        paging_iso = build(4)
        for memory in ('8M', '16M'):
            folder = run / f'paging-{memory}'
            folder.mkdir()
            disk = folder / 'filesystem.bin'
            image(disk, '4M')
            image(folder / 'swap.bin', '32M')
            before = digest(disk)
            boot('paging', paging_iso, disk, folder, 1, 180, memory=memory)
            require(digest(disk) == before, 'Small-memory swap test changed filesystem device')
            report['cases'].append({'case': 'paging', 'guest_ram': memory,
                                    'kernel_memory_cap': '8M', 'passed': True})

        iso = build(0)
        for cap, memory in ((8, '8M'), (8, '16M'), (9, '16M')):
            shell_iso = iso if cap == 8 else build(0, cap)
            symbols = subprocess.check_output(['nm', '-n', str(shell_iso.parent / 'kernel')], text=True)
            address = re.search(r'^([0-9a-f]+) b statistics$', symbols, re.MULTILINE)[1]
            folder = run / f'shell-cap-{cap}-{memory}'
            folder.mkdir()
            disk = folder / 'filesystem.bin'
            image(disk, '4M')
            insert(ROOT / 'bin/shell', disk)
            (folder / 'notes').write_text('small memory exact\n')
            insert(folder / 'notes', disk)
            before = digest(disk)
            guest = Guest(folder, disk, memory=memory, iso=shell_iso)
            try:
                guest.wait(lambda screen: screen.endswith('/ $'))
                require(guest.command('cat notes | grep exact') == 'small memory exact',
                        'Capped-memory shell syscall/pipeline failed')
                raw = qmp(guest.proc, 'human-monitor-command',
                          {'command-line': f'x /5wx 0x{address}'})['return']
                values = []
                for line in raw.splitlines():
                    if ':' in line:
                        values.extend(int(v, 16) for v in re.findall(r'0x[0-9a-fA-F]+', line.split(':', 1)[1]))
                require(len(values) == 5 and 4 * 1024 * 1024 < values[0] <= cap * 1024 * 1024,
                        'SYSTEM_MEMORY_MB cap or detected RAM ignored')
                require(values[2] > 0 and values[3] > 0 and values[4] > 0,
                        'Capped-memory shell did not use swap')
                guest.evidence.append({'live_paging_statistics': raw})
            finally:
                guest.close()
            require(digest(disk) == before, 'Read-only shell changed filesystem image')
            report['cases'].append({'case': 'shell', 'guest_ram': memory,
                                    'kernel_memory_cap': f'{cap}M', 'statistics': values, 'passed': True})

        folder = run / 'no-swap'
        folder.mkdir()
        disk = folder / 'filesystem.bin'
        image(disk, '4M')
        insert(ROOT / 'bin/shell', disk)
        before = digest(disk)
        production_boot(iso, disk, folder, 'insufficient-memory', 'EXT2 ready', 45, memory='8M')
        require(digest(disk) == before, 'Failed user allocation changed filesystem')
        report['cases'].append({'case': 'allocation-failure-without-swap', 'guest_ram': '8M',
                                'kernel_memory_cap': '8M', 'passed': True})
        report['passed'] = True
    except Exception as error:
        report['error'] = str(error)
        raise
    finally:
        (run / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS 8/9 MiB compile-time caps, 8/16 MiB guests, swap and no-swap fallback; evidence: {run}', flush=True)


if __name__ == '__main__':
    main()
