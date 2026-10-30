#!/usr/bin/env python3
"""Compile and exercise the actual filesystem with sanitizers and independent checks."""

import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile


def main():
    root = Path(__file__).resolve().parent.parent
    parent = root / "bin" / "tests"
    parent.mkdir(parents=True, exist_ok=True)
    run = Path(tempfile.mkdtemp(prefix="host-", dir=parent))
    print(f"Hosted test evidence: {run.relative_to(root)}", flush=True)
    flags = ["-std=gnu11", "-g", "-O1", "-Wall", "-Wextra", "-Werror",
             "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
             "-fno-pie", "-DFILESYSTEM_TEST", "-I", str(root / "src")]
    memory_names = [f"-D{name}=kernel_{name}"
                    for name in ("memcpy", "memset", "memcmp", "memmove")]
    commands = [
        ["gcc", *flags, "-fno-builtin", *memory_names, "-c", "src/stdlib/string.c",
         "-o", str(run / "string.o")],
        ["gcc", *flags, "-fno-builtin", *memory_names, "-Dread=ext2_read", "-Dwrite=ext2_write",
         "-Ddelete=ext2_delete", "-c", "src/filesystem/ext2.c",
         "-o", str(run / "ext2.o")],
        ["gcc", *flags, "-Werror", "-c", "tests/host_fs_test.c", "-o", str(run / "test.o")],
        ["gcc", "-fsanitize=address,undefined", "-no-pie", str(run / "ext2.o"),
         str(run / "test.o"), str(run / "string.o"), "-o", str(run / "host_fs_test")],
        [str(run / "host_fs_test"), str(run / "images")],
    ]
    environment = os.environ.copy()
    # LeakSanitizer cannot operate under the execution environment's ptrace;
    # AddressSanitizer memory checks and UndefinedBehaviorSanitizer remain enabled.
    environment["ASAN_OPTIONS"] = "detect_leaks=0:halt_on_error=1"
    environment["UBSAN_OPTIONS"] = "halt_on_error=1:print_stacktrace=1"
    log_path = run / "results.log"

    def execute(command, log):
        description = "$ " + shlex.join(command)
        print(description, flush=True)
        log.write(description + "\n")
        log.flush()
        try:
            result = subprocess.run(command, cwd=root, env=environment,
                                    stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                    text=True, timeout=240, check=False)
        except subprocess.TimeoutExpired as error:
            output = error.stdout or b""
            if isinstance(output, bytes):
                output = output.decode(errors="replace")
            print(output, end="", flush=True)
            log.write(output + "\nFAIL: exceeded 240-second test timeout\n")
            return 124
        print(result.stdout, end="", flush=True)
        log.write(result.stdout)
        log.write(f"exit status: {result.returncode}\n")
        log.flush()
        return result.returncode

    with log_path.open("x") as log:
        for command in commands:
            status = execute(command, log)
            if status:
                print(f"FAIL; evidence retained at {log_path.relative_to(root)}", flush=True)
                return status if status > 0 else 1
        images = sorted((run / "images").glob("*.bin"))
        if not images:
            print("FAIL: harness produced no images", flush=True)
            return 1
        status = execute([sys.executable, "tests/check_image.py", "--host-fixtures",
                          *map(str, images)], log)
        if status:
            return status
        print("PASS: ASan/UBSan hosted filesystem and independent image/content checks", flush=True)
        log.write("PASS: ASan/UBSan hosted filesystem and independent image/content checks\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
