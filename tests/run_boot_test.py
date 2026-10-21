#!/usr/bin/env python3
"""Exercise the production console/workshop, remount, and refused-disk preservation."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import time

# Imports only share QMP transport; this executes the production ISO without test hooks.
sys.dont_write_bytecode = True
from run_qemu_tests import ROOT, qmp, wait_qmp_line, key_chord


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def create_image(path):
    if path.exists():
        raise RuntimeError(f"Refusing to replace {path}")
    subprocess.run(["qemu-img", "create", "-f", "raw", str(path), "4M"],
                   cwd=ROOT, check=True)


def production_boot(iso, image, folder, name, expected, timeout):
    log = folder / f"{name}.debug.log"
    errors = folder / f"{name}.stderr.log"
    command = [
        "qemu-system-i386", "-accel", "tcg", "-m", "64M", "-display", "none",
        "-serial", "none", "-monitor", "none", "-no-reboot", "-boot", "d",
        "-cdrom", str(iso), "-drive",
        f"file={image},format=raw,if=ide,index=0,media=disk",
        "-debugcon", f"file:{log}", "-global", "isa-debugcon.iobase=0xe9",
        "-qmp", "stdio",
    ]
    (folder / f"{name}.command.json").write_text(json.dumps(command, indent=2) + "\n")
    with errors.open("xb") as stderr:
        proc = subprocess.Popen(command, cwd=ROOT, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, stderr=stderr, bufsize=0)
        responses = []
        try:
            greeting = wait_qmp_line(proc)
            if "QMP" not in greeting:
                raise RuntimeError(f"Unexpected QMP greeting: {greeting}")
            qmp(proc, "qmp_capabilities")
            deadline = time.monotonic() + timeout
            while True:
                text = log.read_text(errors="replace") if log.exists() else ""
                if expected in text:
                    break
                if "CPU EXCEPTION" in text or proc.poll() is not None:
                    raise RuntimeError(f"Production boot failed: {name}: {text}")
                if time.monotonic() >= deadline:
                    raise RuntimeError(f"Production boot timed out: {name}: {text}")
                time.sleep(0.02)
            if expected == "EXT2 ready" and "EXT2 unavailable" in text:
                raise RuntimeError("Production mount unexpectedly refused the fresh filesystem")
            def expect_text(row, expected_text):
                until = time.monotonic() + 5
                while True:
                    result = qmp(proc, "human-monitor-command", {
                        "command-line": f"xp /80hx {0xB8000 + row * 160:#x}"})
                    cells = []
                    for line in result["return"].splitlines():
                        if ":" in line:
                            cells.extend(int(v, 16) for v in re.findall(
                                r"0x[0-9a-fA-F]+", line.split(":", 1)[1]))
                    actual = "".join(chr(v & 255) for v in cells)
                    if expected_text in actual:
                        responses.append(result)
                        return
                    if time.monotonic() >= until:
                        raise RuntimeError(f"Workshop row {row}: expected {expected_text!r}, got {actual!r}")
                    time.sleep(0.01)

            expect_text(0, "MariOS  /  Home")
            expect_text(19, "key labeled F1")
            if name == "first":
                qmp(proc, "screendump", {"filename": str(folder / "home.png"), "format": "png"})
            key_chord(proc, ["f3"])
            expect_text(0, "Keyboard guide")
            expect_text(10, "hold Ctrl, tap L")
            expect_text(20, "Repository: the project's source files")
            if name == "first":
                qmp(proc, "screendump", {"filename": str(folder / "help.png"), "format": "png"})
            key_chord(proc, ["f4"])
            expect_text(0, "MariOS  /  Home")
            key_chord(proc, ["f2"])
            expect_text(0, "MariOS  /  Typing pad")
            response = qmp(proc, "human-monitor-command", {"command-line": "xp /1hx 0xb81e0"})
            responses.append(response)
            match = re.search(r":\s*(0x[0-9a-fA-F]+)", response["return"])
            if match is None or int(match[1], 16) != 0x0700:
                raise RuntimeError(f"Keyboard echo cell was not initially clear: {response}")
            key_chord(proc, ["a"])
            while True:
                response = qmp(proc, "human-monitor-command", {"command-line": "xp /1hx 0xb81e0"})
                responses.append(response)
                match = re.search(r":\s*(0x[0-9a-fA-F]+)", response["return"])
                if match is not None and int(match[1], 16) == 0x0761:
                    break
                if time.monotonic() >= deadline:
                    raise RuntimeError(f"Production keyboard echo missing: {name}: {response}")
                time.sleep(0.02)
            if name == "first":
                def expect_cell(row, col, value):
                    address = 0xB8000 + 2 * (row * 80 + col)
                    until = time.monotonic() + 3
                    while True:
                        result = qmp(proc, "human-monitor-command",
                                     {"command-line": f"xp /1hx {address:#x}"})
                        match = re.search(r":\s*(0x[0-9a-fA-F]+)", result["return"])
                        if match and int(match[1], 16) == value:
                            responses.append(result)
                            return
                        if time.monotonic() >= until:
                            raise RuntimeError(f"Console cell {row},{col}: expected {value:#x}, got {result}")
                        time.sleep(0.01)

                steps = [
                    (["shift", "b"], 3, 1, 0x0742),
                    (["caps_lock", "c"], 3, 2, 0x0743),
                    (["shift", "d"], 3, 3, 0x0764),
                    (["caps_lock", "tab", "e"], 3, 8, 0x0765),
                    (["left", "delete"], 3, 8, 0x0700),
                    (["home", "insert", "x"], 3, 0, 0x0778),
                    (["right", "backspace"], 3, 1, 0x0742),
                    (["end", "q"], 3, 79, 0x0771),
                    (["ctrl", "l"], 3, 0, 0x0700),
                    (["pgdn", "home", "z"], 24, 0, 0x077A),
                    (["ret", "y"], 24, 0, 0x0779),
                    (["pgup", "home", "h"], 3, 0, 0x0768),
                ]
                for keys, row, col, value in steps:
                    key_chord(proc, keys)
                    expect_cell(row, col, value)
                expect_cell(23, 0, 0x077A)  # Previous bottom line scrolled up.
                expect_cell(0, 2, 0x3F4D)  # Startup banner survived scrolling/clear.
                print("PASS production modifiers/Tab/navigation/Insert/Delete/Backspace/Ctrl+L/scrolling",
                      flush=True)
            key_chord(proc, ["f1"])
            expect_text(0, "MariOS  /  Files")
            if name == "first":
                # Navigate with arrows and Enter, then exercise real CRUD with shortcuts.
                key_chord(proc, ["down"])
                key_chord(proc, ["up"])
                key_chord(proc, ["ret"])
                expect_text(16, "Created folder")
                for key, outcome in [
                    ("w", "Saved hello.txt to disk"),
                    ("w", "already exists; kept unchanged"),
                    ("r", "Read hello.txt from disk"),
                    ("x", "delete its file first"),
                    ("d", "Deleted hello.txt"),
                    ("r", "hello.txt missing"),
                    ("x", "Removed empty folder"),
                    ("n", "Created folder"),
                    ("w", "Saved hello.txt to disk"),
                    ("r", "Read hello.txt from disk"),
                ]:
                    key_chord(proc, [key])
                    expect_text(16, outcome)
                    if key == "r" and "from disk" in outcome:
                        expect_text(18, "Hello from MariOS! This file lives on disk.")
                qmp(proc, "screendump", {"filename": str(folder / "files.png"), "format": "png"})
                # Moving between pages must retain the file state and the typing pad.
                key_chord(proc, ["f3"])
                expect_text(0, "Keyboard guide")
                key_chord(proc, ["f4"])
                expect_text(0, "MariOS  /  Home")
                key_chord(proc, ["f1"])
                expect_text(13, "hello.txt is saved")
                expect_text(18, "Hello from MariOS! This file lives on disk.")
                print("PASS production pages, keyboard guide, actual CRUD, duplicate/nonempty rejection", flush=True)
            elif expected != "EXT2 ready":
                key_chord(proc, ["n"])
                expect_text(16, "Storage unavailable. Your disk has not been changed")
            key_chord(proc, ["esc"])
            expect_text(0, "MariOS  /  Typing pad")
            expect_text(3, "h" if name == "first" else "a")
            registers = qmp(proc, "human-monitor-command", {"command-line": "info registers"})
            responses.append(registers)
            (folder / f"{name}.qmp-evidence.json").write_text(json.dumps(responses, indent=2) + "\n")
            qmp(proc, "quit")
            proc.wait(timeout=3)
            if proc.returncode != 0:
                raise RuntimeError(f"QMP quit returned {proc.returncode}")
            print(f"PASS {name}: {expected}; actual keyboard echo VRAM=0x0761", flush=True)
            return {"startup": expected, "keyboard_vram": "0x0761", "exit": proc.returncode}
        finally:
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
            proc.stdin.close()
            proc.stdout.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--timeout", type=float, default=45)
    args = parser.parse_args()
    if not 0 < args.timeout <= 60:
        parser.error("--timeout must be greater than zero and at most 60 seconds")
    iso = ROOT / "bin" / "OS2025.iso"
    if not iso.is_file():
        raise SystemExit("Build the normal ISO with make all first")
    parent = ROOT / "bin" / "tests"
    parent.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix="production-", dir=parent))
    print(f"Production test artifacts: {folder}", flush=True)
    report = {"passed": False, "iso": str(iso), "iso_sha256": digest(iso), "boots": {}}
    original_sample = ROOT / ".kit" / "ch2" / "sample-image.bin"
    sample_hash = digest(original_sample)
    try:
        image = folder / "fresh.bin"
        create_image(image)
        report["boots"]["first"] = production_boot(
            iso, image, folder, "first", "EXT2 ready", args.timeout)
        after_first = digest(image)
        report["boots"]["second"] = production_boot(
            iso, image, folder, "second", "EXT2 ready", args.timeout)
        after_second = digest(image)
        if after_first != after_second:
            raise RuntimeError("Normal second boot changed the initialized image")
        report["fresh_image_sha256"] = after_second
        result = subprocess.run([sys.executable, "tests/check_image.py", str(image)],
                                cwd=ROOT, capture_output=True, text=True, timeout=30)
        (folder / "independent-check.log").write_text(result.stdout + result.stderr)
        if result.returncode != 0:
            raise RuntimeError(f"Independent image consistency check failed: {result.stdout}{result.stderr}")
        report["independent_image_check"] = result.stdout.strip()
        metadata = json.loads(result.stdout)
        if metadata["directories"] != 2 or metadata["files"] != 1:
            raise RuntimeError(f"Workshop data did not survive reboot: {metadata}")
        # The independent checker establishes unique ownership and reachability;
        # additionally verify the saved demo payload survived the second boot.
        if image.read_bytes().count(b"Hello from MariOS! This file lives on disk.") != 1:
            raise RuntimeError("Persisted workshop payload missing or duplicated")
        print("PASS production remount SHA-256 unchanged and independent metadata check", flush=True)

        sample_copy = folder / "incompatible-sample-copy.bin"
        with sample_copy.open("xb") as output:
            output.write(original_sample.read_bytes())
        if digest(sample_copy) != sample_hash:
            raise RuntimeError("Sample copy differs from source before boot")
        report["boots"]["sample"] = production_boot(
            iso, sample_copy, folder, "sample", "EXT2 unavailable: disk preserved", args.timeout)
        if digest(sample_copy) != sample_hash or digest(original_sample) != sample_hash:
            raise RuntimeError("Original sample or its refused copy changed")
        report["sample_sha256"] = sample_hash

        foreign = folder / "foreign.bin"
        create_image(foreign)
        with foreign.open("r+b") as output:
            output.write(b"FOREIGN DISK - MUST REMAIN UNCHANGED\n")
            output.seek(17 * 512)
            output.write(bytes(range(256)) * 2)
        foreign_before = digest(foreign)
        report["boots"]["foreign"] = production_boot(
            iso, foreign, folder, "foreign", "EXT2 unavailable: disk preserved", args.timeout)
        if digest(foreign) != foreign_before:
            raise RuntimeError("Unrecognized nonempty disk was modified")
        report["foreign_sha256"] = foreign_before
        print("PASS incompatible sample and foreign disk refused with exact SHA-256 preservation", flush=True)
        report["passed"] = True
    except Exception as exc:
        report["error"] = str(exc)
        raise
    finally:
        report["original_sample_unchanged"] = digest(original_sample) == sample_hash
        (folder / "result.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"PASS production ISO smoke suite; evidence: {folder}")


if __name__ == "__main__":
    main()
