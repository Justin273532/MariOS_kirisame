![Credit: 朧月](mascot.jpg)

# MariOS Kirisame — IF2130 Operating System

MariOS Kirisame adalah sistem operasi 32-bit x86 Protected Mode untuk IF2130 Sistem Operasi.

## Anggota Kelompok yang Sangat Kontributif Baik dari Aspek Fisik, Mental, maupun Spiritual.

| Nama | NIM | Kelas |
| --- | --- | --- |
| Matthew Allen Reynaldo | 13525001 | K-01 |
| Justin William | 13525042 | K-03 |

## Fitur Utama

1. **Display Grafis Pixel & Tema Anime Waifu (Bochs VBE 640×480×32bpp)**
   - Boot langsung ke mode grafis pixel 32-bit TrueColor (`640×480`, 80×28 karakter dengan font IBM VGA 8×16 + taskbar 32px + text cursor emas).
   - **Animasi pembukaan (*Master Spark* radial reveal)** saat boot (tekan tombol apa saja untuk melewati).
   - **Background Shell Anime Waifu** dari `mascot.jpg` (`/marisa.bg`) dan tema **Marisa Kirisame** (`/waifu2.bg`) yang dapat diganti langsung lewat perintah `waifu 1` / `waifu 2`.
2. **Custom Filesystem `MariFS v1` (16 MiB, Non-EXT2 & Non-FAT32) + B+ Tree Indexing**
   - Filesystem extent-based buatan sendiri (`src/filesystem/marifs.c`) dengan metadata lengkap (`name`, `filesize`, `is_present`, `parent_directory`), nested folders, CRUD penuh, dan streaming random-access offset read.
   - **Order-8 B+ Tree Index** (`src/filesystem/marifs_btree.c`) untuk pencarian direktori dan `find` dalam kompleksitas O(log N) (`find -v <nama>`, `fsinfo`).
3. **Kernel Heap (`kmalloc`/`kfree`) + User Heap (`SYS_SBRK`/`umalloc`) + Dynamic Process Size**
   - Allocator kernel coalescing free-list berbasis frame fisik dinamis (`src/memory/kheap.c`).
   - Allocator user-space (`umalloc`/`urealloc`/`ufree`) di atas `SYS_SBRK` (`src/user/lib/userlib.c`).
   - PCB menggunakan linked list dinamis (`struct ProcessPageNode`) tanpa batas halaman statis (`src/process/process.c`).
4. **Simple Executable Format (`MXEF`) + Basic C Runtime (`crt0.o` dengan `argc`/`argv`)**
   - Setiap program user dikemas oleh `tools/pack_mxef.py` ke format `MXEF` dengan alignment section `.text`, `.rodata`, `.data`, `.bss`.
   - Proteksi halaman hardware: `.text` dan `.rodata` dipetakan **Read-Only** (`PTE.RW=0`, `CR0.WP=1`) — uji dengan `rotest` (hanya proses pelanggar yang dihentikan oleh `#PF 0x0E`).
   - `src/user/crt0.s` meneruskan `int main(int argc, char *argv[])` dan mengembalikan exit code ke `SYS_EXIT`.
5. **Shell Lengkap, Dynamic `PATH`, & Separate `/bin/` Commands**
   - **Dynamic `PATH` Array** di heap user yang persisten di `/etc/path` (`export`, `export PATH=...`, `export -a`, `export -r`, `pathdump`).
   - **Perintah terpisah di `/bin/`** dengan eksekusi blocking (`SYS_WAITPID`) dan background (`&`): `ls`, `cat`, `mkdir`, `cp` (`-r`), `rm` (`-r`), `mv`, `find` (`-v`), `grep` (regex `^ $ . * + ? [...]`), `echo`, `ps`, `kill`, `fsinfo`, `heapinfo`, `rotest`, `shutdown`, `reboot`, `beep`, `netinfo`, `udp`, `winclock`, `sysmon`, `paint`, `marisa`, `hello`, `clock`, `pacman`, `badapple`, `doom`.
   - **Shell UX**: Riwayat perintah (`Up`/`Down`, `history`), **Scrollable Shell** (`PageUp`/`Shift+Up`), **Tab Autocomplete** (perintah + file/folder), dan **Shell Script Execution** (`sh /etc/demo.sh` atau `/etc/demo.sh`).
6. **Window Compositor & Hardware Drivers**
   - **Window Compositor** (`src/driver/compositor.c`): beberapa jendela aplikasi berjalan side-by-side (`winclock &`, `sysmon &`, `paint &`), dapat di-drag & diklik dengan mouse atau diganti fokusnya via `Alt+Tab`.
   - **PS/2 Mouse (IRQ12)** (`src/driver/mouse.c`): kursor grafis di layar, drag window, tombol tutup `[X]`, dan menggambar di `paint`.
   - **PC Speaker (PIT Channel 2)** (`src/driver/speaker.c`): `beep <freq> <ms>` dan `beep melody`.
   - **RTL8139 Network Card + Ethernet/ARP/IPv4/ICMP/UDP Stack** (`src/driver/rtl8139.c`, `src/net/net.c`): `netinfo`, `udp selftest`, `udp send <ip> <port> <msg>`, `udp listen <port>`.
7. **Graphical Bad Apple!! (>15 FPS) & Real 1993 DOOM (dari MariFS)**
   - `badapple`: memutar `/badapple.vid` langsung dari MariFS di **~24 FPS** (mode grafis saja, tekan `Q` / `Esc` / `Ctrl+C` untuk keluar instan). Opsional: konversi video MP4 sendiri dengan `python3 tools/make_badapple.py badapple.mp4 bin/badapple.vid`.
   - `doom`: engine resmi id Software DOOM 1993 (`doomgeneric`) membaca `/doom1.wad` langsung dari MariFS dengan akselerasi `FixedMul`/`FixedDiv` x86.

## Build, Populate Disk & Run

```bash
# 1. Build kernel ISO, 29 program MXEF, inserter MariFS, dan aset waifu + Bad Apple
make all

# 2. Buat & isi disk MariFS 16 MiB (bin/storage.bin) dengan seluruh program & aset
make populate-disk

# 3. Jalankan MariOS Kirisame di QEMU (VBE 640x480 + PS/2 Mouse + RTL8139 NIC)
make run

# Opsional: jalankan dengan audio PC Speaker host aktif
make run-audio

# 4. Jalankan verifikasi otomatis 12 fitur bonus di QEMU headless
python3 tests/run_bonus_verification.py
```