![Credit: 朧月](mascot.jpg)

# MariOS — IF2130

An i386 teaching OS using the IF2130 edition of EXT2. The implementation includes
a higher-half kernel, 4 KiB paging, swap, a ring-3 shell, processes, round-robin
scheduling, and a user-mode CMOS clock.

## Group Members

| Nama | NIM | Kelas |
| --- | --- | --- |
| Matthew Allen Reynaldo | 13525001 | K-01 |
| Justin William | 13525042 | K-03 |

## Build and first launch

Use Linux/WSL with GNU Make, GCC with 32-bit support, GNU binutils, NASM,
genisoimage, QEMU (`qemu-system-i386` and `qemu-img`), and Python 3.
A graphical display is needed for an interactive QEMU window.

Build kernel, ISO and the separately linked user programs:

```sh
make all
```

Outputs include `bin/kernel`, `bin/OS2025.iso`, `bin/shell`, and `bin/clock`.
The `.elf` user files retain symbols for debugging; the OS loads their flat binaries.

Create a **new** filesystem image, insert both user programs, and create a separate swap image:

```sh
make disk DISK_IMAGE=bin/my-new-disk.bin
make insert-shell DISK_IMAGE=bin/my-new-disk.bin
make insert-clock DISK_IMAGE=bin/my-new-disk.bin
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
exec program       ps                  kill pid
```

Run `exec clock` to start the background clock in the top-right corner.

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

After changing user-program source, rebuild and reinsert the affected programs before booting:

```sh
make insert-shell DISK_IMAGE=bin/my-new-disk.bin
make insert-clock DISK_IMAGE=bin/my-new-disk.bin
```

These targets replace their respective files; they do not recreate the disk.
`make run` builds source changes but does not insert user binaries automatically.
Never recreate an image containing saved data to update a program.

The initializer **formats** an image whose signature is missing or mismatched.
Matching signatures with incompatible geometry/metadata are refused. Do not
experiment with disks containing data you need to preserve. The bundled
`.kit/ch2/sample-image.bin` has an incompatible layout and is refused unchanged.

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

The user executable starts at `0x00400000`, with a separate 64 KiB stack and a
small header declaring entry, file size and memory extent. File size is limited
to 1 MiB and total user-image memory to 16 MiB. This header adapts to flat
binary example to explicit BSS allocation and the active filesystem's buffer
contract. Kernel and user code compile separately without a host libc.

`int 0x30` works when EAX selects a service, EBX/ECX/EDX carry arguments.
The filesystem services support return-code pointer and also return
status in EAX. Additional services provide directory enumeration, lookup, move,
and memory statistics. User pointers are validated before filesystem or I/O use.
Kernel-origin `int 0x30` retains the baseline regression counter.

```sh
make debug DISK_IMAGE=bin/my-new-disk.bin SWAP_IMAGE=bin/my-new-swap.bin
```

QEMU starts paused (`-S`) with GDB on port 1234. Kernel symbols are in `bin/kernel`;
user symbols are in `bin/shell.elf` and `bin/clock.elf`. User processes have
separate address spaces and are scheduled round-robin on timer interrupts.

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
make test-clock    # CMOS display updates, process termination and relaunch
make test-tools    # Image creation and clean preservation in disposable output
make test          # All suites above
```

Every disk test creates disposable images under `bin/tests/`. Runners retain
commands, logs, QMP evidence and results. Source manifests hash the exact local
files without invoking Git, so uncommitted/untracked code is represented too.
A retained report only proves the source manifest and binaries used in that run.
Host tests enable ASan and UBSan; LeakSanitizer is disabled for the ptrace-based
environment. `make clean` preserves disk images and test evidence.
See [tests/README.md](tests/README.md) for layout and coverage.
