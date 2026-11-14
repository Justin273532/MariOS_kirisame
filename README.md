![Credit: 朧月](mascot.jpg)

# MariOS — IF2130

An i386 teaching OS using the IF2130 edition of EXT2. The implementation through
Chapter 3 includes a higher-half kernel, 4 KiB paging, swap, and a ring-3 shell.
Chapter 4 processes, scheduling and background applications are not implemented.

## Group Members

| Nama | NIM | Kelas |
| --- | --- | --- |
| Matthew Allen Reynaldo | 13525001 | K-01 |
| Justin William | 13525042 | K-03 |

## Build and first launch

Use Linux/WSL with GNU Make, GCC with 32-bit support, GNU binutils, NASM,
genisoimage, QEMU (`qemu-system-i386` and `qemu-img`), and Python 3.
A graphical display is needed for an interactive QEMU window.

Build kernel, ISO and the separately linked user shell:

```sh
make all
```

Outputs are `bin/kernel`, `bin/OS2025.iso`, `bin/shell` and `bin/shell.elf`.
The last file retains user symbols for debugging; the OS loads the flat binary.

Create a **new** filesystem image, insert the shell, and create a separate swap image:

```sh
make disk DISK_IMAGE=bin/my-new-disk.bin
make insert-shell DISK_IMAGE=bin/my-new-disk.bin
make swap SWAP_IMAGE=bin/my-new-swap.bin
make run DISK_IMAGE=bin/my-new-disk.bin SWAP_IMAGE=bin/my-new-swap.bin
```

Image creation refuses to replace an existing path. Choose different names if
these images already exist. The filesystem image is 4 MiB; swap is 32 MiB on
the primary-slave IDE device. Filesystem sectors remain on primary master.

The shell starts at `/` and prints `/ $ `. Commands:

```text
cd directory       cd ..               cd /
ls [directory]     mkdir directory     cat file
cp file new-name   rm file             mv file-or-folder destination
find name          grep pattern file   cat file | grep pattern
```

`find` searches from root, including when the current directory is elsewhere.
Pipelines can have multiple stages, for example `cat notes | grep alpha | grep one`.
Single/double quotes keep spaces inside an argument. `cp` and `rm` operate on files;
`mv` also moves directories and updates their parent. Existing destination names
are rejected. A pipeline runs its stages sequentially through output buffers.

## Saved data and rebuilding the shell

Reuse the same images on later launches:

```sh
make run DISK_IMAGE=bin/my-new-disk.bin SWAP_IMAGE=bin/my-new-swap.bin
```

After changing user-shell source, rebuild/reinsert it explicitly before booting:

```sh
make insert-shell DISK_IMAGE=bin/my-new-disk.bin
```

This replaces the `shell` file; it does not recreate the disk. `make run` builds
source changes but does not insert user binaries automatically. Never recreate
an image containing saved data to update a program.

The initializer **formats** an image whose signature is missing or mismatched.
Matching signatures with incompatible geometry/metadata are refused. Do not
experiment with disks containing data you need to preserve. The bundled
`.kit/ch2/sample-image.bin` has an incompatible layout and is refused unchanged.
Mount checks include the fixed configuration, bitmap/free-count consistency,
reserved metadata blocks, and the root directory's `.`/`..` records. They do not
replace a full filesystem checker or provide recovery after a partial disk write.

The hosted inserter uses the same filesystem implementation:

```sh
make inserter
bin/inserter path/to/file-or-directory 1 bin/my-new-disk.bin
bin/inserter -f path/to/file 1 bin/my-new-disk.bin
```

It uses the input's basename, recursively inserts directories, and verifies file
contents. Parent inode **1** is root. `-f` explicitly replaces existing files or
merges existing directories. Invalid input, failed filesystem operations and refused mounts
do not write the in-memory working copy back to the image. This is not a
power-loss atomicity guarantee for the host write or filesystem operations.

Without a valid `shell` executable, production boot retains the Chapter 1
keyboard echo fallback: Enter, Backspace, 80-column wrap, no scrolling.
The Chapter 3 shell terminal scrolls and uses the keyboard event FIFO.

## Memory and debugging

Paging uses two levels, 4 KiB frames, kernel at `0xC0000000`,
supervisor mappings, and removal of the bootstrap identity mapping. RAM is read
from Multiboot and capped at 128 MiB. The kernel reserves its first 4 MiB;
8 MiB is the smallest tested guest configuration. To exercise swap interactively:

```sh
make run DISK_IMAGE=bin/my-new-disk.bin SWAP_IMAGE=bin/my-new-swap.bin QEMU_MEMORY=8M
```

Swap uses FIFO page replacement and CR2/error-code page-fault recovery. An
unallocated page and a swapped-out page have distinct states. Kernel mappings
and page tables remain resident. Swap bookkeeping is recreated at boot.
Without a swap device, allocations are limited to available RAM.

