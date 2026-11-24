#!/usr/bin/env python3
"""Execute real QEMU tests on freshly created, retained disposable images."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import selectors
import subprocess
import sys
import tempfile
import time
sys.dont_write_bytecode = True
from evidence import source_manifest

ROOT = Path(__file__).resolve().parents[1]
MODES = {"disk": 1, "filesystem": 2, "baseline": 3, "paging": 4, "process": 5}
KEYBOARD_CASES = [
    ["a"], ["shift", "a"], ["shift_r", "1"], ["caps_lock", "a"],
    ["shift", "a"], ["caps_lock", "a"], ["ctrl", "c"], ["ctrl_r", "spc"],
    ["alt", "x"], ["alt_r", "x"], ["num_lock", "kp_7"], ["shift", "kp_7"],
    ["kp_enter"], ["kp_divide"], ["up"], ["delete"], ["f1"], ["f12"],
    ["print"], ["pause"], ["scroll_lock", "a"], ["num_lock", "scroll_lock", "a"],
    ["meta_l", "a"], ["tab"], ["esc"],
]


def key_chord(proc, keys):
    # Explicit releases avoid send-key's delayed timer overlapping the next case.
    events = [{"type": "key", "data": {"down": down,
               "key": {"type": "qcode", "data": key}}}
              for down, sequence in [(True, keys), (False, reversed(keys))]
              for key in sequence]
    return qmp(proc, "input-send-event", {"events": events})


def wait_qmp_line(proc, timeout=10):
    selector = selectors.DefaultSelector()
    selector.register(proc.stdout, selectors.EVENT_READ)
    try:
        if not selector.select(timeout):
            raise RuntimeError("QMP greeting/response timeout")
        line = proc.stdout.readline()
        if not line:
            raise RuntimeError("QEMU closed QMP stream")
        return json.loads(line)
    finally:
        selector.close()


def qmp(proc, command, arguments=None):
    value = {"execute": command}
    if arguments is not None:
        value["arguments"] = arguments
    proc.stdin.write(json.dumps(value).encode() + b"\n")
    proc.stdin.flush()
    while True:
        response = wait_qmp_line(proc)
        if "error" in response:
            raise RuntimeError(f"QMP error: {response}")
        if "return" in response:
            return response


def boot(mode, iso, image, folder, number, timeout):
    log = folder / f"boot-{number}.debug.log"
    stderr = folder / f"boot-{number}.stderr.log"
    command = [
        "qemu-system-i386", "-accel", "tcg", "-m", "8M" if mode == "paging" else "64M", "-display", "none",
        "-serial", "none", "-monitor", "none", "-no-reboot", "-boot", "d",
        "-cdrom", str(iso), "-drive",
        f"file={image},format=raw,if=ide,index=0,media=disk",
        "-debugcon", f"file:{log}", "-global", "isa-debugcon.iobase=0xe9",
        "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04",
    ]
    if mode == "paging":
        command += ["-drive", f"file={folder / 'swap.bin'},format=raw,if=ide,index=1,media=disk"]
    if mode == "baseline":
        command += ["-qmp", "stdio"]
    (folder / f"boot-{number}.command.json").write_text(json.dumps(command, indent=2))
    with stderr.open("wb") as err:
        proc = subprocess.Popen(command, cwd=ROOT, stdin=subprocess.PIPE,
                                stdout=subprocess.PIPE, stderr=err, bufsize=0)
        try:
            if mode == "baseline":
                require = wait_qmp_line(proc)
                if "QMP" not in require:
                    raise RuntimeError(f"Unexpected QMP greeting: {require}")
                qmp(proc, "qmp_capabilities")
            start = time.monotonic()
            keyboard_case = 0
            while proc.poll() is None:
                text = log.read_text(errors="replace") if log.exists() else ""
                if (mode == "baseline" and keyboard_case < len(KEYBOARD_CASES) and
                        f"READY_KEYBOARD_{keyboard_case:02d}" in text):
                    key_chord(proc, KEYBOARD_CASES[keyboard_case])
                    keyboard_case += 1
                if time.monotonic() - start > timeout:
                    raise RuntimeError(f"QEMU timeout after {timeout}s: {log}")
                time.sleep(0.02)
            text = log.read_text(errors="replace") if log.exists() else ""
            print(text, end="")
            if proc.returncode != 33 or "TEST PASS" not in text or "TEST FAIL" in text:
                raise RuntimeError(f"QEMU failed exit={proc.returncode}; inspect {log} and {stderr}")
            return text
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


def check_disk_bytes(image):
    data = image.read_bytes()
    if len(data) != 4 * 1024 * 1024:
        raise RuntimeError("Disposable image size changed")
    for lba, count in [(17, 3), (100, 255), (8191, 1)]:
        expected = bytes((i * 37 + 11) & 255 for i in range(count * 512))
        if data[lba * 512:(lba + count) * 512] != expected:
            raise RuntimeError(f"Host disk byte comparison failed at LBA {lba}")
    for lba, value in [(16, 0xA6), (20, 0xB7)]:
        if data[lba * 512:(lba + 1) * 512] != bytes([value]) * 512:
            raise RuntimeError(f"Host neighboring-sector comparison failed at LBA {lba}")
    if data[4000 * 512:4000 * 512 + 20] != b"MARIOS-DISK-PERSIST\0":
        raise RuntimeError("Host persistence-marker comparison failed")
    print("PASS host raw image exact bytes/neighbor sectors/size")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--mode", choices=MODES, required=True)
    parser.add_argument("--timeout", type=float, default=60)
    args = parser.parse_args()
    iso = ROOT / "bin" / f"test-{MODES[args.mode]}" / "OS2025.iso"
    if not iso.is_file():
        raise SystemExit(f"Build the test ISO first: {iso}")
    parent = ROOT / "bin" / "tests"
    parent.mkdir(parents=True, exist_ok=True)
    folder = Path(tempfile.mkdtemp(prefix=args.mode + "-", dir=parent))
    image = folder / "storage.bin"
    if image.exists():
        raise RuntimeError("Refusing to replace an existing image")
    subprocess.run(["qemu-img", "create", "-f", "raw", str(image), "4M"],
                   cwd=ROOT, check=True)
    if args.mode == "paging":
        subprocess.run(["qemu-img", "create", "-f", "raw", str(folder / "swap.bin"), "32M"], cwd=ROOT, check=True)
    original_image_hash = hashlib.sha256(image.read_bytes()).hexdigest()
    if args.mode == "disk":
        with image.open("r+b") as disk:
            for lba, block in [
                (16, bytes([0xA6]) * 512),
                (17, bytes(i % 16 for i in range(512))),
                (18, bytes((i * 3) & 255 for i in range(512))),
                (19, bytes((i * 7 + 3) & 255 for i in range(512))),
                (20, bytes([0xB7]) * 512),
            ]:
                disk.seek(lba * 512)
                disk.write(block)
    print(f"Test artifacts: {folder}", flush=True)
    report = {"mode": args.mode, "artifact_directory": str(folder), "passed": False, "sources": source_manifest()}
    try:
        first = boot(args.mode, iso, image, folder, 1, args.timeout)
        if args.mode not in ("baseline", "paging", "process"):
            expected = "PASS DISK FIRST BOOT" if args.mode == "disk" else "PASS FILESYSTEM FIRST BOOT"
            if expected not in first:
                raise RuntimeError("First boot did not take expected fresh-image path")
            if args.mode == "disk":
                check_disk_bytes(image)
            else:
                result = subprocess.run(
                    [sys.executable, "tests/check_image.py", "--qemu-fixture", str(image)],
                    cwd=ROOT, capture_output=True, text=True, timeout=30, check=True)
                (folder / "independent-check.log").write_text(result.stdout + result.stderr)
                print(result.stdout, end="")
            before_restart = hashlib.sha256(image.read_bytes()).hexdigest()
            second = boot(args.mode, iso, image, folder, 2, args.timeout)
            expected = "PASS DISK PERSISTENCE" if args.mode == "disk" else "PASS FILESYSTEM PERSISTENCE"
            if expected not in second:
                raise RuntimeError("Second boot did not verify persisted data")
            if hashlib.sha256(image.read_bytes()).hexdigest() != before_restart:
                raise RuntimeError("Read-only second boot changed persisted disk bytes")
            report["read_only_restart_sha256"] = before_restart
            print("PASS second QEMU boot preserves exact disk SHA-256")
            if args.mode == "disk":
                check_disk_bytes(image)
        if args.mode == "paging" and hashlib.sha256(image.read_bytes()).hexdigest() != original_image_hash:
            raise RuntimeError("Swap touched the filesystem device")
        report["passed"] = True
    except Exception as exc:
        report["error"] = str(exc)
        raise
    finally:
        (folder / "result.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"PASS {args.mode} QEMU suite; evidence: {folder}")


if __name__ == "__main__":
    main()
