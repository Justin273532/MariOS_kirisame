#!/usr/bin/env python3
"""Exercise the real hosted inserter on disposable images, including failures."""
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
sys.dont_write_bytecode = True
from check_image import Image
from evidence import ROOT, source_manifest

def require(condition, message):
    if not condition:
        raise RuntimeError(message)

def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()

def main():
    parent = ROOT / 'bin/tests'
    parent.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix='inserter-', dir=parent))
    disk = run / 'filesystem.bin'
    disk.write_bytes(bytes(4 * 1024 * 1024))
    report = {'passed': False, 'sources': source_manifest(), 'commands': []}
    def invoke(source, parent='1', target=disk, replace=False, success=True):
        command = [str(ROOT / 'bin/inserter'), *(['-f'] if replace else []), str(source), parent, str(target)]
        before = digest(target)
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=30)
        report['commands'].append({'command': command, 'exit': result.returncode,
                                   'output': result.stdout + result.stderr})
        require((result.returncode == 0) == success, f'Unexpected inserter result: {result.stdout}{result.stderr}')
        if not success:
            require(digest(target) == before, 'Failed insertion changed the disk')
    try:
        invoke(run / 'absent', success=False)
        for size in (0, 1, 511, 512, 513, 6145, 71681):
            path = run / f'bytes-{size}'
            path.write_bytes(bytes((i * 37 + 11) & 255 for i in range(size)))
            invoke(path)
        path = run / 'bytes-513'
        invoke(path, success=False)
        path.write_bytes(b'replacement with a different length\n')
        invoke(path, replace=True)
        folder = run / 'tree' / 'nested'
        folder.mkdir(parents=True)
        (folder / 'data').write_bytes(b'nested\x00bytes\xff\n')
        (folder / 'zero').write_bytes(b'')
        invoke(run / 'tree')
        invoke(path, parent='0', success=False)
        invoke(path, parent='4294967295', success=False)
        invoke(path, parent='1trailing', success=False)
        bad_tree = run / 'bad-tree'
        bad_tree.mkdir()
        (bad_tree / 'a').write_text('will not be committed')
        (bad_tree / 'link').symlink_to(path)
        invoke(bad_tree, success=False)
        large = run / 'too-large'
        with large.open('wb') as output:
            output.truncate(4 * 1024 * 1024 + 1)
        invoke(large, success=False)
        truncated = run / 'truncated.bin'
        truncated.write_bytes(bytes(512))
        invoke(path, target=truncated, success=False)
        sample = run / 'sample-copy.bin'
        shutil.copyfile(ROOT / '.kit/ch2/sample-image.bin', sample)
        invoke(path, target=sample, success=False)
        checker = Image(disk)
        report['image'] = checker.check()
        expected = {f'/bytes-{size}': bytes((i * 37 + 11) & 255 for i in range(size))
                    for size in (0, 1, 511, 512, 513, 6145, 71681)}
        expected['/bytes-513'] = path.read_bytes()
        expected.update({'/tree/nested/data': b'nested\x00bytes\xff\n', '/tree/nested/zero': b''})
        require(checker.files == expected, 'Independent inserted bytes/file set mismatch')
        require(checker.directories == {'/', '/tree', '/tree/nested'}, 'Inserted directory tree mismatch')
        report['passed'] = True
    except Exception as error:
        report['error'] = str(error)
        raise
    finally:
        (run / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS inserter: files/directories/replace/boundaries/refused writes; evidence: {run}', flush=True)

if __name__ == '__main__':
    main()
