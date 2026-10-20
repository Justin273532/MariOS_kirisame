"""Remove only known generated build artifacts, retaining images/test evidence."""
from pathlib import Path
import shutil

root = Path(__file__).resolve().parents[1] / "bin"
for directory in [root, *(root / f"test-{n}" for n in (1, 2, 3))]:
    for name in ("obj", "iso-stage"):
        path = directory / name
        if path.is_dir() and not path.is_symlink():
            shutil.rmtree(path)
    for name in ("kernel", "OS2025.iso"):
        path = directory / name
        if path.is_file() and not path.is_symlink():
            path.unlink()
