#include "header/user/syscall.h"
#include "header/memory/paging.h"
#include "header/memory/kheap.h"
#include "header/driver/framebuffer.h"
#include "header/driver/keyboard.h"
#include "header/driver/mouse.h"
#include "header/driver/speaker.h"
#include "header/driver/sb16.h"
#include "header/driver/cmos.h"
#include "header/driver/vga.h"
#include "header/driver/vbe.h"
#include "header/driver/compositor.h"
#include "header/driver/disk.h"
#include "header/net/net.h"
#include "header/cpu/portio.h"
#include "header/cpu/interrupt.h"
#include "header/process/process.h"
#include "header/scheduler/scheduler.h"
#include "header/stdlib/string.h"

/*
 * user_request: Safely copies a `struct MariFSRequest` and its filename string
 * from user space into kernel buffers after verifying with `paging_user_buffer()`
 * that every byte lies in valid, mapped Ring-3 memory (prevents kernel-pointer spoofing).
 */
static bool user_request(uint32_t address, struct MariFSRequest *request, char name[256]) {
    if (!paging_user_buffer((void *)(uintptr_t)address, sizeof(*request))) return false;
    memcpy(request, (void *)(uintptr_t)address, sizeof(*request));
    if (!request->name_len || !paging_user_buffer(request->name, request->name_len)) return false;
    memcpy(name, request->name, request->name_len);
    name[request->name_len] = 0;
    request->name = name;
    return true;
}

/*
 * syscall_dispatch: Executes non-blocking INT 0x30 system calls from Ring 3.
 * Register convention: EAX=service, EBX=arg1 (b), ECX=arg2 (c), EDX=arg3 (d).
 * Every user pointer is validated via `paging_user_buffer()`,
 * `paging_user_buffer_write()`, or `paging_user_cstring()` before dereferencing.
 * Covers MariFS CRUD/B+Tree, terminal/VBE/VGA I/O, process exec/kill/ps/sbrk,
 * SB16 audio, mouse/keyboard, UDP networking, and GUI windows.
 */
