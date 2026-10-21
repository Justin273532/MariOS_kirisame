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

Run these commands in your host computer's terminal, not in the MariOS typing pad.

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

   Wait for the boot menu to load MariOS. The Home screen appears when startup
   finishes. Click inside the QEMU window before using the keyboard.

### Using MariOS

| Key | Action |
| --- | --- |
| F1 | Open Files to create, save, read, and delete sample data. |
| F2 | Open the typing pad; text typed here is not saved to disk. |
| F3 | Show the keyboard guide and explanations of unfamiliar terms. |
| F4 | Return to Home. |
| Esc | Return from another screen to the typing pad. |
| Ctrl+L | In the typing pad, hold Ctrl and tap L to clear its text. |

To try saving a file, press **F1**, then **N** to make a folder, **W** to save
`hello.txt`, and **R** to read it. Press **D** to delete that file and **X** to
remove its empty folder. You can also choose an action with Up/Down and Enter.

Close the QEMU window when finished, after any file operation has completed.
Keep the disk image to retain saved files.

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
- **Storage unavailable:** use a fresh disk created by `make disk` or a disk
  previously initialized by MariOS. See [Filesystem format](#filesystem-format)
  for the bundled sample-image limitation.
- **Paused at startup:** use `make run` for normal use. `make debug` deliberately
  waits for a debugger before running the OS.

For debugging, run `make debug DISK_IMAGE=bin/my-new-disk.bin`. This starts QEMU
paused with a GDB server on port 1234; kernel symbols are in `bin/kernel`.

## Features

- Protected-mode boot, 2 MiB kernel stack, GDT/IDT, PIC interrupts, VGA text console.
- Keyboard event queue, modifiers, navigation, Insert/Delete, Backspace, Tab,
  and Ctrl+L to clear the console.
- ATA PIO sector transfers with bounded polling, multi-sector I/O, and error handling.
- Persistent filesystem creation, nested directories, file reads/writes/deletion,
  first-fit allocation, direct/single/double-indirect blocks, and storage reclamation.
- Home screen with native text-mode cat and folder illustrations, a single title,
  and a keyboard guide with explanations for beginners.
- **F1 — Files:** arrows and Enter select actions; N makes a folder, W saves
  `hello.txt`, R reads it, D deletes the file, and X removes the empty folder.
- **F2 — Typing pad:** type and edit text. This pad does not save files or run
  commands. Hold Ctrl and tap L to clear only the pad.
- **F3 — Help:** key instructions and definitions of folder, disk, and repository.
- **F4 — Home:** return to the welcome screen. Esc returns to the typing pad.
  Your text and cursor are restored when you return from another screen.

The workshop performs actual filesystem operations. Directory names start at
`demo-000` and skip existing entries. It never adopts existing data for deletion.
Files left on disk persist after reboot; a new session creates a new directory.
The workshop does not yet browse directories from previous sessions.

## Verification

```sh
make test          # Complete suite, using new disposable images
make test-disk     # Actual ATA transfers, errors, guards, restart persistence
make test-baseline # GDT/IDT, interrupts, VGA, keyboard decoder and QEMU input
make test-host     # ASan/UBSan filesystem tests and independent image checks
make test-fs       # Filesystem operations and persistence in QEMU
make test-boot     # Production console/workshop, reboot, rejected-image preservation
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
