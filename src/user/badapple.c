#include "user/lib/userlib.h"

/* ============================================================================
 *  Graphical Bad Apple!! Player (Native 480x360 + Real SB16 11025 Hz PCM Audio)
 *  Reads real YouTube Touhou Bad Apple!! (/badapple.vid) from MariFS,
 *  decodes crisp anti-aliased Delta-RLE at 1:1 native video resolution (>15 FPS),
 *  streams synced 8-bit PCM audio to Sound Blaster 16 DMA,
 *  yields cleanly every displayed frame so QEMU GUI never starves/freezes,
 *  and exits cleanly on Esc / Q / Ctrl+C!
 * ============================================================================ */
#define BA_MAX_W 640u
#define BA_MAX_H 480u
#define BA_MAX_PIXELS (BA_MAX_W * BA_MAX_H)

struct BApp2Header {
    char     magic[4];      /* "BAP2" */
    uint16_t width;         /* 480 (or up to 640) */
    uint16_t height;        /* 360 (or up to 480) */
    uint16_t fps;           /* 18 */
    uint16_t sample_rate;   /* 11025 */
    uint32_t frame_count;
    uint32_t table_offset;
    uint32_t audio_offset;
    uint32_t audio_length;
    uint32_t reserved;
} __attribute__((packed));

struct BAppFrameRef {
    uint32_t offset;
    uint32_t length;
} __attribute__((packed));

static uint8_t frame_gray[BA_MAX_PIXELS];
static uint8_t rle_buf[65536u];
static uint8_t pcm_chunk[8192u];

static bool check_exit_key(void) {
    struct UserKeyEvent ev;
    while (user_syscall(SYS_READ_KEY, (uintptr_t)&ev, 0, 0) == 1) {
        if (!ev.pressed) continue;
        if (ev.key == USER_KEY_ESCAPE || ev.character == 'q' || ev.character == 'Q')
            return true;
        uint32_t mods = (uint32_t)user_syscall(SYS_GET_MODIFIERS, 0, 0, 0);
        if ((mods & USER_MOD_CTRL) && (ev.character == 'c' || ev.character == 'C' || ev.key == 0x2Eu))
            return true;
    }
    return false;
}

/*
 * Decodes one BAP2 Delta-RLE compressed video frame directly onto `frame_gray`.
 * Processes opcodes that skip unchanged pixels (short 1..127 or 16-bit), emit
 * pure black/white runs, write single 4-bit grayscale pixels, or fill 8-/16-bit
 * grayscale runs so only pixels that changed from the previous frame are touched.
 */
static void decode_bap2_delta_rle(const uint8_t *src, uint32_t len, uint32_t total_pixels) {
    uint32_t p = 0;
    uint32_t i = 0;
    while (i < len && p < total_pixels) {
        uint8_t op = src[i++];
        if (op < 0x7Fu) {
            p += (uint32_t)op + 1u;
        } else if (op == 0x7Fu) {
            if (i + 2u > len) break;
            uint32_t skip = (uint32_t)src[i] | ((uint32_t)src[i + 1u] << 8);
            i += 2u;
            p += skip;
        } else if (op < 0xA0u) {
            uint32_t run = (uint32_t)(op - 0x80u) + 1u;
            if (run > total_pixels - p) run = total_pixels - p;
            memset(frame_gray + p, 0x00, run);
            p += run;
        } else if (op < 0xC0u) {
            uint32_t run = (uint32_t)(op - 0xA0u) + 1u;
            if (run > total_pixels - p) run = total_pixels - p;
            memset(frame_gray + p, 0xFF, run);
            p += run;
        } else if (op < 0xD0u) {
            frame_gray[p++] = (uint8_t)((op & 0x0Fu) * 17u);
        } else if (op < 0xE0u) {
            if (i >= len) break;
            uint8_t val = (uint8_t)((op & 0x0Fu) * 17u);
            uint32_t run = (uint32_t)src[i++] + 1u;
            if (run > total_pixels - p) run = total_pixels - p;
            memset(frame_gray + p, val, run);
            p += run;
        } else {
            if (i + 2u > len) break;
            uint8_t val = (uint8_t)((op & 0x0Fu) * 17u);
            uint32_t run = (uint32_t)src[i] | ((uint32_t)src[i + 1u] << 8);
            i += 2u;
            if (run > total_pixels - p) run = total_pixels - p;
            memset(frame_gray + p, val, run);
            p += run;
        }
    }
}

