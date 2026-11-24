#!/usr/bin/env python3
"""Read-only independent checker for the documented IF2130 implementation layout.

This intentionally does not import implementation code or use its accessors. It is
not a generic EXT2 checker and must reject the incompatible historical kit image.
"""

import argparse
import json
from pathlib import Path
import struct
import sys


BLOCK = 512
GROUPS = 8
BLOCKS_PER_GROUP = 1024
INODES_PER_GROUP = 112
INODE_SIZE = 70
SUPER = struct.Struct("<10IHBB")
BGD = struct.Struct("<IIIHHHHIII")
INODE = struct.Struct("<HII15I")
DIRENT = struct.Struct("<IHHB")
SIGNATURE_PREFIX = (b"Course          Designed by     Lab Sister ITB  "
                    b"Made with <3    -----------2025\n")
SIGNATURE = SIGNATURE_PREFIX + bytes(BLOCK - len(SIGNATURE_PREFIX) - 2) + b"Ok"


class InvalidImage(ValueError):
    pass


def require(condition, message):
    if not condition:
        raise InvalidImage(message)


def pattern(size, salt):
    result = bytearray(size)
    state = salt | 1
    for index in range(size):
        state ^= (state << 13) & 0xFFFFFFFF
        state ^= state >> 17
        state ^= (state << 5) & 0xFFFFFFFF
        result[index] = (state ^ index) & 255
    return bytes(result)


