"""Remove known build outputs while retaining disks, unknown files and evidence."""
from pathlib import Path
import shutil


def clean(root):
    root = Path(root)
    for directory in [root, *(root / f"test-{n}" for n in (1, 2, 3, 4))]:
        for name in ("obj", "iso-stage", "user"):
            path = directory / name
            if path.is_dir() and not path.is_symlink():
                shutil.rmtree(path)
        for name in ("kernel", "OS2025.iso", "shell", "shell.elf", "inserter", "host-ext2.o", "host-ext2.d",
                     "probe", "probe.elf", "protect-memory", "protect-memory.elf", "protect-io", "protect-io.elf", "flat-binary"):
            path = directory / name
            if path.is_file() and not path.is_symlink():
                path.unlink()


if __name__ == "__main__":
    clean(Path(__file__).resolve().parents[1] / "bin")