/*
 * Keeps the Sound Blaster 16 DMA ring buffer topped up above `low_water` bytes
 * during playback. Streams up to 8 KiB of unsigned 8-bit PCM audio from the
 * `/badapple.vid` audio section via `SYS_FS_READ_OFFSET` and pushes it via
 * `SYS_AUDIO_WRITE`, advancing `*audio_pos` by the accepted byte count.
 */
static void feed_audio(uint32_t inode, const struct BApp2Header *hdr, uint32_t *audio_pos, uint32_t low_water) {
    if (*audio_pos >= hdr->audio_length) return;
    uint32_t queued = (uint32_t)user_syscall(SYS_AUDIO_QUEUED, 0, 0, 0);
    if (queued >= low_water) return;
    uint32_t chunk = sizeof(pcm_chunk);
    if (chunk > hdr->audio_length - *audio_pos)
        chunk = hdr->audio_length - *audio_pos;
    struct UserFSReadOffsetReq areq = {
        .offset = hdr->audio_offset + *audio_pos, .buf = pcm_chunk, .length = chunk
    };
    int32_t got = user_syscall(SYS_FS_READ_OFFSET, inode, (uintptr_t)&areq, 0);
    if (got > 0) {
        uint32_t put = (uint32_t)user_syscall(SYS_AUDIO_WRITE, (uintptr_t)pcm_chunk, (uint32_t)got, 0);
        *audio_pos += put;
    }
}