class Image:
    def __init__(self, path):
        self.path = path
        self.data = path.read_bytes()
        require(len(self.data) == 4194304, "image must contain exactly 4 MiB")
        self.super = SUPER.unpack_from(self.data, BLOCK)
        self.groups = [BGD.unpack_from(self.data, 2 * BLOCK + i * BGD.size)
                       for i in range(GROUPS)]
        self.allocated_blocks = set()
        self.allocated_inodes = set()
        self.owners = {}
        self.visited = set()
        self.directory_counts = [0] * GROUPS
        self.files = {}
        self.directories = set()

    def block(self, number):
        require(0 <= number < 8192, f"block {number} outside disk")
        return self.data[number * BLOCK:(number + 1) * BLOCK]

    def inode(self, number):
        require(1 <= number <= 896, f"inode {number} outside inode tables")
        group, local = divmod(number - 1, INODES_PER_GROUP)
        table = self.groups[group][2]
        offset = (table + local // 7) * BLOCK + (local % 7) * INODE_SIZE
        return INODE.unpack_from(self.data, offset)

    def claim(self, number, owner):
        require(number in self.allocated_blocks,
                f"{owner} references unallocated block {number}")
        require(number not in self.owners,
                f"block {number} cross-linked: {self.owners.get(number)} / {owner}")
        self.owners[number] = owner

    def initialize_metadata(self):
        require(self.super[0] == 896, f"wrong inode total: {self.super[0]}")
        require(self.super[1] == 8192, f"wrong block total: {self.super[1]}")
        require(self.super[2] == 0, "unexpected reserved-superuser block count")
        require(self.super[5] == 1 and self.super[6] == 1,
                "wrong superblock or first-inode location")
        require(self.super[7] == 1024, f"wrong blocks/group: {self.super[7]}")
        require(self.super[8] == 1024, f"wrong fragments/group: {self.super[8]}")
        require(self.super[9] == 112, f"wrong inodes/group: {self.super[9]}")
        require(self.super[10] == 0xEF53, "superblock magic is not 0xEF53")
        require(self.super[11:] == (1, 1), "unexpected preallocation policy")
        require(self.data[:BLOCK] == SIGNATURE, "wrong 512-byte implementation signature")
        free_blocks = free_inodes = 0
        for group, descriptor in enumerate(self.groups):
            base = group * BLOCKS_PER_GROUP
            expected = (3, 4, 5) if group == 0 else (base, base + 1, base + 2)
            require(descriptor[:3] == expected,
                    f"group {group}: metadata addresses {descriptor[:3]} != {expected}")
            block_bitmap = self.block(descriptor[0])
            inode_bitmap = self.block(descriptor[1])
            group_blocks = {base + bit for bit in range(BLOCKS_PER_GROUP)
                            if block_bitmap[bit // 8] & (1 << (bit % 8))}
            group_inodes = {group * INODES_PER_GROUP + bit + 1
                            for bit in range(INODES_PER_GROUP)
                            if inode_bitmap[bit // 8] & (1 << (bit % 8))}
            require(descriptor[3] == BLOCKS_PER_GROUP - len(group_blocks),
                    f"group {group}: free block count does not match bitmap")
            require(descriptor[4] == INODES_PER_GROUP - len(group_inodes),
                    f"group {group}: free inode count does not match bitmap")
            self.allocated_blocks.update(group_blocks)
            self.allocated_inodes.update(group_inodes)
            free_blocks += descriptor[3]
            free_inodes += descriptor[4]
        require(free_blocks == self.super[3], "superblock free block count mismatch")
        require(free_inodes == self.super[4], "superblock free inode count mismatch")
        for group in range(GROUPS):
            start = group * BLOCKS_PER_GROUP
            length = 21 if group == 0 else 18
            for number in range(start, start + length):
                self.claim(number, f"reserved metadata group {group}")
        require(1 in self.allocated_inodes, "root inode is unallocated")

    def inode_blocks(self, number, node):
        size, recorded_blocks, pointers = node[1], node[2], node[3:]
        count = (size + BLOCK - 1) // BLOCK
        require(count <= 8192, f"inode {number}: impossible data size")
        result = []
        metadata = 0

        def data_pointer(block_number):
            self.claim(block_number, f"inode {number} data[{len(result)}]")
            result.append(block_number)

        def pointer_block(block_number, label):
            nonlocal metadata
            self.claim(block_number, f"inode {number} {label}")
            metadata += 1
            return struct.unpack("<128I", self.block(block_number))

        direct = min(12, count)
        for index in range(direct):
            data_pointer(pointers[index])
        require(all(value == 0 for value in pointers[direct:12]),
                f"inode {number}: unused direct pointer is nonzero")
        remaining = count - direct
        if remaining:
            values = pointer_block(pointers[12], "single pointer block")
            used = min(128, remaining)
            for value in values[:used]:
                data_pointer(value)
            require(not any(values[used:]),
                    f"inode {number}: unused single pointer is nonzero")
            remaining -= used
        else:
            require(pointers[12] == 0, f"inode {number}: unused single block")
        if remaining:
            outer = pointer_block(pointers[13], "double pointer block")
            used_outer = (remaining + 127) // 128
            for index in range(used_outer):
                inner = pointer_block(outer[index], f"double child {index}")
                used = min(128, remaining)
                for value in inner[:used]:
                    data_pointer(value)
                require(not any(inner[used:]),
                        f"inode {number}: unused double child pointer is nonzero")
                remaining -= used
            require(not any(outer[used_outer:]),
                    f"inode {number}: unused double pointer is nonzero")
        else:
            require(pointers[13] == 0, f"inode {number}: unused double block")
        require(pointers[14] == 0, f"inode {number}: unsupported triple block")
        require(recorded_blocks == count + metadata,
                f"inode {number}: i_blocks={recorded_blocks}, expected {count + metadata}")
        return result

    def directory_entries(self, number, blocks):
        entries = []
        names = set()
        for block_number in blocks:
            data = self.block(block_number)
            offset = 0
            while offset < BLOCK:
                require(BLOCK - offset >= DIRENT.size,
                        f"directory {number}: truncated entry header")
                inode, length, name_length, kind = DIRENT.unpack_from(data, offset)
                if block_number == blocks[0] and offset in (0, 12):
                    require(inode != 0 and length == 12,
                            f"directory {number}: special-entry record changed")
                require(length >= 12 and length % 4 == 0 and offset + length <= BLOCK,
                        f"directory {number}: invalid rec_len {length} at {block_number}:{offset}")
                require(name_length <= length - DIRENT.size,
                        f"directory {number}: name extends past record")
                if inode:
                    name = data[offset + 9:offset + 9 + name_length]
                    require(name and b"/" not in name and b"\x00" not in name,
                            f"directory {number}: invalid name {name!r}")
                    require(len(name) <= 255, f"directory {number}: oversized name")
                    require(name not in names, f"directory {number}: duplicate {name!r}")
                    require(inode in self.allocated_inodes,
                            f"directory {number}: reference to unallocated inode {inode}")
                    require(kind in (1, 2), f"directory {number}: invalid file type {kind}")
                    names.add(name)
                    entries.append((name, inode, kind))
                offset += length
        return entries

    def visit(self, number, parent, path):
        require(number not in self.visited, f"inode {number}: cycle/hard link at {path}")
        self.visited.add(number)
        node = self.inode(number)
        mode = node[0] & 0xF000
        require(mode in (0x4000, 0x8000), f"inode {number}: invalid mode {node[0]:#x}")
        blocks = self.inode_blocks(number, node)
        if mode == 0x8000:
            data = b"".join(self.block(value) for value in blocks)
            require(not any(data[node[1]:]), f"inode {number}: nonzero final-block slack")
            self.files[path] = data[:node[1]]
            return
        self.directories.add(path)
        self.directory_counts[(number - 1) // INODES_PER_GROUP] += 1
        require(node[1] > 0 and node[1] % BLOCK == 0,
                f"directory {number}: size is not a positive full block count")
        entries = self.directory_entries(number, blocks)
        require(len(entries) >= 2 and entries[0] == (b".", number, 2)
                and entries[1] == (b"..", parent, 2),
                f"directory {number}: incorrect leading . and ..")
        for name, child, kind in entries[2:]:
            require(name not in (b".", b".."), f"directory {number}: repeated special entry")
            child_mode = self.inode(child)[0] & 0xF000
            require((kind == 2 and child_mode == 0x4000) or
                    (kind == 1 and child_mode == 0x8000),
                    f"directory {number}: entry type mismatches inode {child}")
            child_path = path.rstrip("/") + "/" + name.decode("utf-8", "surrogateescape")
            self.visit(child, number, child_path)

    def check(self):
        self.initialize_metadata()
        require(self.inode(1)[0] & 0xF000 == 0x4000, "root is not a directory")
        self.visit(1, 1, "/")
        require(self.visited == self.allocated_inodes,
                f"unreachable allocated inodes: {sorted(self.allocated_inodes - self.visited)}")
        require(set(self.owners) == self.allocated_blocks,
                f"unowned allocated blocks: {sorted(self.allocated_blocks - set(self.owners))}")
        for group, count in enumerate(self.directory_counts):
            require(count == self.groups[group][5],
                    f"group {group}: directory count {self.groups[group][5]} != {count}")
        return {
            "image": str(self.path), "files": len(self.files),
            "directories": len(self.directories), "used_blocks": len(self.owners),
            "free_blocks": self.super[3], "free_inodes": self.super[4],
        }

    def check_host_fixture(self):
        kind = self.path.stem
        expected = {}
        if kind in ("fresh", "deleted", "directory-growth-deleted", "directory-double-deleted"):
            require(self.directories == {"/"}, f"{kind}: unexpected directories")
        elif kind == "nested":
            payload = bytes([0, 1, 2, 255, 128, 0, 42])
            expected = {"/file": payload, "/dir/nested/bytes": payload}
            require(self.directories == {"/", "/dir", "/dir/nested"},
                    "nested: wrong directory tree")
        elif kind == "empty-file":
            expected = {"/file": bytes([0, 1, 2, 255, 128, 0, 42]),
                        "/dir/nested/bytes": bytes([0, 1, 2, 255, 128, 0, 42]),
                        "/empty": b""}
            require(self.directories == {"/", "/dir", "/dir/nested"},
                    "empty-file: wrong directory tree")
        elif kind == "moves":
            payload = bytes([0, 1, 2, 255, 128, 0, 42])
            expected = {"/A/taken": payload, "/B/moved/renamed": payload}
            require(self.directories == {"/", "/A", "/B", "/B/moved"},
                    "moves: wrong tree after directory relocation")
        elif kind == "boundaries":
            sizes = [1, 511, 512, 513, 1023, 1024, 1025, 2047, 2048, 2049,
                     6143, 6144, 6145, 71679, 71680, 71681, 150001]
            expected = {f"/size-{size}": pattern(size, index + 123)
                        for index, size in enumerate(sizes)}
        elif kind == "fragmented":
            payload = pattern(1536, 2026)
            expected = {"/a": payload, "/c": payload,
                        "/d": payload[:1024], "/e": payload[:1024]}
        elif kind == "directory-growth":
            expected = {f"/many/child-{index:03d}-long-record-name": b"\xcc"
                        for index in range(180) if index % 3}
        elif kind == "directory-double":
            expected = {f"/double/{index:03d}-" + "x" * 251: b"\xe3"
                        for index in range(150)}
        elif kind in ("inode-exhausted", "inode-reused"):
            expected = {f"/inode-{index:03d}": b"B" for index in range(895)}
            if kind == "inode-reused":
                del expected["/inode-442"]
                expected["/inode-reused"] = b"B"
        elif kind in ("block-exhausted", "block-reused"):
            large_name = "/large" if kind == "block-exhausted" else "/large-again"
            expected[large_name] = pattern(4194304 - 131072, 0xBAFF)
            for name in self.files:
                if name != large_name:
                    require(name.startswith("/fill-") or name == "/reused",
                            f"{kind}: unexpected file {name}")
                    expected[name] = b"B"
        else:
            raise InvalidImage(f"no independent expected-content fixture for {kind}")
        require(self.files.keys() == expected.keys(), f"{kind}: file-name set mismatch")
        for name, content in expected.items():
            require(self.files[name] == content, f"{kind}: byte mismatch in {name}")

    def check_qemu_fixture(self):
        sizes = [511, 512, 513, 6144, 6145, 71680, 71681, 1, 2047, 2048, 2049]
        expected = {f"/f{size}": (size, seed)
                    for seed, size in enumerate(sizes, 1)}
        expected.update({"/dir/inner/child": (513, 19), "/dir/child": (513, 20),
                         "/reuseB": (513, 23), "/persist": (37, 29)})
        require(self.directories == {"/", "/dir", "/dir/inner"},
                "QEMU: unexpected directory tree")
        require(self.files.keys() == expected.keys(), "QEMU: unexpected file set")
        for name, (size, seed) in expected.items():
            data = bytes((i * 17 + seed * 29 + (i >> 9)) & 255 for i in range(size))
            require(self.files[name] == data, f"QEMU: byte mismatch in {name}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host-fixtures", action="store_true",
                        help="also independently reconstruct hosted test file bytes")
    parser.add_argument("--qemu-fixture", action="store_true",
                        help="also reconstruct kernel test bytes and expected tree")
    parser.add_argument("images", nargs="+", type=Path)
    args = parser.parse_args()
    failures = 0
    for path in args.images:
        try:
            checker = Image(path)
            result = checker.check()
            if args.host_fixtures:
                checker.check_host_fixture()
                result["expected_contents"] = "PASS"
            if args.qemu_fixture:
                checker.check_qemu_fixture()
                result["expected_contents"] = "PASS"
            result["result"] = "PASS"
            print(json.dumps(result, sort_keys=True))
        except (OSError, InvalidImage, struct.error) as error:
            failures += 1
            print(json.dumps({"image": str(path), "result": "FAIL", "error": str(error)}),
                  file=sys.stderr)
    return 1 if failures else 0


if __name__ == "__main__":
    raise SystemExit(main())
