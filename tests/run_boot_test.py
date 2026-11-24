#!/usr/bin/env python3
"""Check the Book keyboard echo loop, remount and disk preservation."""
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
from evidence import source_manifest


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
            # Observe the real ELF and guest state without adding boot messages
            # or test-only instructions to the production kernel.
            kernel = iso.parent / "kernel"
            symbols = subprocess.check_output(["nm", "-n", str(kernel)], text=True)
            ready_match = re.search(r"^([0-9a-f]+) b ready$", symbols, re.MULTILINE)
            sized_symbols = subprocess.check_output(["nm", "-S", str(kernel)], text=True)
            polling_ranges = [(int(address, 16), int(address, 16) + int(size, 16))
                              for address, size in re.findall(
                                  r"^([0-9a-f]+) ([0-9a-f]+) T (?:get_keyboard_buffer|keyboard_read_event)$",
                                  sized_symbols, re.MULTILINE)]
            if not ready_match or not polling_ranges:
                raise RuntimeError("Could not locate filesystem state and keyboard polling code")
            ready_address = int(ready_match[1], 16)
            cursor_range = next(
                ((int(address, 16), int(address, 16) + int(size, 16))
                 for address, size in re.findall(
                     r"^([0-9a-f]+) ([0-9a-f]+) T (?:framebuffer_set_cursor)$",
                     sized_symbols, re.MULTILINE)),
                None,
            )
            if cursor_range is None:
                raise RuntimeError("Could not locate the framebuffer cursor routine")
            deadline = time.monotonic() + timeout
            cursor_seen = None
            while True:
                registers = qmp(proc, "human-monitor-command", {"command-line": "info registers"})
                eip = re.search(r"EIP=([0-9a-fA-F]+)", registers["return"])
                flags = re.search(r"EFL=([0-9a-fA-F]+)", registers["return"])
                in_poll = eip and any(start <= int(eip[1], 16) < end for start, end in polling_ranges)
                in_cursor = eip and cursor_range[0] <= int(eip[1], 16) < cursor_range[1]
                if eip and flags and int(flags[1], 16) & 0x200 and (in_poll or in_cursor):
                    state = qmp(proc, "human-monitor-command", {
                        "command-line": f"x /1bx {ready_address:#x}"})
                    value = re.search(r":\s*(0x[0-9a-fA-F]+)", state["return"])
                    filesystem_ready = bool(value and int(value[1], 16))
                    if filesystem_ready == (expected == "EXT2 ready"):
                        if in_poll:
                            responses.extend((registers, state))
                            break
                        now = time.monotonic()
                        if cursor_seen is None:
                            cursor_seen = now
                        elif now - cursor_seen >= 0.05:
                            responses.extend((registers, state))
                            break
                    elif filesystem_ready != (expected == "EXT2 ready"):
                        cursor_seen = None
                text = log.read_text(errors="replace") if log.exists() else ""
                if "CPU EXCEPTION" in text or proc.poll() is not None:
                    raise RuntimeError(f"Production boot failed: {name}: {text}")
                if time.monotonic() >= deadline:
                    raise RuntimeError(f"Production did not reach the keyboard echo loop: {name}")
                time.sleep(0.02)
            flags = re.search(r"EFL=([0-9a-fA-F]+)", registers["return"])
            if not flags or not int(flags[1], 16) & 0x200:
                raise RuntimeError("CPU interrupts were not enabled by initialize_idt")
            state = responses[-1]
            value = re.search(r":\s*(0x[0-9a-fA-F]+)", state["return"])
            if not value or bool(int(value[1], 16)) != (expected == "EXT2 ready"):
                raise RuntimeError(f"Unexpected filesystem mount state: {state}")

            def expect_screen(rows):
                expected_rows = [rows.get(row, "").ljust(80) for row in range(25)]
                deadline = time.monotonic() + 3
                while True:
                    result = qmp(proc, "human-monitor-command", {"command-line": "xp /2000hx 0xb8000"})
                    cells = []
                    for line in result["return"].splitlines():
                        if ":" in line:
                            cells.extend(int(v, 16) for v in re.findall(
                                r"0x[0-9a-fA-F]+", line.split(":", 1)[1]))
                    actual_rows = ["".join(chr(cell & 0xff) if cell & 0xff else " "
                                          for cell in cells[row * 80:(row + 1) * 80])
                                   for row in range(25)]
                    if actual_rows == expected_rows:
                        if any(cell >> 8 != 0x0f for cell in cells if cell & 0xff not in (0, 32)):
                            raise RuntimeError("Echo did not use the Book's white-on-black text")
                        responses.append(result)
                        return
                    if time.monotonic() >= deadline:
                        raise RuntimeError(f"Unexpected echoed text: {actual_rows!r}; expected {expected_rows!r}")
                    time.sleep(0.01)

            def send(*keys):
                key_chord(proc, list(keys))
                time.sleep(0.005)

            expect_screen({})
            send("a")
            send("shift", "b")
            send("caps_lock")
            send("c")
            send("shift", "d")
            send("caps_lock")
            send("shift", "1")
            expect_screen({0: "aBCd!"})
            send("backspace")
            expect_screen({0: "aBCd"})
            send("ret")
            send("backspace")
            for key in ("x", "y", "z"):
                send(key)
            for keys in (("left",), ("home",), ("delete",), ("f1",),
                         ("ctrl", "l"), ("tab",), ("esc",)):
                send(*keys)
            prefix = "xyz\t\x1b"
            expect_screen({0: "aBCd", 1: prefix})
            for _ in range(80 - len(prefix)):
                send("x")
            expect_screen({0: "aBCd", 1: prefix + "x" * (80 - len(prefix))})
            send("backspace")
            send("shift", "z")
            expect_screen({0: "aBCd", 1: prefix + "x" * (79 - len(prefix)) + "Z"})
            text = log.read_text(errors="replace") if log.exists() else ""
            if text:
                raise RuntimeError(f"Unexpected production diagnostic/UI output: {text}")
            (folder / f"{name}.qmp-evidence.json").write_text(json.dumps(responses, indent=2) + "\n")
            qmp(proc, "quit")
            proc.wait(timeout=3)
            if proc.returncode != 0:
                raise RuntimeError(f"QMP quit returned {proc.returncode}")
            print(f"PASS {name}: {expected}; character echo, modifiers and column wrap", flush=True)
            return {"startup": expected, "keyboard_echo": True, "column_wrap": True, "exit": proc.returncode}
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
    report = {"passed": False, "iso": str(iso), "iso_sha256": digest(iso), "boots": {}, "sources": source_manifest()}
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
        if metadata["directories"] != 1 or metadata["files"] != 0:
            raise RuntimeError(f"Unexpected demo data in the UI-free kernel: {metadata}")
        print("PASS production remount SHA-256 unchanged and independent metadata check", flush=True)

        sample_copy = folder / "incompatible-sample-copy.bin"
        with sample_copy.open("xb") as output:
            output.write(original_sample.read_bytes())
        if digest(sample_copy) != sample_hash:
            raise RuntimeError("Sample copy differs from source before boot")
        report["boots"]["sample"] = production_boot(
            iso, sample_copy, folder, "sample",
            "EXT2 unavailable: incompatible metadata", args.timeout)
        if digest(sample_copy) != sample_hash or digest(original_sample) != sample_hash:
            raise RuntimeError("Incompatible sample or its source changed")
        report["sample_sha256"] = sample_hash

        foreign = folder / "foreign.bin"
        create_image(foreign)
        with foreign.open("r+b") as output:
            output.write(b"FOREIGN DISK - MUST REMAIN UNCHANGED\n")
            output.seek(17 * 512)
            output.write(bytes(range(256)) * 2)
        foreign_before = digest(foreign)
        report["boots"]["foreign"] = production_boot(
            iso, foreign, folder, "foreign", "EXT2 ready", args.timeout)
        if digest(foreign) == foreign_before:
            raise RuntimeError("Signature-mismatched disk was not formatted")
        result = subprocess.run([sys.executable, "tests/check_image.py", str(foreign)],
                                cwd=ROOT, capture_output=True, text=True, timeout=30)
        if result.returncode != 0:
            raise RuntimeError(f"Formatted foreign image is invalid: {result.stdout}{result.stderr}")
        report["foreign_sha256"] = foreign_before
        report["formatted_foreign"] = result.stdout.strip()
        print("PASS incompatible signed sample preserved; unsigned foreign disk formatted", flush=True)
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