The user executable is a **headerless flat binary**. Its first byte is `_start`, linked at `0x00400000`; the kernel
loads the raw file there and enters that address. `bin/shell.elf` contains debug
symbols only and is not the file inserted into the filesystem.

With no header to describe BSS, the M3 loader maps a fixed, zeroed 16 MiB user
window, plus a separate 64 KiB stack, in 4 KiB pages. The shell's three buffers
need about 12 MiB. The resulting budget is 4096 image pages plus 16 stack pages;
allocation APIs take **bytes** where documented, not counts from the old M4 kit.
The executable file itself remains limited to 1 MiB. New frames, including BSS,
are zeroed before user entry. A raw binary does not carry a magic, entry field,
or runtime size metadata. Kernel and user code compile separately without a
host libc.

After updating from the former 16-byte-header format, rebuild/reinsert `shell`
with `make insert-shell DISK_IMAGE=...` while QEMU is closed. Keep the existing
disk; it does not need to be recreated.

`int 0x30` works when EAX selects a service, EBX/ECX/EDX carry arguments.
The filesystem services support return-code pointer and also return
status in EAX. Additional services provide directory enumeration, lookup, move,
and memory statistics. User pointers are validated before filesystem or I/O use.
Kernel-origin `int 0x30` retains the baseline regression counter.

```sh
make debug DISK_IMAGE=bin/my-new-disk.bin SWAP_IMAGE=bin/my-new-swap.bin
```

QEMU starts paused (`-S`) with GDB on port 1234. Kernel symbols are in `bin/kernel`;
user symbols are in `bin/shell.elf`. The VS Code Kernel launch configuration loads
both kernel and shell symbols. Its Build OS
task builds both binaries, and the Inserter configuration uses root inode 1.
VS Code waits for the launcher's `QEMU debugger ready` message, emitted after a
QMP handshake with the paused guest. Stopping debugging requests shutdown of
that launcher's guest; it does not terminate other QEMU processes. The session
control file is `bin/debug-qemu.json`. A second launch refuses an existing
session. After an uncatchable launcher termination, remove a stale control file
only after checking that its old debugger guest has exited.

The TSS points to the full 2 MiB kernel stack. M3 can reuse
the boot stack because entering user mode permanently leaves the boot call chain.
Syscalls and page faults therefore retain that stack capacity.

The current Chapter 3 kernel owns one user address space. The current-directory
helper reads active CR3, while mapping/cleanup reject foreign directories to
avoid mixing the global M3 page/swap state. Before implementing M4, directory
creation/switch/destruction and page/swap ownership must become per process;
the old kit's eight-frame process limit must also be adapted to 4 KiB pages and
the actual image/stack size. Service 10 is kept available for the
`exit` example; M3 returns -1 for that unimplemented service. Move and memory
statistics use services 11 and 12. No scheduler or process lifecycle is added.

## Verification

```sh
make test-baseline # GDT/TSS/IDT/IRET, VGA, decoder and real keyboard IRQ1
make test-host     # Actual filesystem, ASan/UBSan and independent image checks
make test-disk     # ATA transfers, capacity, errors and restart persistence
make test-fs       # QEMU filesystem CRUD, indirect blocks, reuse and restart
make test-boot     # Production echo fallback, mount/reboot, image preservation
make test-paging   # 8 MiB RAM: 4 KiB mappings, swap, exact bytes and reclamation
make test-inserter # Hosted file/directory insertion, replacement, refused writes
make test-user     # Production ring 3, protection, shell commands/pipelines/reboot
make test-tools    # Image creation and clean preservation in disposable output
make test-repro    # Standalone inserter/tools targets from fresh source-only copies
make test-memory   # Compile-time 8/9 MiB caps, RAM 8/16 MiB, swap/fallback
make test-debug    # Debugger readiness/cleanup; another QEMU stays usable
make test          # All suites above
```

Every disk test creates disposable images under `bin/tests/`. Runners retain
commands, logs, QMP evidence and results. Source manifests hash the exact local
files without invoking Git, so all local source changes are represented too.
Only source/build files are required; local instruction documents are not read.
A retained report only proves the source manifest and binaries used in that run.
Host tests enable ASan and UBSan; LeakSanitizer is disabled for the ptrace-based
environment. `make clean` preserves disk images and test evidence.
Tests are organized under `tests/kernel/`, `tests/host/` and `tests/user/`.
The user suite also boots an independently assembled headerless program, checks
zero BSS and swap under 8 MiB RAM, and tests empty/oversized executable rejection.
The standalone reproducibility suite starts with no `bin` directory.
The memory suite also checks a non-multiple-of-four memory cap, and the user
probe reads/writes/verifies/deletes 1.5 MiB through real syscalls under swap.
