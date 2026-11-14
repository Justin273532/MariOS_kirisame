#!/usr/bin/env python3
"""Run the Chapter 4 user clock through its process lifecycle in QEMU."""
import re
from pathlib import Path
import tempfile
import time
from run_qemu_tests import ROOT
from run_user_tests import Guest, image, insert, require


def wait_clock(guest, previous=None):
    pattern = re.compile(r"\b(\d{2}:\d{2}:\d{2})\b")
    deadline = time.monotonic() + 10
    while time.monotonic() < deadline:
        screen = guest.screen()
        match = pattern.search(screen.splitlines()[0] if screen else "")
        if match and match.group(1) != previous:
            guest.evidence.append(screen)
            return match.group(1)
        time.sleep(0.03)
    raise RuntimeError(f"Clock did not advance from {previous!r}; screen={guest.screen()!r}")


def main():
    parent = ROOT / "bin/tests"
    parent.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix="clock-", dir=parent))
    disk = folder / "filesystem.bin"
    image(disk, "4M")
    insert(ROOT / "bin/shell", disk)
    insert(ROOT / "bin/clock", disk)
    guest = Guest(folder, disk, memory="64M", swap_enabled=False)
    try:
        guest.wait(lambda screen: screen.endswith("/ $"))
        guest.command("exec clock")
        guest.command("ps")
        first = wait_clock(guest)
        second = wait_clock(guest, first)

        processes = guest.command("ps")
        match = re.search(r"(?m)^(\d+)\s+\w+\s+clock$", processes)
        require(match is not None, f"Clock missing from process list: {processes!r}")
        pid = match.group(1)
        guest.command(f"kill {pid}")
        after_kill = guest.command("ps")
        require(not re.search(r"(?m)^\d+\s+\w+\s+clock$", after_kill),
                f"Clock remains after kill: {after_kill!r}")

        guest.command("exec clock")
        restarted = wait_clock(guest, second)
        require(restarted != second, "Relaunched clock did not update")
        after_restart = guest.command("ps")
        require(re.search(r"(?m)^\d+\s+\w+\s+clock$", after_restart) is not None,
                f"Relaunched clock missing from process list: {after_restart!r}")
        print(f"PASS clock: CMOS display advanced {first} -> {second}, kill and relaunch succeeded")
        print(f"Clock QEMU evidence: {folder}")
    finally:
        guest.close()


if __name__ == "__main__":
    main()
