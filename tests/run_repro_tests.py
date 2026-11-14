#!/usr/bin/env python3
"""Run standalone targets in fresh local source-only copies, without Git."""
import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from evidence import ROOT, source_manifest


def main():
    parent = ROOT / 'bin/tests'
    parent.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix='repro-', dir=parent))
    report = {'passed': False, 'sources': source_manifest(), 'targets': {}}
    try:
        for target in ('test-inserter', 'test-tools'):
            work = run / target
            work.mkdir()
            for name in ('Makefile', 'README.md'):
                shutil.copyfile(ROOT / name, work / name)
            for name in ('src', 'tests', 'tools'):
                shutil.copytree(ROOT / name, work / name,
                                ignore=shutil.ignore_patterns('__pycache__', '*.pyc'))
            # The inserter suite uses the bundled historical image as a fixture.
            fixture = Path('.kit/ch2/sample-image.bin')
            (work / fixture).parent.mkdir(parents=True)
            shutil.copyfile(ROOT / fixture, work / fixture)
            if (work / 'bin').exists():
                raise RuntimeError('Fresh source fixture unexpectedly has build outputs')
            result = subprocess.run(['make', target], cwd=work, capture_output=True,
                                    text=True, timeout=120)
            (run / (target + '.log')).write_text(result.stdout + result.stderr)
            report['targets'][target] = {'exit': result.returncode, 'working_directory': str(work)}
            if result.returncode != 0:
                raise RuntimeError(f'{target} failed in a fresh source tree; see {run}')
            prefix = 'inserter-' if target == 'test-inserter' else 'tools-'
            results = list((work / 'bin/tests').glob(prefix + '*/result.json'))
            if len(results) != 1:
                raise RuntimeError(f'{target} did not create its own evidence directory')
            data = json.loads(results[0].read_text())
            if not data['passed'] or data['sources']['source_sha256'] != report['sources']['source_sha256']:
                raise RuntimeError(f'{target} did not verify the expected local sources')
        report['passed'] = True
    except Exception as error:
        report['error'] = str(error)
        raise
    finally:
        (run / 'result.json').write_text(json.dumps(report, indent=2) + '\n')
    print(f'PASS standalone targets in fresh source-only trees; evidence: {run}', flush=True)


if __name__ == '__main__':
    main()
