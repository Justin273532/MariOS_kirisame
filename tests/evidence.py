"""Hash the exact local sources used by a run without invoking Git."""
import hashlib
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

def source_manifest():
    paths = [p for p in (ROOT / 'Makefile', ROOT / 'README.md') if p.is_file()]
    for folder in ('src', 'tests', 'tools'):
        paths.extend(p for p in (ROOT / folder).rglob('*')
                     if p.is_file() and '__pycache__' not in p.parts)
    files = {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest()
             for p in sorted(paths)}
    aggregate = hashlib.sha256(''.join(f'{p}\0{h}\n' for p, h in files.items()).encode()).hexdigest()
    return {'source_sha256': aggregate, 'files': files}