int main(int argc, char **argv) {
    const char *path = (argc >= 2) ? argv[1] : "/badapple.vid";
    uint32_t cwd = (uint32_t)user_syscall(SYS_GET_CWD, 0, 0, 0);
    struct MariFSDirItem info;
    if (u_fs_resolve(cwd, path, &info) != 0 || info.file_type != FS_FT_REG_FILE) {
        u_puts_color("error: cannot open Bad Apple video in MariFS: ", U_COLOR_RED);
        u_puts_color(path, U_COLOR_RED);
        u_putc('\n');
        return 1;
    }

    /* Pre-touch BSS buffers in Ring-3 before ATA reads so zero demand-fault occurs inside disk CLI */
    memset(frame_gray, 0, sizeof(frame_gray));
    memset(rle_buf, 0, sizeof(rle_buf));
    memset(pcm_chunk, 0x80, sizeof(pcm_chunk));

    struct BApp2Header hdr;
    struct UserFSReadOffsetReq hreq = { .offset = 0, .buf = &hdr, .length = sizeof(hdr) };
    if (user_syscall(SYS_FS_READ_OFFSET, info.inode, (uintptr_t)&hreq, 0) != (int32_t)sizeof(hdr) ||
        memcmp(hdr.magic, "BAP2", 4) != 0 || hdr.frame_count == 0 ||
        hdr.width == 0 || hdr.width > BA_MAX_W || hdr.height == 0 || hdr.height > BA_MAX_H) {
        u_puts_color("error: invalid BAP2 video header\n", U_COLOR_RED);
        return 1;
    }
    uint32_t total_pixels = (uint32_t)hdr.width * (uint32_t)hdr.height;

    uint32_t tbl_bytes = hdr.frame_count * sizeof(struct BAppFrameRef);
    struct BAppFrameRef *table = (struct BAppFrameRef *)umalloc(tbl_bytes);
    if (!table) {
        u_puts_color("error: out of memory for frame table\n", U_COLOR_RED);
        return 1;
    }
    memset(table, 0, tbl_bytes);
    struct UserFSReadOffsetReq treq = { .offset = hdr.table_offset, .buf = table, .length = tbl_bytes };
    if (user_syscall(SYS_FS_READ_OFFSET, info.inode, (uintptr_t)&treq, 0) != (int32_t)tbl_bytes) {
        ufree(table);
        return 1;
    }

    if (user_syscall(SYS_GFX_ENTER, 0, 0, 0) != 0) {
        ufree(table);
        return 1;
    }

    /* Drain stale keyboard events before playback */
    struct UserKeyEvent drain_ev;
    while (user_syscall(SYS_READ_KEY, (uintptr_t)&drain_ev, 0, 0) == 1) {}

    memset(frame_gray, 0, total_pixels);
    /* Paint initial cinema frame immediately and give host display 50ms to present before audio starts */
    (void)user_syscall(SYS_GFX_BLIT_GRAY640, (uintptr_t)frame_gray, hdr.width, hdr.height);
    for (uint32_t w = 0; w < 5u; ++w)
        (void)user_syscall(SYS_YIELD, 0, 0, 0);

    bool has_audio = (hdr.audio_length > 0 && hdr.sample_rate > 0) &&
                     (user_syscall(SYS_AUDIO_START, hdr.sample_rate, 0, 0) == 0);
    uint32_t audio_pos = 0;

    /* Pre-buffer ~1.5s of real PCM audio into SB16 DMA ring so playback never stutters */
    if (has_audio) {
        uint32_t prefill = 16384u;
        if (prefill > hdr.audio_length) prefill = hdr.audio_length;
        while (audio_pos < prefill) {
            uint32_t before = audio_pos;
            feed_audio(info.inode, &hdr, &audio_pos, prefill);
            if (audio_pos == before) break;
        }
    }

    uint32_t target_fps = hdr.fps ? hdr.fps : 18u;
    uint32_t start_ticks = (uint32_t)user_syscall(SYS_GET_TICKS, 0, 0, 0);
    uint32_t frames_decoded = 0;
    uint32_t frames_shown = 0;
    uint32_t skipped_streak = 0;
    bool quit = false;

    for (uint32_t fi = 0; fi < hdr.frame_count && !quit; ++fi) {
        if (check_exit_key()) { quit = true; break; }

        /* Keep SB16 audio ring buffer comfortably fed ahead (24-32 KiB) */
        if (has_audio)
            feed_audio(info.inode, &hdr, &audio_pos, 24576u);

        /* Read & decode native anti-aliased Delta-RLE frame into RAM */
        uint32_t flen = table[fi].length;
        if (flen > sizeof(rle_buf)) flen = sizeof(rle_buf);
        struct UserFSReadOffsetReq freq = {
            .offset = table[fi].offset, .buf = rle_buf, .length = flen
        };
        if (user_syscall(SYS_FS_READ_OFFSET, info.inode, (uintptr_t)&freq, 0) != (int32_t)flen)
            break;

        decode_bap2_delta_rle(rle_buf, flen, total_pixels);
        ++frames_decoded;

        uint32_t due_tick = start_ticks + ((fi + 1u) * 100u) / target_fps;
        uint32_t now_tick = (uint32_t)user_syscall(SYS_GET_TICKS, 0, 0, 0);

        /* If >60ms behind real-time audio clock, skip MMIO blit to snap back in sync
         * (while guaranteeing at least 1 visible frame every 4 frames). */
        bool behind = ((int32_t)(now_tick - due_tick) > 6);
        if (behind && skipped_streak < 3u && (fi + 1u) < hdr.frame_count) {
            ++skipped_streak;
            continue;
        }
        skipped_streak = 0;

        (void)user_syscall(SYS_GFX_BLIT_GRAY640, (uintptr_t)frame_gray, hdr.width, hdr.height);
        ++frames_shown;

        /* CRITICAL: ALWAYS yield (hlt) at least once per displayed frame so the guest vCPU
         * releases QEMU's Big QEMU Lock and GTK3/WSLg repaints every single frame cleanly! */
        (void)user_syscall(SYS_YIELD, 0, 0, 0);

        while ((int32_t)((uint32_t)user_syscall(SYS_GET_TICKS, 0, 0, 0) - due_tick) < 0) {
            if (check_exit_key()) { quit = true; break; }
            (void)user_syscall(SYS_YIELD, 0, 0, 0);
        }
    }

    uint32_t elapsed_ticks = (uint32_t)user_syscall(SYS_GET_TICKS, 0, 0, 0) - start_ticks;
    if (has_audio)
        (void)user_syscall(SYS_AUDIO_STOP, 0, 0, 0);
    (void)user_syscall(SYS_GFX_EXIT, 0, 0, 0);
    ufree(table);

    u_puts_color("Bad Apple!! finished: ", U_COLOR_YELLOW);
    u_put_u32(frames_shown, U_COLOR_CYAN);
    u_puts("/");
    u_put_u32(frames_decoded, U_COLOR_CYAN);
    u_puts(" frames (");
    u_put_u32(hdr.width, U_COLOR_WHITE);
    u_putc('x');
    u_put_u32(hdr.height, U_COLOR_WHITE);
    u_putc(')');
    if (elapsed_ticks >= 10u) {
        uint32_t fps = (frames_shown * 100u) / elapsed_ticks;
        u_puts(" (~"); u_put_u32(fps, U_COLOR_GREEN); u_puts(" FPS)");
    }
    u_putc('\n');
    return 0;
}