uint32_t syscall_dispatch(uint32_t service, uint32_t b, uint32_t c, uint32_t d) {
    struct MariFSRequest request;
    char name[256];
    if (service <= SYS_DELETE) {
        if (!user_request(b, &request, name) ||
            (c && !paging_user_buffer_write((void *)(uintptr_t)c, sizeof(int8_t)))) return (uint32_t)-1;
        uint32_t bytes = service == SYS_READ_DIRECTORY ? sizeof(struct MariFSEntry) : request.buffer_size;
        bool need_write = service == SYS_READ || service == SYS_READ_DIRECTORY;
        bool need_read  = service == SYS_WRITE && !request.is_directory;
        if ((need_write || need_read) && bytes > DISK_SPACE) return (uint32_t)-1;
        if (need_write && !paging_user_buffer_write(request.buf, bytes)) return (uint32_t)-1;
        if (need_read && !paging_user_buffer(request.buf, bytes)) return (uint32_t)-1;
        int8_t result;
        if (service == SYS_READ) result = marifs_read(request);
        else if (service == SYS_READ_DIRECTORY) result = marifs_read_directory(&request);
        else if (service == SYS_WRITE) result = marifs_write(&request);
        else result = marifs_delete(request);
        if (c) *(int8_t *)(uintptr_t)c = result;
        return (uint32_t)(int32_t)result;
    }

    switch (service) {
        case SYS_GETCHAR: {
            if (!paging_user_buffer_write((void *)(uintptr_t)b, 1)) return (uint32_t)-1;
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            uint32_t cur_pid = cur ? cur->metadata.pid : 0;
            if (vga_is_graphics_mode() && vga_get_owner_pid() != cur_pid) {
                *(char *)(uintptr_t)b = 0;
                return 0;
            }
            struct KeyboardEvent event;
            char ch = 0;
            while (keyboard_read_event(&event)) {
                if (event.pressed && event.has_character) { ch = (char)event.character; break; }
            }
            *(char *)(uintptr_t)b = ch;
            return (uint8_t)ch;
        }
        case SYS_PUTCHAR: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            char ch = (char)b;
            if (cur && cur->io.capture_stdout) {
                process_stdout_write(cur, &ch, 1u);
            } else {
                framebuffer_putc(ch, (uint8_t)c);
            }
            return 0;
        }
        case SYS_PUTS: {
            if (c > DISK_SPACE || !paging_user_buffer((void *)(uintptr_t)b, c)) return (uint32_t)-1;
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            if (cur && cur->io.capture_stdout) {
                process_stdout_write(cur, (const char *)(uintptr_t)b, c);
            } else {
                for (uint32_t i = 0; i < c; ++i)
                    framebuffer_putc(((const char *)(uintptr_t)b)[i], (uint8_t)d);
            }
            return 0;
        }
        case SYS_KEYBOARD_ACTIVATE:
            keyboard_state_activate();
            return 0;
        case SYS_LIST:
            if (!paging_user_buffer_write((void *)(uintptr_t)d, sizeof(struct MariFSDirItem))) return (uint32_t)-1;
            return (uint32_t)(int32_t)marifs_list(b, c, (void *)(uintptr_t)d);
        case SYS_LOOKUP:
            if (!user_request(b, &request, name) ||
                !paging_user_buffer_write((void *)(uintptr_t)c, sizeof(struct MariFSDirItem))) return (uint32_t)-1;
            return (uint32_t)(int32_t)marifs_lookup(request, (void *)(uintptr_t)c);
        case SYS_MOVE: {
            struct MariFSRequest destination;
            char destination_name[256];
            if (!user_request(b, &request, name) || !user_request(c, &destination, destination_name)) return (uint32_t)-1;
            return (uint32_t)(int32_t)marifs_move(request, destination.parent_inode,
                                                  destination.name, destination.name_len);
        }
        case SYS_MEMORY_STATS: {
            if (!paging_user_buffer_write((void *)(uintptr_t)b, sizeof(struct PagingStatistics))) return (uint32_t)-1;
            struct PagingStatistics value = paging_statistics();
            memcpy((void *)(uintptr_t)b, &value, sizeof(value));
            return 0;
        }
        case SYS_EXEC: {
            if (!user_request(b, &request, name) ||
                (c && !paging_user_buffer_write((void *)(uintptr_t)c, sizeof(int32_t)))) return (uint32_t)-1;
            int32_t ret = process_create_user_process(request);
            if (c) *(int32_t *)(uintptr_t)c = ret;
            return (uint32_t)ret;
        }
        case SYS_KILL: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            bool killing_self = (cur != NULL && cur->metadata.pid == b);
            if (!process_destroy(b)) return (uint32_t)-1;
            if (killing_self) scheduler_switch_to_next_process();
            return 0;
        }
        case SYS_PS: {
            if (!c || c > PROCESS_COUNT_MAX) return (uint32_t)-1;
            uint32_t bytes = c * sizeof(struct UserProcessInfo);
            if (!paging_user_buffer_write((void *)(uintptr_t)b, bytes)) return (uint32_t)-1;
            struct UserProcessInfo *out = (struct UserProcessInfo *)(uintptr_t)b;
            uint32_t count = 0;
            for (uint32_t i = 0; i < PROCESS_COUNT_MAX && count < c; ++i) {
                if (_process_list[i].metadata.state == PROCESS_STATE_INACTIVE) continue;
                out[count].pid = _process_list[i].metadata.pid;
                out[count].state = (uint8_t)_process_list[i].metadata.state;
                memset(out[count].name, 0, USER_PROCESS_NAME_MAX);
                memcpy(out[count].name, _process_list[i].metadata.name, USER_PROCESS_NAME_MAX);
                out[count].page_count = _process_list[i].memory.page_frame_used_count;
                out[count].heap_bytes = _process_list[i].memory.heap_break - _process_list[i].memory.heap_start;
                ++count;
            }
            return count;
        }
        case SYS_GET_TIME: {
            if (!paging_user_buffer_write((void *)(uintptr_t)b, sizeof(struct CMOSTime))) return (uint32_t)-1;
            struct CMOSTime now;
            cmos_read_time(&now);
            memcpy((void *)(uintptr_t)b, &now, sizeof(now));
            return 0;
        }
        case SYS_PUTS_AT: {
            uint8_t row = (uint8_t)((c >> 16) & 0xFFu);
            uint8_t col = (uint8_t)((c >> 8) & 0xFFu);
            uint8_t len = (uint8_t)(c & 0xFFu);
            uint8_t fg  = (uint8_t)(d & 0x0Fu);
            uint8_t bg  = (uint8_t)((d >> 4) & 0x0Fu);
            uint32_t max_h = vbe_is_active() ? VBE_TERM_ROWS : FRAMEBUFFER_HEIGHT;
            if (row == 0xFFu) row = (uint8_t)(max_h - 1u);
            if (row >= max_h || col >= FRAMEBUFFER_WIDTH ||
                len > FRAMEBUFFER_WIDTH - col || !paging_user_buffer((void *)(uintptr_t)b, len))
                return (uint32_t)-1;
            const char *text = (const char *)(uintptr_t)b;
            if (vbe_is_active()) {
                vbe_term_draw_span(row, col, text, len, fg, bg);
            } else {
                for (uint8_t i = 0; i < len; ++i)
                    framebuffer_write(row, (uint8_t)(col + i), text[i], fg, bg);
            }
            return 0;
        }
        case SYS_GET_TICKS:
            return pit_tick_count;
        case SYS_READ_KEY: {
            if (!paging_user_buffer_write((void *)(uintptr_t)b, sizeof(struct UserKeyEvent))) return (uint32_t)-1;
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            uint32_t cur_pid = cur ? cur->metadata.pid : 0;
            if (vga_is_graphics_mode() && vga_get_owner_pid() != cur_pid) return 0;
            struct KeyboardEvent ev;
            while (keyboard_read_event(&ev)) {
                if (ev.pressed || c != 0) {
                    struct UserKeyEvent out_ev = {
                        .key = ev.key,
                        .character = ev.has_character ? ev.character : 0,
                        .pressed = ev.pressed ? 1u : 0u,
                    };
                    memcpy((void *)(uintptr_t)b, &out_ev, sizeof(out_ev));
                    return 1;
                }
            }
            return 0;
        }
        case SYS_GFX_ENTER: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            if (!cur) return (uint32_t)-1;
            const uint8_t *pal = NULL;
            if (b != 0) {
                if (!paging_user_buffer((void *)(uintptr_t)b, VGA_PALETTE_SIZE)) return (uint32_t)-1;
                pal = (const uint8_t *)(uintptr_t)b;
            }
            return vga_enter_mode13h(cur->metadata.pid, pal) ? 0u : (uint32_t)-1;
        }
        case SYS_GFX_EXIT: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            if (!cur || vga_get_owner_pid() != cur->metadata.pid) return (uint32_t)-1;
            vga_exit_mode13h();
            return 0;
        }
        case SYS_GFX_BLIT: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            if (!cur || !paging_user_buffer((void *)(uintptr_t)b, VGA_GFX_FRAME_SIZE)) return (uint32_t)-1;
            return vga_blit_mode13h(cur->metadata.pid, (const uint8_t *)(uintptr_t)b) ? 0u : (uint32_t)-1;
        }
        case SYS_GFX_BLIT32: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            if (!cur || c == 0 || d == 0 || c > VBE_WIDTH || d > VBE_HEIGHT) return (uint32_t)-1;
            uint32_t sz = c * d * 4u;
            if (!paging_user_buffer((void *)(uintptr_t)b, sz)) return (uint32_t)-1;
            return vbe_blit_rgb32(cur->metadata.pid, (const uint32_t *)(uintptr_t)b, c, d) ? 0u : (uint32_t)-1;
        }
        case SYS_GFX_BLIT_GRAY640: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            uint32_t gw = c ? c : VBE_WIDTH;
            uint32_t gh = d ? d : VBE_HEIGHT;
            if (!cur || gw > VBE_WIDTH || gh > VBE_HEIGHT) return (uint32_t)-1;
            if (!paging_user_buffer((void *)(uintptr_t)b, gw * gh)) return (uint32_t)-1;
            return vbe_blit_gray_rect(cur->metadata.pid, (const uint8_t *)(uintptr_t)b, gw, gh) ? 0u : (uint32_t)-1;
        }
        case SYS_TERM_SCROLL:
            return (uint32_t)vbe_term_scroll_view((int32_t)b);
        case SYS_AUDIO_START:
            return sb16_start(b) ? 0u : (uint32_t)-1;
        case SYS_AUDIO_WRITE:
            if (!c) return 0;
            if (!paging_user_buffer((void *)(uintptr_t)b, c)) return (uint32_t)-1;
            return sb16_write_pcm((const uint8_t *)(uintptr_t)b, c);
        case SYS_AUDIO_STOP:
            sb16_stop();
            return 0;
        case SYS_AUDIO_QUEUED:
            return sb16_queued_bytes();
        case SYS_KEY_STATE: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            uint32_t cur_pid = cur ? cur->metadata.pid : 0;
            if (vga_is_graphics_mode() && vga_get_owner_pid() != cur_pid) return 0;
            return keyboard_get_held_mask();
        }
        case SYS_GET_MODIFIERS:
            return (uint32_t)keyboard_get_modifiers();
        case SYS_GFX_PALETTE: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            if (!cur || !paging_user_buffer((void *)(uintptr_t)b, VGA_PALETTE_SIZE)) return (uint32_t)-1;
            return vga_set_palette_mode13h(cur->metadata.pid, (const uint8_t *)(uintptr_t)b) ? 0u : (uint32_t)-1;
        }
        case SYS_WAD_INFO: {
            /* First check /doom1.wad inside MariFS (Bonus requirement: game data inside filesystem!) */
            struct MariFSRequest wreq = {
                .buf = NULL, .name = "doom1.wad", .name_len = 9,
                .parent_inode = MARIFS_ROOT_ID, .buffer_size = 0, .is_directory = false
            };
            struct MariFSDirItem witem;
            if (marifs_lookup(wreq, &witem) == 0 && witem.file_type == FS_FT_REG_FILE)
                return witem.size;
            /* Fallback to raw WAD drive if attached */
            uint32_t sectors = disk_wad_capacity();
            return sectors * BLOCK_SIZE;
        }
        case SYS_WAD_READ: {
            if (d == 0) return 0;
            if (!paging_user_buffer_write((void *)(uintptr_t)c, d)) return (uint32_t)-1;
            /* Primary: stream directly from /doom1.wad in MariFS! */
            struct MariFSRequest wreq = {
                .buf = NULL, .name = "doom1.wad", .name_len = 9,
                .parent_inode = MARIFS_ROOT_ID, .buffer_size = 0, .is_directory = false
            };
            struct MariFSDirItem witem;
            if (marifs_lookup(wreq, &witem) == 0 && witem.file_type == FS_FT_REG_FILE) {
                int32_t got = marifs_read_offset(witem.inode, b, (void *)(uintptr_t)c, d);
                return got >= 0 ? (uint32_t)got : (uint32_t)-1;
            }
            return (uint32_t)-1;
        }

        /* ====== New MariFS / B+ Tree / Heap / Process / Driver / Compositor Syscalls ====== */
        case SYS_FS_READ_OFFSET: {
            struct UserFSReadOffsetReq req;
            if (!paging_user_buffer((void *)(uintptr_t)c, sizeof(req))) return (uint32_t)-1;
            memcpy(&req, (void *)(uintptr_t)c, sizeof(req));
            if (req.length == 0) return 0;
            if (!paging_user_buffer_write(req.buf, req.length)) return (uint32_t)-1;
            int32_t got = marifs_read_offset(b, req.offset, req.buf, req.length);
            return got >= 0 ? (uint32_t)got : (uint32_t)-1;
        }
        case SYS_FS_BTREE_FIND: {
            if (!c || c > MARIFS_MAX_NAME_LEN || !paging_user_buffer((void *)(uintptr_t)b, c) ||
                !paging_user_buffer_write((void *)(uintptr_t)d, sizeof(struct UserBTreeFindResult)))
                return (uint32_t)-1;
            char qname[64];
            memcpy(qname, (void *)(uintptr_t)b, c);
            qname[c] = '\0';
            struct UserBTreeFindResult *res = (struct UserBTreeFindResult *)(uintptr_t)d;
            memset(res, 0, sizeof(*res));
            uint32_t ids[32];
            uint32_t cnt = marifs_btree_find(qname, (uint8_t)c, ids, 32u);
            struct MariFSInfo finfo;
            marifs_get_info(&finfo);
            res->count = cnt;
            res->btree_hops = finfo.btree_last_hops;
            res->btree_height = finfo.btree_height;
            for (uint32_t i = 0; i < cnt; ++i) {
                res->entry_ids[i] = ids[i];
                (void)marifs_build_path(ids[i], res->paths[i], sizeof(res->paths[i]));
            }
            return cnt;
        }
        case SYS_FS_INFO: {
            if (!paging_user_buffer_write((void *)(uintptr_t)b, sizeof(struct MariFSInfo))) return (uint32_t)-1;
            struct MariFSInfo info;
            marifs_get_info(&info);
            memcpy((void *)(uintptr_t)b, &info, sizeof(info));
            return 0;
        }
        case SYS_SBRK: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            if (!cur) return (uint32_t)-1;
            return (uint32_t)(uintptr_t)process_sbrk(cur, (int32_t)b);
        }
        case SYS_KHEAP_STATS: {
            if (!paging_user_buffer_write((void *)(uintptr_t)b, sizeof(struct UserKHeapStats))) return (uint32_t)-1;
            struct KHeapStats st;
            kheap_get_stats(&st);
            memcpy((void *)(uintptr_t)b, &st, sizeof(st));
            return 0;
        }
        case SYS_EXEC_EX: {
            struct UserExecExReq ureq;
            if (!paging_user_buffer((void *)(uintptr_t)b, sizeof(ureq))) return (uint32_t)-1;
            memcpy(&ureq, (void *)(uintptr_t)b, sizeof(ureq));
            if (!ureq.name_len || !paging_user_buffer(ureq.name, ureq.name_len)) return (uint32_t)-1;
            if (ureq.stdin_len > 0 && !paging_user_buffer(ureq.stdin_buf, ureq.stdin_len)) return (uint32_t)-1;

            const char *argv_ptrs[USER_EXEC_MAX_ARGS];
            uint32_t argc = ureq.argc > USER_EXEC_MAX_ARGS ? USER_EXEC_MAX_ARGS : ureq.argc;
            if (argc > 0) {
                if (!paging_user_buffer(ureq.argv, argc * sizeof(const char *))) return (uint32_t)-1;
                for (uint32_t i = 0; i < argc; ++i) {
                    const char *p = ureq.argv[i];
                    if (!p || !paging_user_cstring(p, 255u, NULL)) return (uint32_t)-1;
                    argv_ptrs[i] = p;
                }
            }
            struct MariFSRequest freq = {
                .buf = NULL, .name = (char *)ureq.name, .name_len = ureq.name_len,
                .parent_inode = ureq.parent_inode, .buffer_size = 0, .is_directory = false,
            };
            uint32_t new_pid = 0;
            uint32_t *pid_out = (c != 0) ? &new_pid : NULL; /* c != 0 means waitable child! */
            int32_t rc = process_create_user_process_ex(
                freq, argc, argc ? argv_ptrs : NULL,
                ureq.cwd_inode, ureq.stdin_buf, ureq.stdin_len,
                ureq.capture_stdout != 0, pid_out ? pid_out : &new_pid);
            if (rc != PROCESS_CREATE_SUCCESS) return (uint32_t)-rc;
            /* If caller passed c==0 (background), clear waitable flag so it auto-reaps */
            if (c == 0) {
                struct ProcessControlBlock *ch = process_find_by_pid(new_pid);
                if (ch) ch->metadata.waitable = false;
            }
            return new_pid;
        }
        case SYS_GET_CWD: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            return cur ? cur->metadata.cwd_inode : MARIFS_ROOT_ID;
        }
        case SYS_SET_CWD: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            if (!cur || b < MARIFS_ROOT_ID || b >= MARIFS_MAX_ENTRIES) return (uint32_t)-1;
            cur->metadata.cwd_inode = b;
            return 0;
        }
        case SYS_READ_STDIN: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            if (!cur || !paging_user_buffer_write((void *)(uintptr_t)b, c)) return (uint32_t)-1;
            if (!cur->io.stdin_buf || cur->io.stdin_pos >= cur->io.stdin_len) return 0;
            uint32_t avail = cur->io.stdin_len - cur->io.stdin_pos;
            uint32_t take = c < avail ? c : avail;
            memcpy((void *)(uintptr_t)b, cur->io.stdin_buf + cur->io.stdin_pos, take);
            cur->io.stdin_pos += take;
            return take;
        }
        case SYS_CLEAR_SCREEN:
            framebuffer_clear();
            return 0;
        case SYS_SET_WALLPAPER: {
            if (!paging_user_cstring((const char *)(uintptr_t)b, MARIFS_MAX_NAME_LEN, NULL)) return (uint32_t)-1;
            const char *wname = (const char *)(uintptr_t)b;
            if (!vbe_load_wallpaper_from_fs(wname)) return (uint32_t)-1;
            vbe_term_redraw_all();
            return 0;
        }
        case SYS_POWER: {
            if (b == 0) {
                /* Clean QEMU / Bochs / ACPI shutdown */
                out16(0x604u, 0x2000u);
                out16(0xB004u, 0x2000u);
                out16(0x4004u, 0x3400u);
                for (;;) __asm__ volatile("cli; hlt");
            } else {
                /* 8042 Keyboard controller CPU reset */
                out(0x64u, 0xFEu);
                for (;;) __asm__ volatile("cli; hlt");
            }
        }
        case SYS_SPEAKER:
            speaker_play_tone(b, c);
            return 0;
        case SYS_MOUSE_STATE: {
            if (!paging_user_buffer_write((void *)(uintptr_t)b, sizeof(struct UserMouseState))) return (uint32_t)-1;
            struct MouseState ms;
            mouse_get_state(&ms);
            struct UserMouseState ums = {
                .x = ms.x, .y = ms.y, .wheel = ms.wheel,
                .buttons = ms.buttons,
                .present = ms.present ? 1u : 0u,
                .has_wheel = ms.has_wheel ? 1u : 0u,
                ._pad = 0
            };
            memcpy((void *)(uintptr_t)b, &ums, sizeof(ums));
            return 0;
        }
        case SYS_NET_INFO: {
            if (!paging_user_buffer_write((void *)(uintptr_t)b, sizeof(struct UserNetInfo))) return (uint32_t)-1;
            net_poll();
            struct UserNetInfo ni;
            net_get_info(&ni);
            memcpy((void *)(uintptr_t)b, &ni, sizeof(ni));
            return 0;
        }
        case SYS_UDP_BIND:
            return net_udp_bind((uint16_t)b) ? 0u : (uint32_t)-1;
        case SYS_UDP_CLOSE:
            return net_udp_close((uint16_t)b) ? 0u : (uint32_t)-1;
        case SYS_UDP_SEND: {
            struct UserUDPPacket pkt;
            if (!paging_user_buffer((void *)(uintptr_t)b, sizeof(pkt))) return (uint32_t)-1;
            memcpy(&pkt, (void *)(uintptr_t)b, sizeof(pkt));
            if (pkt.length > USER_UDP_MAX_PAYLOAD) return (uint32_t)-1;
            return net_udp_send(pkt.ip, pkt.src_port, pkt.dst_port, pkt.data, pkt.length) ? 0u : (uint32_t)-1;
        }
        case SYS_UDP_RECV: {
            if (!paging_user_buffer_write((void *)(uintptr_t)c, sizeof(struct UserUDPPacket))) return (uint32_t)-1;
            struct UserUDPPacket pkt;
            int32_t r = net_udp_recv((uint16_t)b, &pkt);
            if (r == 1) memcpy((void *)(uintptr_t)c, &pkt, sizeof(pkt));
            return (uint32_t)r;
        }
        case SYS_WIN_CREATE: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            struct UserWinCreateReq req;
            if (!cur || !paging_user_buffer((void *)(uintptr_t)b, sizeof(req))) return (uint32_t)-1;
            memcpy(&req, (void *)(uintptr_t)b, sizeof(req));
            req.title[31] = '\0';
            int32_t id = compositor_create_window(cur->metadata.pid, req.x, req.y, req.width, req.height, req.title);
            return (uint32_t)id;
        }
        case SYS_WIN_PRESENT: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            uint32_t ww = 0, wh = 0;
            if (!cur || !compositor_get_window_dims(cur->metadata.pid, (int32_t)b, &ww, &wh))
                return (uint32_t)-1;
            if (!paging_user_buffer((void *)(uintptr_t)c, ww * wh * sizeof(uint32_t)))
                return (uint32_t)-1;
            return compositor_present_window(cur->metadata.pid, (int32_t)b, (const uint32_t *)(uintptr_t)c) ? 0u : (uint32_t)-1;
        }
        case SYS_WIN_DESTROY: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            if (!cur) return (uint32_t)-1;
            return compositor_destroy_window(cur->metadata.pid, (int32_t)b) ? 0u : (uint32_t)-1;
        }
        case SYS_WIN_POLL_EVENT: {
            struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
            if (!cur || !paging_user_buffer_write((void *)(uintptr_t)c, sizeof(struct UserWinEvent))) return (uint32_t)-1;
            struct UserWinEvent ev;
            bool ok = compositor_poll_event(cur->metadata.pid, (int32_t)b, &ev);
            if (ok) memcpy((void *)(uintptr_t)c, &ev, sizeof(ev));
            return ok ? 1u : 0u;
        }
        default:
            return (uint32_t)-1;
    }
}
