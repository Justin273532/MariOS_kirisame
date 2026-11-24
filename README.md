![Credit: 朧月](mascot.jpg)

# MariOS_kirisame — IF2130 Operating System

**MariOS_kirisame** adalah sistem operasi 32-bit x86 Protected Mode untuk IF2130 Sistem Operasi.

## Anggota Kelompok yang Sangat Kontributif Baik dari Aspek Fisik, Mental, maupun Spiritual.

| Nama | NIM | Kelas |
| --- | --- | --- |
| Matthew Allen Reynaldo | 13525001 | K-01 |
| Justin William | 13525042 | K-03 |

## Fitur Utama

1. **Display Grafis Pixel & Tema Anime Waifu (Bochs VBE 640×480×32bpp)**
   - Boot langsung ke mode grafis pixel 32-bit TrueColor (`640×480`, 80×28 karakter dengan font IBM VGA 8×16 + taskbar 32px + text cursor emas).
   - **Animasi pembukaan (*Master Spark* radial reveal)** saat boot (tekan tombol apa saja untuk melewati).
   - **Background Shell Anime Waifu**: default Marisa Kirisame dari `assets/marisa.jpg` (`/marisa.bg`) dan wallpaper kedua dari `mascot.jpg` (`/waifu2.bg`), dapat diganti langsung lewat perintah `waifu 1` / `waifu 2`.
2. **Custom Filesystem `MariFS v1` (64 MiB, Non-EXT2 & Non-FAT32) + B+ Tree Indexing**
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
   - **Perintah terpisah di `/bin/`** dengan eksekusi blocking (`SYS_WAITPID`), background (`exec <cmd>` / `&`), pipeline (`|`), dan interupsi `Ctrl+C`: `ls`, `cat`, `mkdir`, `cp` (`-r`), `rm` (`-r`), `mv`, `find` (`-v`), `grep` (regex `^ $ . * + ? [...]`), `echo`, `ps`, `kill`, `fsinfo`, `heapinfo`, `rotest`, `shutdown`, `reboot`, `beep`, `netinfo`, `udp`, `winclock`, `sysmon`, `paint`, `marisa`, `hello`, `clock`, `pacman`, `badapple`, `doom`.
   - **Shell UX**: Riwayat perintah (`Up`/`Down`, `history`), **Full-Color Kernel Scrollback** 512 baris (`PageUp`/`PageDown`/Shift+Up/scroll wheel mouse tanpa mengubah warna teks), **Tab Autocomplete** (perintah + file/folder), dan **Shell Script Execution** (`sh /etc/demo.sh` atau `/etc/demo.sh`).
6. **Window Compositor & Hardware Drivers**
   - **Window Compositor** (`src/driver/compositor.c`): beberapa jendela aplikasi berjalan side-by-side (`exec winclock`, `exec sysmon`, `exec paint`), dapat di-drag & diklik dengan mouse atau diganti fokusnya via `F2` / `Ctrl+Tab` / `Alt+Tab`.
   - **Mouse Real-Time 1:1 (`vmmouse` + PS/2 IntelliMouse IRQ12)** (`src/driver/mouse.c`): mendukung protokol absolut QEMU/VMware `vmmouse` (port `0x5658`) untuk sinkronisasi 1:1 non-inverted tanpa grab mouse + fallback PS/2 IntelliMouse scroll wheel.
   - **Sound Blaster 16 ISA DMA PCM Audio (IRQ5)** (`src/driver/sb16.c`) + **PC Speaker (PIT Channel 2)** (`src/driver/speaker.c`): playback PCM nyata untuk video dan `beep <freq> <ms>` / `beep melody`.
   - **RTL8139 Network Card + Ethernet/ARP/IPv4/ICMP/UDP Stack** (`src/driver/rtl8139.c`, `src/net/net.c`): `netinfo`, `udp selftest`, `udp send <ip> <port> <msg>`, `udp listen <port>`.
7. **Graphical Bad Apple!! (>15 FPS + Audio) & Real 1993 DOOM (dengan Save/Load MariFS)**
   - `badapple`: memutar `/badapple.vid` (encoded dari `assets/badapple.mp4` + `assets/badapple.m4a`) pada resolusi native **480×360 @ 18 FPS** + audio nyata **11025 Hz PCM via SB16** (mode grafis saja, tekan `Q` / `Esc` / `Ctrl+C` untuk keluar instan).
   - `doom`: engine resmi id Software DOOM 1993 (`doomgeneric`) membaca `/doom1.wad` langsung dari MariFS, lengkap dengan **Save Game (`F2`) dan Load Game (`F3`) persisten** di `/doom/doomsav*.dsg`.

---

## System Dependencies & Versi

Lingkungan yang direkomendasikan dan teruji penuh adalah **Ubuntu 24.04 LTS (native Linux atau WSL2 + WSLg)** pada arsitektur `x86_64`.

### 1. System / APT Dependencies

