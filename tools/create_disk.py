"""Create a new 16 MiB MariFS raw image (or 32M swap) without replacing an existing path."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
target = Path(sys.argv[1]).absolute()
size = sys.argv[2] if len(sys.argv) > 2 else "64M"
if size not in ("4M", "16M", "32M", "64M"):
    raise SystemExit("Only 4M, 16M, 32M, or 64M images are supported")
if not target.parent.resolve().is_relative_to(root):
    raise SystemExit("Disk image must be inside this workspace")
target.parent.mkdir(parents=True, exist_ok=True)
if target.exists() or target.is_symlink():
    raise SystemExit(f"Refusing to replace existing image: {target}")
with tempfile.TemporaryDirectory(prefix="new-disk-", dir=target.parent) as tmp:
    image = Path(tmp) / "new.bin"
    subprocess.run(["qemu-img", "create", "-f", "raw", str(image), size], check=True)
    os.link(image, target)  # Atomic publication; fails if target already exists.
print(f"Created {target} ({size}). Existing images are never recreated.")
