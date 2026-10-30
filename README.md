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
(`ld`), NASM, genisoimage, QEMU (`qemu-system-i386` and `qemu-img`), and Python 3.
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
   make disk DISK_IMAGE=bin/my-new-disk.bin
   ```

   If that filename already exists, reuse it in the next step or choose another
   filename for a fresh disk. The command refuses to overwrite existing images.

4. Start the OS in QEMU using that disk:

   ```sh
   make run DISK_IMAGE=bin/my-new-disk.bin
   ```

   After GRUB hands control to the kernel, click the QEMU display and type.
   The kernel echoes characters using the loop from Book section 1.3.3 (page 60).
   Enter advances to the next line; Backspace erases the current input without
   erasing earlier submitted lines. Text wraps at 80 columns and scrolls when
   the 25-row display fills. Existing Shift/Caps Lock handling comes from the
   unchanged keyboard driver.

   This is the keyboard/framebuffer input example through Milestone 2, with
   line and screen-boundary handling in the kernel. Commands are not executed;
   the shell is covered in Book chapter 3. There are no custom menus.

### Launch again with your saved disk

From the project folder, run only:

```sh
make run DISK_IMAGE=bin/my-new-disk.bin
```

`make run` rebuilds changed source files automatically. It uses the existing disk;
you do not need to run `make disk` again. Use the same `DISK_IMAGE` path each time.
Build and clean targets preserve disk images.

### Troubleshooting and debugging

- **Command not found:** install the missing tool from the requirements above.
- **Missing disk image:** create a new image with `make disk`, or pass the path to
  an existing image using `DISK_IMAGE=...`.
- **QEMU cannot open a display:** run from a graphical desktop, or configure
  graphical application support in your Linux/WSL environment.
- **Filesystem initialization:** use a fresh disk created by `make disk` or a disk
  previously initialized by MariOS. The kernel no longer displays a storage-status
  message. See [Filesystem format](#filesystem-format) for the sample-image limitation.
- **Paused at startup:** use `make run` for normal use. `make debug` deliberately
  waits for a debugger before running the OS.

For debugging, run `make debug DISK_IMAGE=bin/my-new-disk.bin`. This starts QEMU
paused with a GDB server on port 1234; kernel symbols are in `bin/kernel`.

## Features

- Book-style kernel initialization: GDT, PIC/IDT, keyboard and filesystem,
  followed by the keyboard echo loop from Book section 1.3.3. No custom menus.
- Explicit null, kernel-code and kernel-data GDT descriptors (Book section 0.3.2).
- Protected-mode boot, 2 MiB kernel stack, interrupts and VGA framebuffer driver.
- Keyboard event queue, modifiers and special-key decoding; unchanged by this refactor.
- ATA PIO sector transfers with bounded polling, multi-sector I/O, and error handling.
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
make test-disk     # Actual ATA transfers, errors, guards, restart persistence
make test-baseline # GDT/IDT, interrupts, VGA, keyboard decoder and QEMU input
make test-host     # ASan/UBSan filesystem tests and independent image checks
make test-fs       # Filesystem operations and persistence in QEMU
make test-boot     # Production keyboard echo, line handling, reboot, disk preservation
```

Evidence is retained under `bin/tests/`. Host tests cover allocation exhaustion,
directory growth, indirect boundaries, corruption rejection, and exact contents.
LeakSanitizer is disabled for the ptrace-based test environment; ASan and UBSan
remain enabled.

## Filesystem format

The course format uses 512-byte blocks, eight block groups, packed 70-byte inodes,
and 9-byte directory headers; it is not a Linux EXT2 image. A zero-size `write`
creates a directory, and `read_directory` returns its inode. Empty regular files
are not represented by this API. Only an entirely zero-filled 4 MiB disk is
automatically initialized. Unrecognized nonempty images are preserved.

On 2026-10-21, the sample downloaded from the
[official template](https://github.com/Nathan-Marpaung/os-template-2026/tree/main/.kit/ch2)
matched the bundled sample exactly (SHA-256
`a24cb83c234b6f51944b2fe70185a445ead6e8f45ac6101398eee40ff20e48cb`).
It uses layouts incompatible with the accompanying kit header and is refused
without modification. A compatible updated official sample was not available
at that source; compatibility with that reported update remains unverified.

Metadata is persisted, but there is no journal or power-loss atomicity guarantee.