| Paket / Tool | Kegunaan | Versi Teruji | Minimum Disarankan | Status |
| --- | --- | --- | --- | --- |
| `build-essential` (`gcc`, `ld`, `make`) | Compile kernel, 29 program MXEF 32-bit (`-m32`), dan host `inserter` 64-bit | GCC `13.3.0`, Binutils `2.42`, Make `4.3` | GCC `>= 10`, Make `>= 4.2` | **Wajib** |
| `gcc-multilib` | Dukungan header/toolchain 32-bit (`-m32`) pada distro Linux 64-bit | Mengikuti GCC | Mengikuti GCC | **Disarankan** |
| `nasm` | Assemble `kernel-entrypoint.s`, `intsetup.s`, `context-switch.s`, `crt0.s` | `2.16.01` | `>= 2.14` | **Wajib** |
| `genisoimage` | Membuat bootable GRUB ISO (`bin/OS2025.iso`) | `1.1.11` | `>= 1.1` | **Wajib** |
| `qemu-system-x86` | Emulator `qemu-system-i386` (Bochs VBE, VMMouse, SB16, RTL8139) | `8.2.2` | `>= 7.0` *(8.x disarankan)* | **Wajib** |
| `qemu-system-gui` | Modul display `ui-sdl.so`, `ui-gtk.so` dan audio `audio-pa.so` (PulseAudio) | `8.2.2` | Sama dengan `qemu-system-x86` | **Wajib** |
| `qemu-utils` | Menyediakan `qemu-img` (dipakai `tools/create_disk.py` untuk disk 64 MiB) | `8.2.2` | `>= 6.0` | **Wajib** |
| `python3` & `python3-pip` | Menjalankan seluruh skrip build di `tools/` dan pengujian di `tests/` | `3.12.3` | **`>= 3.10`** *(PEP 604 union syntax)* | **Wajib** |
| `gdb` | Remote kernel debugging (`make debug`) | `15.1` | `>= 10` | Opsional |

### 2. Python Dependencies

| Package | Dipakai Oleh | Versi Teruji | Minimum Disarankan |
| --- | --- | --- | --- |
| `Pillow` (`PIL`) | `tools/make_assets.py` (konversi wallpaper ke RGB565), `tests/run_bonus_verification.py` | `10.2.0` | `>= 9.0` |
| `numpy` | `tools/make_badapple.py` (encoder Delta-RLE `badapple.vid`) | `1.26.4` | `>= 1.21` |
| `imageio-ffmpeg` | `tools/make_badapple.py` (decode MP4/M4A → gray + PCM; sudah membundel binary `ffmpeg`) | `0.8.1` | `>= 0.4.9` |

---

## Cara Instalasi

### Langkah 1: Install System Dependencies (Ubuntu / Debian / WSL2)

```bash
sudo apt update && sudo apt install -y \
    git build-essential gcc-multilib nasm genisoimage \
    qemu-system-x86 qemu-system-gui qemu-utils \
    python3 python3-pip python3-pil python3-numpy
```

*(Opsional: tambahkan `gdb` jika ingin menggunakan `make debug`.)*

### Langkah 2: Install Python Dependency (`imageio-ffmpeg`)

- **Ubuntu 24.04 / Python 3.12+:**
  ```bash
  pip3 install --user --break-system-packages imageio-ffmpeg
  ```
- **Ubuntu 22.04 / Python 3.10–3.11:**
  ```bash
  pip3 install --user imageio-ffmpeg
  ```

*(Jika `python3-pil` / `python3-numpy` tidak dipasang lewat `apt`, install ketiganya via pip: `pip3 install --user --break-system-packages pillow numpy imageio-ffmpeg`.)*

### Langkah 3: Verifikasi Instalasi

Pastikan semua tool dan library Python terdeteksi tanpa error:

```bash
gcc --version | head -n1
nasm --version
genisoimage --version
qemu-system-i386 --version | head -n1
qemu-img --version | head -n1
python3 -c "import PIL, numpy, imageio_ffmpeg; print('Python deps OK!')"
```

### Langkah 4: (Opsional untuk Game DOOM) Siapkan `bin/doom1.wad`

Karena folder `bin/` di-ignore oleh git, file `doom1.wad` (DOOM 1993 Shareware WAD, ~4,2 MB) perlu diletakkan secara manual sebelum `make populate-disk` jika ingin memainkan DOOM:

```bash
mkdir -p bin
cp /path/ke/doom1.wad bin/doom1.wad
```

*(Tanpa `bin/doom1.wad`, seluruh fitur OS lain tetap berjalan normal.)*

---

## Build, Populate Disk & Run

```bash
# 1. Build kernel ISO, 29 program MXEF, inserter MariFS, dan aset waifu + Bad Apple
make all

# 2. Buat & isi disk MariFS 64 MiB (bin/storage.bin) dengan seluruh program & aset
make populate-disk

# 3. Jalankan MariOS_kirisame di QEMU (VBE 640x480 + VMMouse + RTL8139 + SB16 PulseAudio)
make run

# Alternatif mode jalankan QEMU:
make run-gtk      # Menggunakan GTK3 yang dipaksa ke X11 (jika lebih suka menu bar GTK)
make run-nosound  # Tanpa host audio (untuk mesin tanpa PulseAudio)
make run-audio    # PulseAudio + SB16 + PC Speaker host aktif

# 4. Jalankan verifikasi otomatis 12 fitur bonus di QEMU headless
python3 tests/run_bonus_verification.py
```

### Troubleshooting

| Masalah | Solusi |
| --- | --- |
| Error `Display 'sdl' is not available` atau `audio-pa` hilang | Install `qemu-system-gui` (`sudo apt install -y qemu-system-gui`). |
| Tidak ada PulseAudio / error audio di host | Jalankan `make run-nosound`. |
| Jendela QEMU tidak muncul di WSL2 | Pastikan WSL terbaru (`wsl --update` di PowerShell Windows) agar WSLg aktif. |
| Perintah `doom` menampilkan `/doom1.wad not found` | Salin `doom1.wad` ke `bin/doom1.wad`, lalu jalankan ulang `make populate-disk && make run`. |
