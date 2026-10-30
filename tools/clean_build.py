"""Remove only known generated build artifacts, retaining images/test evidence."""
from pathlib import Path
import shutil
import sys

root = Path(sys.argv[1] if len(sys.argv) > 1 else "bin").resolve()
iso_name = sys.argv[2] if len(sys.argv) > 2 else "OS2025"
for directory in [root, *(root / f"test-{n}" for n in (1, 2, 3))]:
    for name in ("obj", "iso-stage"):
        path = directory / name
        if path.is_dir() and not path.is_symlink():
            shutil.rmtree(path)
    for name in ("kernel", iso_name + ".iso"):
        path = directory / name
        if path.is_file() and not path.is_symlink():
            path.unlink()
