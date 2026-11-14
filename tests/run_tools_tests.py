#!/usr/bin/env python3
"""Verify image creation and clean preservation using an isolated output tree."""
import hashlib
import importlib.util
import json
from pathlib import Path
import subprocess
import sys
import tempfile
sys.dont_write_bytecode = True
from evidence import ROOT, source_manifest

def require(condition, message):
    if not condition:
        raise RuntimeError(message)

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    parent = ROOT / 'bin/tests'
    parent.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix='tools-', dir=parent))
    report = {'passed': False, 'sources': source_manifest()}
    try:
        disk, swap = run / 'keep.bin', run / 'swap.bin'
        for path, size in ((disk, '4M'), (swap, '32M')):
            subprocess.run([sys.executable, '-B', 'tools/create_disk.py', str(path), size], cwd=ROOT, check=True, capture_output=True)
            require(path.stat().st_size == (4 if size == '4M' else 32) * 1024 * 1024, 'Wrong image size')
            before = digest(path)
            result = subprocess.run([sys.executable, '-B', 'tools/create_disk.py', str(path), size], cwd=ROOT, capture_output=True)
            require(result.returncode != 0 and digest(path) == before, 'Existing image replaced')
        invalid = subprocess.run([sys.executable, '-B', 'tools/create_disk.py', str(run / 'bad.bin'), '1M'], cwd=ROOT, capture_output=True)
        require(invalid.returncode != 0 and not (run / 'bad.bin').exists(), 'Invalid image size accepted')
        unknown = run / 'owner-notes.txt'
        unknown.write_text('keep this')
        evidence = run / 'tests/results.log'
        evidence.parent.mkdir()
        evidence.write_text('retained')
        (run / 'obj').mkdir()
        (run / 'obj/generated.o').write_text('generated')
        (run / 'test-4/obj').mkdir(parents=True)
        (run / 'test-4/obj/generated.o').write_text('generated')
        (run / 'kernel').write_text('generated')
        (run / 'shell').write_text('generated')
        (run / 'flat-binary').write_text('generated')
        link_target = run / 'owner-data'
        link_target.mkdir()
        (link_target / 'keep').write_text('preserved')
        (run / 'user').symlink_to(link_target, target_is_directory=True)
        spec = importlib.util.spec_from_file_location('clean_build', ROOT / 'tools/clean_build.py')
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        hashes = {p: digest(p) for p in (disk, swap, unknown, evidence, link_target / 'keep')}
        module.clean(run)
        require(all(p.exists() and digest(p) == value for p, value in hashes.items()), 'Clean changed retained data')
        require(not (run / 'obj').exists() and not (run / 'test-4/obj').exists() and
                not (run / 'kernel').exists() and not (run / 'shell').exists() and
                not (run / 'flat-binary').exists(), 'Generated artifacts not cleaned')
        require((run / 'user').is_symlink(), 'Clean followed output symlink')
        report['passed'] = True
    except Exception as error:
        report['error'] = str(error)
        raise
    finally:
        (run / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS tools: explicit image sizes, no replacement, clean preserves data; evidence: {run}')

if __name__ == '__main__':
    main()
