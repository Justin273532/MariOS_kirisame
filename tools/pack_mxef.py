#!/usr/bin/env python3
"""Pack a linked 32-bit ELF into MariOS Simple Executable Format (MXEF) with aligned
.text (RX), .rodata (R), .data (RW), and .bss (RW NOBITS) sections."""
import struct
import sys
from pathlib import Path

MXEF_MAGIC = 0x4645584D
MXEF_VERSION = 1
MXEF_FLAG_READ = 1 << 0
MXEF_FLAG_WRITE = 1 << 1
MXEF_FLAG_EXEC = 1 << 2
MXEF_FLAG_NOBITS = 1 << 3
FILE_ALIGN = 0x800  # 2 KiB file section alignment (vaddr is 4 KiB page-aligned!)


def align_up(val: int, align: int) -> int:
    return (val + align - 1) & ~(align - 1)


def pack_elf_to_mxef(elf_path: Path, out_path: Path) -> None:
    """Convert a 32-bit little-endian ELF executable into MariOS MXEF format.

    Extracts page-aligned `.text` (RX), `.rodata` (R), `.data` (RW), and `.bss`
    (RW NOBITS) sections, packs file-backed payloads on 2 KiB boundaries, and
    writes the 144-byte MXEF header so the kernel can enforce hardware R/O pages.
    """
    data = elf_path.read_bytes()
    if data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise SystemExit(f"Not a 32-bit little-endian ELF: {elf_path}")

    e_entry, e_phoff, e_shoff = struct.unpack_from("<III", data, 24)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from("<HHH", data, 46)

    shstr_off, shstr_size = struct.unpack_from("<II", data, e_shoff + e_shstrndx * e_shentsize + 16)
    shstr = data[shstr_off : shstr_off + shstr_size]

    def read_cstr(off: int) -> str:
        end = shstr.index(0, off)
        return shstr[off:end].decode("ascii", errors="replace")

    want = {
        ".text":   MXEF_FLAG_READ | MXEF_FLAG_EXEC,
        ".rodata": MXEF_FLAG_READ,
        ".data":   MXEF_FLAG_READ | MXEF_FLAG_WRITE,
        ".bss":    MXEF_FLAG_READ | MXEF_FLAG_WRITE | MXEF_FLAG_NOBITS,
    }
    found = {}
    for i in range(e_shnum):
        base = e_shoff + i * e_shentsize
        sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size = struct.unpack_from("<IIIIII", data, base)
        name = read_cstr(sh_name)
        if name in want and sh_size > 0 and sh_addr != 0:
            found[name] = (sh_addr, sh_offset, sh_size, want[name])

    if ".text" not in found:
        raise SystemExit(f"ELF missing .text section: {elf_path}")

    sections = []
    payload = bytearray()
    cur_file_off = FILE_ALIGN  # Header sits in first 2 KiB block
    image_base = 0xFFFFFFFF
    image_end = 0

    for sec_name in (".text", ".rodata", ".data", ".bss"):
        if sec_name not in found:
            continue
        vaddr, sh_offset, sh_size, flags = found[sec_name]
        if vaddr & 0xFFF:
            raise SystemExit(f"Section {sec_name} vaddr {vaddr:#x} not 4 KiB aligned in {elf_path}")
        mem_size = align_up(sh_size, 0x1000)
        image_base = min(image_base, vaddr)
        image_end = max(image_end, vaddr + mem_size)
        if flags & MXEF_FLAG_NOBITS:
            sections.append((sec_name, vaddr, 0, 0, mem_size, flags))
        else:
            pad_needed = cur_file_off - (FILE_ALIGN + len(payload))
            if pad_needed > 0:
                payload.extend(b"\x00" * pad_needed)
            raw = data[sh_offset : sh_offset + sh_size]
            sections.append((sec_name, vaddr, cur_file_off, sh_size, mem_size, flags))
            payload.extend(raw)
            cur_file_off = align_up(cur_file_off + sh_size, FILE_ALIGN)

    header = bytearray(struct.pack(
        "<8I",
        MXEF_MAGIC, MXEF_VERSION, e_entry, len(sections),
        image_base, image_end, 0, 0,
    ))
    for i in range(4):
        if i < len(sections):
            nm, vaddr, foff, fsz, msz, flg = sections[i]
            nm_b = nm.encode("ascii")[:8].ljust(8, b"\x00")
            header.extend(struct.pack("<8s5I", nm_b, vaddr, foff, fsz, msz, flg))
        else:
            header.extend(b"\x00" * 28)

    assert len(header) == 32 + 4 * 28
    out = bytearray(FILE_ALIGN)
    out[: len(header)] = header
    out.extend(payload)
    out_path.write_bytes(bytes(out))


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("Usage: pack_mxef.py <input.elf> <output.mxef>")
    pack_elf_to_mxef(Path(sys.argv[1]), Path(sys.argv[2]))
