![Credit: 朧月](mascot.jpg)

# MariOS — IF2130

An i386 teaching kernel using the IF2130 edition of EXT2.

Contents: [Run](#run) · [Features](#features) · [Verification](#verification) · [Filesystem format](#filesystem-format)

## Group Members

| Nama | NIM | Kelas |
| --- | --- | --- |
| Matthew Allen Reynaldo | 13525001 | K-01 |
| Justin William | 13525042 | K-03 |

## Run

### Requirements

Use a Linux development environment with a graphical display for the QEMU
window. Install GNU Make, GCC with 32-bit compilation support, GNU binutils
(`ld`), GDB, NASM, genisoimage, QEMU (`qemu-system-i386` and `qemu-img`), and Python 3.
Python is needed to create the disk image as well as to run tests.

### First launch

Run these commands in your host computer's terminal.

1. Open the project folder containing `Makefile`. Replace the example path with
   the location of your copy:

   ```sh
   cd /path/to/MariOS_kirisame
   ```

2. Build the kernel and bootable CD image:

   ```sh
   make all
   ```

   This produces `bin/kernel` and `bin/OS2025.iso`.

3. Create a **new** 4 MiB virtual disk for your saved files. Do this only once
   for each new disk:

   ```sh
   make disk DISK_IMAGE=bin/storage.bin
   ```

   If that filename already exists, choose another filename for a fresh disk.
   The command refuses to overwrite existing images.

4. Start the OS in QEMU using that disk:

   ```sh
   make run DISK_IMAGE=bin/storage.bin
   ```

   After GRUB hands control to the kernel, click the QEMU display and type.
   The kernel uses the character echo interface from Book section 1.3.3 (page
   60), with Enter/Backspace processing in the kernel. Enter starts a new line; Backspace erases a character on the current
   line and cannot erase earlier lines. Text wraps at 80 columns; output beyond
   the 25-row display is not scrolled. Shift/Caps Lock handling comes from the
   keyboard driver.

   This is the keyboard/framebuffer input example through Milestone 2. Commands
   are not executed; the shell is covered in Book chapter 3. There are no
   custom menus.

### Launch again with your saved disk

From the project folder, run only:

```sh
make run DISK_IMAGE=bin/storage.bin
```

`make run` rebuilds changed source files automatically. It uses the existing disk;
you do not need to run `make disk` again. Use the same `DISK_IMAGE` path each time.
The filesystem formats any disk whose signature is missing or mismatched.
Do not point it at a disk containing data you need to preserve.
Build and clean targets preserve disk images.

### Troubleshooting and debugging

- **Command not found:** install the missing tool from the requirements above.
- **Missing disk image:** create a new image with `make disk`, or pass the path to
  an existing image using `DISK_IMAGE=...`.
- **QEMU cannot open a display:** run from a graphical desktop, or configure
  graphical application support in your Linux/WSL environment.
- **Filesystem initialization:** use a fresh disk created by `make disk` or a disk
  previously initialized by this filesystem version. A missing or mismatched
  signature triggers formatting and destroys the disk's previous contents;
  matching signatures with invalid metadata are refused without formatting.
- **Paused at startup:** use `make run` for normal use. `make debug` deliberately
  waits for a debugger before running the OS.

For debugging, run `make debug DISK_IMAGE=bin/storage.bin`. This starts QEMU
paused with a GDB server on port 1234; kernel symbols are in `bin/kernel`.
Alternatively, F5 builds and starts the QEMU debug server for `bin/storage.bin`.
Stop a manually started QEMU before using F5, since both use port 1234.
For another disk, change `debugServerArgs` in `.vscode/launch.json`.

## Features

- Book-style kernel initialization: GDT, PIC/IDT, keyboard and filesystem,
  followed by the keyboard echo loop from Book section 1.3.3. No custom menus.
- Explicit null, kernel-code and kernel-data GDT descriptors (Book section 0.3.2).
- Protected-mode boot, 2 MiB kernel stack, interrupts and VGA framebuffer driver.
- Keyboard event queue, modifiers and special-key decoding alongside the Book's
  character-buffer interface.
- Blocking ATA PIO sector transfers using the listing in Book section 2.1.
- Persistent filesystem creation, nested directories, file reads/writes/deletion,
  first-fit allocation, direct/single/double-indirect blocks, and storage reclamation.

`kernel_setup()` is the C entry point specified in Book section 0.2.1. The GDT
initializers fill the Book's TODOs using the values in its section 0.3.2 table.
`initialize_idt()` enables interrupts after loading IDTR, as in section 1.2.4.
Existing test builds still invoke the regression harness; that hook is absent
from the normal kernel's compiled code.

## Verification

```sh
make test          # Complete suite, using new disposable images
make test-disk     # Book LBA17 example, valid transfers, guards and persistence
make test-baseline # GDT/IDT, interrupts, VGA, keyboard decoder and QEMU input
make test-host     # ASan/UBSan filesystem tests and independent image checks
make test-fs       # Filesystem operations and persistence in QEMU
make test-boot     # Production input, remount, signature-based initialization
```

Evidence is retained under `bin/tests/`. Host tests cover allocation exhaustion, directory growth, indirect boundaries,
signature-based initialization, documented CRUD error codes, and exact contents.
The host suite links the kernel memory helpers with sanitizers. The Book disk
interface has no device-error return channel; fault-injection/rollback guarantees
are not claimed or tested.
LeakSanitizer is disabled for the ptrace-based test environment; ASan and UBSan
remain enabled.

## Filesystem format

This implementation uses the kit structs with 512-byte blocks, eight block
groups, packed 70-byte inodes, and 9-byte directory headers. It is not a Linux
EXT2 image. Following the kit contract, `write` creates a directory when
`buffer_size == 0` and a regular file otherwise; it ignores `is_directory`.
Empty regular files are not created by this interface. `delete` uses
`is_directory` to select the target type.
`read_directory` returns the directory inode. A missing or mismatched signature
causes the 4 MiB disk to be formatted. This is destructive: the filesystem does
not preserve or migrate other disk formats. If the signature matches but the
metadata is invalid or incompatible, initialization fails without formatting.

The bundled `.kit/ch2/sample-image.bin` has SHA-256
`a24cb83c234b6f51944b2fe70185a445ead6e8f45ac6101398eee40ff20e48cb`.
It uses a layout incompatible with this implementation despite having the same
signature, so it is refused without modification. The boot test verifies this
behavior on a disposable copy.

Metadata is persisted, but there is no journal or power-loss atomicity guarantee.

## Book scope and verification map

The target is Chapters 0–2 (Milestone 2). Paging, user mode, inserter, shell,
processes and scheduling are not added to the production build. Original `.kit`
files remain reference templates, including the later chapters.

See [the per-file Book mapping and verification report](docs/milestone2-book-alignment.md)
for the branch baseline, exact contracts, reference inconsistencies and test evidence.
The PDF contains TODOs and implementation choices; this project does not claim
that every source line is a verbatim listing from the PDF.
