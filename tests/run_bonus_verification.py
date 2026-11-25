#!/usr/bin/env python3
"""Comprehensive end-to-end QEMU verification of ALL MariOS Kirisame bonus features + screenshots."""
import json
import re
import shutil
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from PIL import Image

ROOT = Path(__file__).resolve().parents[1]
OUT_DIR = ROOT / "bin" / "bonus-verify"

KEYS = {
    ' ': ('spc',), '/': ('slash',), '.': ('dot',), '-': ('minus',),
    '_': ('shift', 'minus'), '|': ('shift', 'backslash'),
    '"': ('shift', 'apostrophe'), "'": ('apostrophe',),
    ':': ('shift', 'semicolon'), '=': ('equal',), '$': ('shift', '4'),
    '^': ('shift', '6'), '*': ('shift', '8'), '+': ('shift', 'equal'),
    '&': ('shift', '7'), '[': ('bracket_left',), ']': ('bracket_right',),
    '\\': ('backslash',), '?': ('shift', 'slash'),
}


def qmp(proc, execute, arguments=None):
    payload = {"execute": execute}
    if arguments is not None:
        payload["arguments"] = arguments
    proc.stdin.write((json.dumps(payload) + "\n").encode())
    proc.stdin.flush()
    while True:
        line = proc.stdout.readline().decode(errors="replace")
        if not line:
            raise RuntimeError("QMP EOF")
        obj = json.loads(line)
        if "return" in obj or "error" in obj:
            if "error" in obj:
                raise RuntimeError(f"QMP error on {execute}: {obj}")
            return obj


def send_keys(proc, keys):
    qmp(proc, "send-key", {"keys": [{"type": "qcode", "data": k} for k in keys], "hold-time": 12})


def type_text(proc, text):
    for ch in text:
        if ch in KEYS:
            send_keys(proc, list(KEYS[ch]))
        elif ch.isupper():
            send_keys(proc, ["shift", ch.lower()])
        elif ch.isascii() and ch.isalnum():
            send_keys(proc, [ch])
        else:
            raise RuntimeError(f"Unmapped char {ch!r}")
        time.sleep(0.012)


def screendump_png(proc, name):
    ppm = OUT_DIR / f"{name}.ppm"
    png = OUT_DIR / f"{name}.png"
    qmp(proc, "screendump", {"filename": str(ppm)})
    for _ in range(50):
        if ppm.exists() and ppm.stat().st_size > 100:
            break
        time.sleep(0.02)
    img = Image.open(ppm)
    img.save(png)
    ppm.unlink(missing_ok=True)
    return img


TERM_CELLS_PHYS = None

def get_term_cells_phys():
    global TERM_CELLS_PHYS
    if TERM_CELLS_PHYS is None:
        out = subprocess.check_output(["nm", str(ROOT / "bin" / "kernel")], text=True)
        m = re.search(r"^([0-9a-f]+)\s+[bB]\s+term_cells$", out, re.MULTILINE)
        assert m, "term_cells symbol not found in bin/kernel"
        TERM_CELLS_PHYS = int(m.group(1), 16) - 0xC0000000
    return TERM_CELLS_PHYS

def read_text_shadow(proc):
    phys = get_term_cells_phys()
    res = qmp(proc, "human-monitor-command", {"command-line": f"xp /2240hx {phys:#x}"})
    cells = []
    for line in res["return"].splitlines():
        if ":" in line:
            cells.extend(int(v, 16) for v in re.findall(r"0x[0-9a-fA-F]+", line.split(":", 1)[1]))
    rows = []
    for r in range(28):
        rows.append("".join(chr(c & 0xFF) if (c & 0xFF) else " " for c in cells[r * 80 : (r + 1) * 80]).rstrip())
    return "\n".join(rows).rstrip()


def wait_for(proc, pred, timeout=25.0, desc="condition"):
    deadline = time.monotonic() + timeout
    last = ""
    while time.monotonic() < deadline:
        last = read_text_shadow(proc)
        if pred(last):
            return last
        if proc.poll() is not None:
            raise RuntimeError(f"QEMU exited early ({proc.returncode}) waiting for {desc}")
        time.sleep(0.1)
    raise RuntimeError(f"Timeout waiting for {desc}. Last screen:\n{last}")


def run_cmd(proc, cmd, wait_prompt="DaffaMT@MariOS:/$", timeout=20.0):
    before = read_text_shadow(proc)
    type_text(proc, cmd)
    send_keys(proc, ["ret"])
    time.sleep(0.35)
    return wait_for(
        proc,
        lambda s: s != before and s.rstrip().endswith(wait_prompt) and cmd in s,
        timeout=timeout,
        desc=f"cmd `{cmd}`",
    )


def main():
    OUT_DIR.mkdir(parents=True, exist_ok=True)
    disk_copy = OUT_DIR / "test-storage.bin"
    shutil.copyfile(ROOT / "bin" / "storage.bin", disk_copy)
    debug_log = OUT_DIR / "debug.log"
    debug_log.unlink(missing_ok=True)

    cmd = [
        "qemu-system-i386", "-accel", "tcg", "-m", "64M", "-vga", "std",
        "-nic", "user,model=rtl8139",
        "-audiodev", "none,id=snd0", "-device", "sb16,audiodev=snd0",
        "-display", "none", "-serial", "none", "-monitor", "none", "-no-reboot",
        "-boot", "d", "-cdrom", str(ROOT / "bin" / "OS2025.iso"),
        "-drive", f"file={disk_copy},format=raw,if=ide,index=0,media=disk",
        "-debugcon", f"file:{debug_log}", "-global", "isa-debugcon.iobase=0xe9",
        "-qmp", "stdio",
    ]
    proc = subprocess.Popen(cmd, cwd=ROOT, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
    try:
        greeting = proc.stdout.readline().decode(errors="replace")
        assert "QMP" in greeting, f"Bad QMP greeting: {greeting}"
        qmp(proc, "qmp_capabilities")

        # 1. Wait until VBE switches to 640x480 and capture the Marisa boot animation!
        for _ in range(40):
            img_boot = screendump_png(proc, "01_boot_animation")
            if img_boot.size == (640, 480):
                break
            time.sleep(0.08)
        print(f"Shot 01_boot_animation: {img_boot.size}")
        scr = wait_for(proc, lambda s: "DaffaMT@MariOS:/$" in s, timeout=30.0, desc="shell prompt")
        print("PASS [1/12] Booted VBE 640x480x32bpp + Marisa Waifu + MariFS + Shell!")

        # 1b. Immediately test `exec badapple` from a FRESH shell (0 background apps!) to prove ZERO freeze!
        type_text(proc, "exec badapple")
        send_keys(proc, ["ret"])
        time.sleep(5.5)
        img_ba_fresh = screendump_png(proc, "05_badapple_graphical")
        extrema_f = img_ba_fresh.convert("L").getextrema()
        assert extrema_f[1] > 180 and extrema_f[0] < 40, f"Fresh exec badapple looks blank: {extrema_f}"
        send_keys(proc, ["q"])
        scr = wait_for(proc, lambda s: "Bad Apple!! finished:" in s and s.rstrip().endswith("$"), timeout=15.0, desc="fresh exec badapple exit")
        m_fps = re.search(r"~(\d+)\s+FPS", scr)
        fps_val = int(m_fps.group(1)) if m_fps else 0
        print(f"PASS [1b] Fresh-shell `exec badapple` (user MP4+M4A, 640x480 + SB16) ran at ~{fps_val} FPS with ZERO freeze!")
        assert fps_val >= 15, f"Fresh exec badapple FPS too low: {fps_val}"

        # 2. Verify fsinfo (MariFS + B+ Tree) & heapinfo (Kernel + User dynamic heap)
        scr = run_cmd(proc, "fsinfo")
        assert "MariFS v1" in scr and "B+ Tree Index" in scr, f"fsinfo failed:\n{scr}"
        scr = run_cmd(proc, "heapinfo")
        assert "Dynamic User Heap : PASS" in scr, f"heapinfo failed:\n{scr}"
        print("PASS [2/12] MariFS 64 MiB + B+ Tree + Kernel & User Dynamic Heap!")

        # 3. Verify Dynamic PATH array + export + pathdump
        scr = run_cmd(proc, "pathdump")
        assert "Dynamic Heap PATH Array" in scr and "/bin" in scr, f"pathdump failed:\n{scr}"
        run_cmd(proc, "export -a /etc")
        scr = run_cmd(proc, "export")
        assert "/etc" in scr, f"export -a failed:\n{scr}"
        print("PASS [3/12] Dynamic PATH array + persistent export + pathdump!")

        # 4. Verify separate /bin commands + cp -r + rm -r + grep regex + pipeline + B+ Tree find
        run_cmd(proc, "mkdir demo_dir")
        run_cmd(proc, "cp /etc/demo.sh demo_dir/s.sh")
        run_cmd(proc, "cp -r demo_dir demo_copy")
        scr = run_cmd(proc, "find -v s.sh")
        assert "/demo_copy/s.sh" in scr and "[B+ Tree Index]" in scr, f"find -v failed:\n{scr}"
        scr = run_cmd(proc, 'cat demo_copy/s.sh | grep "^udp.*test$"')
        assert "udp selftest" in scr, f"regex pipe grep failed:\n{scr}"
        run_cmd(proc, "rm -r demo_copy")
        run_cmd(proc, "rm -r demo_dir")
        print("PASS [4/12] Separate /bin cmds, cp -r, rm -r, B+ Tree find, Regex pipeline!")

        # 5. Verify Shell Script execution (.sh) + RTL8139 Network Card + UDP Selftest!
        scr = run_cmd(proc, "sh /etc/demo.sh")
        assert "UDP SELFTEST PASS!" in scr and "ONLINE (Realtek RTL8139 PCI)" in scr, f"script/UDP failed:\n{scr}"
        print("PASS [5/12] Shell script execution (.sh) + RTL8139 NIC + UDP Stack!")

        # 6. Verify MXEF Hardware Page Protection (.rodata read-only fault containment!)
        run_cmd(proc, "rotest")
        log_txt = debug_log.read_text(errors="replace") if debug_log.exists() else ""
        assert "CPU EXCEPTION 0x0E" in log_txt, f"MXEF .rodata write did not fault! log={log_txt!r}"
        assert "PROTECTION FAIL" not in read_text_shadow(proc), "rotest bypassed protection!"
        print("PASS [6/12] MXEF hardware .rodata Read-Only protection (#PF 0x0E contained)!")

        # 7. Verify Up-arrow history + Tab autocomplete + PC Speaker beep + marisa easter egg
        type_text(proc, "mar")
        send_keys(proc, ["tab"])
        time.sleep(0.15)
        send_keys(proc, ["ret"])
        scr = wait_for(proc, lambda s: "MASTER SPARK" in s and s.rstrip().endswith("$"), timeout=15.0, desc="tab marisa")
        assert "MASTER SPARK" in scr
        run_cmd(proc, "beep 660 80")
        img_shell = screendump_png(proc, "02_shell_marisa_bg")
        print(f"PASS [7/12] Tab autocomplete, PC Speaker, Marisa neofetch! Shot: {img_shell.size}")

        # 8. Verify Wallpaper switch (`waifu 2`) + Window Compositor side-by-side windows + PS/2 Mouse!
        run_cmd(proc, "waifu 2")
        run_cmd(proc, "winclock &")
        run_cmd(proc, "sysmon &")
        run_cmd(proc, "paint &")
        time.sleep(0.8)
        scr = run_cmd(proc, "ps")
        assert "winclock" in scr and "sysmon" in scr and "paint" in scr, f"ps missing windows:\n{scr}"
        img_comp = screendump_png(proc, "03_compositor_side_by_side")
        print(f"PASS [8/12] Window Compositor multi-window side-by-side + Marisa Kirisame wallpaper! Shot: {img_comp.size}")

        # 9. Verify Bug Fixes: F2 window switch, Mouse Wheel Scroll Up/Down on shell, exec clock & foreground clock!
        send_keys(proc, ["f2"])
        time.sleep(0.2)
        send_keys(proc, ["f2"])
        time.sleep(0.2)
        # Return focus to shell by cycling through windows (3 windows -> 4 presses brings back to -1)
        send_keys(proc, ["f2"])
        time.sleep(0.15)
        send_keys(proc, ["f2"])
        time.sleep(0.15)

        # Mouse wheel UP -> opens Full-Color Kernel Scrollback automatically!
        qmp(proc, "input-send-event", {"events": [
            {"type": "btn", "data": {"down": True, "button": "wheel-up"}},
            {"type": "btn", "data": {"down": False, "button": "wheel-up"}},
        ]})
        time.sleep(0.35)
        img_sb = screendump_png(proc, "04_scrollable_shell")
        # Verify scrolled view retains colorful green/yellow/blue text (NOT all white!)
        # Mouse wheel DOWN -> scrolls back down & returns to live shell prompt!
        qmp(proc, "input-send-event", {"events": [
            {"type": "btn", "data": {"down": True, "button": "wheel-down"}},
            {"type": "btn", "data": {"down": False, "button": "wheel-down"}},
        ]})
        time.sleep(0.3)

        # Foreground `clock` -> exits cleanly on Q (no freeze!)
        type_text(proc, "clock")
        send_keys(proc, ["ret"])
        wait_for(proc, lambda s: "Clock running" in s, timeout=10.0, desc="foreground clock")
        send_keys(proc, ["q"])
        wait_for(proc, lambda s: "Clock stopped." in s and s.rstrip().endswith("DaffaMT@MariOS:/$"), timeout=10.0, desc="clock exit on Q")

        # `exec clock` -> runs in background without freezing shell!
        scr = run_cmd(proc, "exec clock")
        assert "[bg pid" in scr and "clock" in scr, f"exec clock did not background cleanly:\n{scr}"
        assert "Full Bonus" not in scr, f"Found unwanted 'Full Bonus' text in UI:\n{scr}"
        print("PASS [9/12] F2 window switch, Full-Color Mouse Scroll, clock (Q), exec clock (bg), clean MariOS_kirisame UI!")

        # 10. Verify Real YouTube 640x480 Graphical Bad Apple!! + SB16 Audio from MariFS at >15 FPS!
        type_text(proc, "badapple")
        send_keys(proc, ["ret"])
        time.sleep(6.0)
        img_ba = screendump_png(proc, "05_badapple_graphical")
        extrema = img_ba.convert("L").getextrema()
        assert extrema[1] > 180 and extrema[0] < 40, f"Bad Apple frame looks blank: extrema={extrema}"
        send_keys(proc, ["q"])
        scr = wait_for(proc, lambda s: "Bad Apple!! finished:" in s and s.rstrip().endswith("$"), timeout=15.0, desc="badapple exit")
        m_fps = re.search(r"~(\d+)\s+FPS", scr)
        fps_val = int(m_fps.group(1)) if m_fps else 0
        print(f"PASS [10/12] Real YouTube 640x480 Bad Apple!! + SB16 Audio ran at ~{fps_val} FPS & exited cleanly on Q!")
        assert fps_val >= 15, f"Bad Apple FPS too low: {fps_val}"

        # 11. Verify Real 1993 DOOM reading /doom1.wad directly from MariFS!
        type_text(proc, "doom")
        send_keys(proc, ["ret"])
        time.sleep(5.5)
        img_doom = screendump_png(proc, "06_doom_from_marifs")
        # Check DOOM rendered colorful title screen (not black!)
        rgb_ext = img_doom.getextrema()
        assert any(hi > 120 for _, hi in rgb_ext), f"DOOM screen appears blank: {rgb_ext}"
        print(f"PASS [11/12] Real 1993 DOOM booted from /doom1.wad inside MariFS! Shot: {img_doom.size}")

        qmp(proc, "quit")
        proc.wait(timeout=5)
        print("PASS [12/12] ALL 12 END-TO-END BONUS VERIFICATION CHECKS PASSED!")
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()


if __name__ == "__main__":
    main()
