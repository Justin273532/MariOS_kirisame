#include "header/process/process.h"
#include "header/process/mxef.h"
#include "header/memory/paging.h"
#include "header/memory/kheap.h"
#include "header/stdlib/string.h"
#include "header/cpu/gdt.h"
#include "header/user/syscall.h"
#include "header/driver/vga.h"
#include "header/driver/sb16.h"

extern void compositor_destroy_by_pid(uint32_t pid) __attribute__((weak));

struct ProcessControlBlock _process_list[PROCESS_COUNT_MAX];
struct ProcessManagerState process_manager_state = {
    .active_process_count = 0,
    .next_pid = 1,
};

static int32_t process_list_get_inactive_index(void) {
    for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
        if (_process_list[i].metadata.state == PROCESS_STATE_INACTIVE)
            return (int32_t)i;
    }
    return -1;
}

static uint32_t process_generate_new_pid(void) {
    uint32_t pid = process_manager_state.next_pid++;
    if (pid == 0) pid = process_manager_state.next_pid++;
    return pid;
}

struct ProcessControlBlock *process_get_current_running_pcb_pointer(void) {
    for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
        if (_process_list[i].metadata.state == PROCESS_STATE_RUNNING)
            return &_process_list[i];
    }
    return NULL;
}

struct ProcessControlBlock *process_find_by_pid(uint32_t pid) {
    if (!pid) return NULL;
    for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
        if (_process_list[i].metadata.state != PROCESS_STATE_INACTIVE &&
            _process_list[i].metadata.pid == pid)
            return &_process_list[i];
    }
    return NULL;
}

uint32_t process_get_active_count(void) {
    return process_manager_state.active_process_count;
}

static bool pcb_track_page(struct ProcessControlBlock *pcb, void *vaddr) {
    struct ProcessPageNode *node = (struct ProcessPageNode *)kmalloc(sizeof(struct ProcessPageNode));
    if (!node) return false;
    node->vaddr = vaddr;
    node->next = pcb->memory.page_list_head;
    pcb->memory.page_list_head = node;
    pcb->memory.page_frame_used_count++;
    return true;
}

static void pcb_untrack_page(struct ProcessControlBlock *pcb, void *vaddr) {
    struct ProcessPageNode **pp = &pcb->memory.page_list_head;
    while (*pp) {
        if ((*pp)->vaddr == vaddr) {
            struct ProcessPageNode *victim = *pp;
            *pp = victim->next;
            kfree(victim);
            if (pcb->memory.page_frame_used_count > 0)
                pcb->memory.page_frame_used_count--;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void pcb_free_page_list(struct ProcessControlBlock *pcb) {
    struct ProcessPageNode *cur = pcb->memory.page_list_head;
    while (cur) {
        struct ProcessPageNode *nxt = cur->next;
        kfree(cur);
        cur = nxt;
    }
    pcb->memory.page_list_head = NULL;
    pcb->memory.page_frame_used_count = 0;
}

static void pcb_free_io(struct ProcessControlBlock *pcb) {
    if (pcb->io.stdin_buf) { kfree(pcb->io.stdin_buf); pcb->io.stdin_buf = NULL; }
    if (pcb->io.stdout_buf) { kfree(pcb->io.stdout_buf); pcb->io.stdout_buf = NULL; }
    pcb->io.stdin_len = pcb->io.stdin_pos = 0;
    pcb->io.stdout_cap = pcb->io.stdout_len = 0;
    pcb->io.capture_stdout = false;
}

/*
 * process_stdout_write: Appends a process's stdout bytes into a dynamically
 * growing kernel buffer (up to 2 MiB) when `capture_stdout` is enabled (for
 * shell pipelines `cmd1 | cmd2`).
 */
void process_stdout_write(struct ProcessControlBlock *pcb, const char *data, uint32_t len) {
    if (!pcb || !pcb->io.capture_stdout || !data || !len) return;
    uint32_t need = pcb->io.stdout_len + len;
    if (need > pcb->io.stdout_cap) {
        uint32_t new_cap = pcb->io.stdout_cap ? pcb->io.stdout_cap * 2u : 4096u;
        while (new_cap < need) new_cap *= 2u;
        if (new_cap > 2u * 1024u * 1024u) {
            /* Clamp at 2 MiB to avoid exhausting RAM */
            if (pcb->io.stdout_cap >= 2u * 1024u * 1024u) return;
            new_cap = 2u * 1024u * 1024u;
        }
        uint8_t *nbuf = (uint8_t *)krealloc(pcb->io.stdout_buf, new_cap);
        if (!nbuf) return;
        pcb->io.stdout_buf = nbuf;
        pcb->io.stdout_cap = new_cap;
    }
    uint32_t avail = pcb->io.stdout_cap - pcb->io.stdout_len;
    if (len > avail) len = avail;
    memcpy(pcb->io.stdout_buf + pcb->io.stdout_len, data, len);
    pcb->io.stdout_len += len;
}

/*
 * process_sbrk: Implements SYS_SBRK for user-space `umalloc`. Moves `heap_break`
 * up/down below the user stack guard, reserving new pages lazily as DEMAND_ZERO
 * (with rollback on failure) and unmapping freed pages when shrinking.
 */
void *process_sbrk(struct ProcessControlBlock *pcb, int32_t increment) {
    if (!pcb || !pcb->context.page_directory_virtual_addr)
        return (void *)(uintptr_t)-1;
    uint32_t old_brk = pcb->memory.heap_break;
    if (increment == 0) return (void *)(uintptr_t)old_brk;
    struct PageDirectory *pd = pcb->context.page_directory_virtual_addr;
    if (increment < 0) {
        uint32_t dec = 0u - (uint32_t)increment;
        if (dec > old_brk - pcb->memory.heap_start)
            return (void *)(uintptr_t)-1;
        uint32_t new_brk = old_brk - dec;
        uint32_t old_page_end = (old_brk + PAGE_FRAME_SIZE - 1u) & ~(PAGE_FRAME_SIZE - 1u);
        uint32_t new_page_end = (new_brk + PAGE_FRAME_SIZE - 1u) & ~(PAGE_FRAME_SIZE - 1u);
        for (uint32_t addr = new_page_end; addr < old_page_end; addr += PAGE_FRAME_SIZE) {
            void *va = (void *)(uintptr_t)addr;
            (void)paging_free_user_page_frame(pd, va);
            pcb_untrack_page(pcb, va);
        }
        pcb->memory.heap_break = new_brk;
        return (void *)(uintptr_t)old_brk;
    }
    uint32_t inc = (uint32_t)increment;
    uint32_t stack_guard = USER_STACK_TOP - (USER_STACK_PAGES + 16u) * PAGE_FRAME_SIZE;
    if (old_brk > stack_guard || inc > stack_guard - old_brk)
        return (void *)(uintptr_t)-1;
    uint32_t new_brk = old_brk + inc;

    uint32_t old_page_end = (old_brk + PAGE_FRAME_SIZE - 1u) & ~(PAGE_FRAME_SIZE - 1u);
    uint32_t new_page_end = (new_brk + PAGE_FRAME_SIZE - 1u) & ~(PAGE_FRAME_SIZE - 1u);

    for (uint32_t addr = old_page_end; addr < new_page_end; addr += PAGE_FRAME_SIZE) {
        void *va = (void *)(uintptr_t)addr;
        if (!paging_reserve_user_demand_page(pd, va)) {
            for (uint32_t rb = old_page_end; rb < addr; rb += PAGE_FRAME_SIZE) {
                (void)paging_free_user_page_frame(pd, (void *)(uintptr_t)rb);
                pcb_untrack_page(pcb, (void *)(uintptr_t)rb);
            }
            return (void *)(uintptr_t)-1;
        }
        if (!pcb_track_page(pcb, va)) {
            (void)paging_free_user_page_frame(pd, va);
            for (uint32_t rb = old_page_end; rb < addr; rb += PAGE_FRAME_SIZE) {
                (void)paging_free_user_page_frame(pd, (void *)(uintptr_t)rb);
                pcb_untrack_page(pcb, (void *)(uintptr_t)rb);
            }
            return (void *)(uintptr_t)-1;
        }
    }
    pcb->memory.heap_break = new_brk;
    return (void *)(uintptr_t)old_brk;
}

/*
 * load_mxef_image: Validates and loads an MXEF executable into `new_pd`.
 * - `.bss` (NOBITS) sections are reserved lazily as demand-zero RW pages.
 * - `.text`/`.rodata`/`.data` are loaded eagerly from MariFS, and non-writable
 *   sections (`.text`/`.rodata`) are locked Read-Only in hardware (PTE.RW=0).
 */
static int32_t load_mxef_image(struct PageDirectory *new_pd, struct ProcessControlBlock *new_pcb,
                               uint32_t file_id, uint32_t file_size,
                               uint32_t *out_entry, uint32_t *out_heap_start) {
    struct MXEFHeader hdr;
    if (file_size < sizeof(hdr)) return PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT;
    if (marifs_read_offset(file_id, 0, &hdr, sizeof(hdr)) != (int32_t)sizeof(hdr))
        return PROCESS_CREATE_FAIL_FS_READ_FAILURE;

    if (hdr.magic != MXEF_MAGIC || hdr.version != MXEF_VERSION ||
        hdr.section_count == 0 || hdr.section_count > MXEF_MAX_SECTIONS ||
        hdr.image_base < USER_IMAGE_BASE || hdr.image_end <= hdr.image_base ||
        hdr.image_end >= USER_STACK_TOP - USER_STACK_PAGES * PAGE_FRAME_SIZE ||
        hdr.entry < hdr.image_base || hdr.entry >= hdr.image_end) {
        return PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT;
    }

    for (uint32_t i = 0; i < hdr.section_count; ++i) {
        const struct MXEFSection *s = &hdr.sections[i];
        if ((s->vaddr & (PAGE_FRAME_SIZE - 1u)) != 0 ||
            s->vaddr < USER_IMAGE_BASE ||
            s->vaddr >= hdr.image_end ||
            s->mem_size == 0 ||
            s->mem_size > hdr.image_end - s->vaddr) {
            return PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT;
        }
        uint32_t aligned_mem = (s->mem_size + PAGE_FRAME_SIZE - 1u) & ~(PAGE_FRAME_SIZE - 1u);
        bool is_nobits = (s->flags & MXEF_FLAG_NOBITS) != 0;
        bool is_writable = (s->flags & MXEF_FLAG_WRITE) != 0;

        if (is_nobits) {
            /* Reserve .bss lazily as demand-zero RW pages */
            for (uint32_t off = 0; off < aligned_mem; off += PAGE_FRAME_SIZE) {
                void *va = (void *)(uintptr_t)(s->vaddr + off);
                if (!paging_reserve_user_demand_page(new_pd, va) || !pcb_track_page(new_pcb, va))
                    return PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;
            }
        } else {
            if (s->file_offset > file_size ||
                s->file_size > file_size - s->file_offset ||
                s->file_size > aligned_mem)
                return PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT;
            /* Allocate eager pages, copy section bytes from MariFS, then apply RO if !writable */
            for (uint32_t off = 0; off < aligned_mem; off += PAGE_FRAME_SIZE) {
                void *va = (void *)(uintptr_t)(s->vaddr + off);
                if (!paging_allocate_user_page_frame(new_pd, va) || !pcb_track_page(new_pcb, va))
                    return PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;
            }
            if (s->file_size > 0) {
                if (marifs_read_offset(file_id, s->file_offset, (void *)(uintptr_t)s->vaddr, s->file_size) != (int32_t)s->file_size)
                    return PROCESS_CREATE_FAIL_FS_READ_FAILURE;
            }
            if (!is_writable) {
                /* Hardware write-protection for .text and .rodata (CR0.WP=1 + PTE.RW=0)! */
                for (uint32_t off = 0; off < aligned_mem; off += PAGE_FRAME_SIZE) {
                    void *va = (void *)(uintptr_t)(s->vaddr + off);
                    if (!paging_set_user_page_readonly(new_pd, va))
                        return PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;
                }
            }
        }
    }

    *out_entry = hdr.entry;
    *out_heap_start = (hdr.image_end + PAGE_FRAME_SIZE - 1u) & ~(PAGE_FRAME_SIZE - 1u);
    return PROCESS_CREATE_SUCCESS;
}

/*
 * Fallback executable loader for pre-MXEF flat `USER_IMAGE_MAGIC` binaries.
 * Validates header bounds, eagerly loads file-backed pages starting at
 * `USER_IMAGE_BASE`, reserves trailing `.bss` pages lazily as DEMAND_ZERO, and
 * reports the entry point and initial page-aligned heap start.
 */
static int32_t load_legacy_image(struct PageDirectory *new_pd, struct ProcessControlBlock *new_pcb,
                                 uint32_t file_id, uint32_t file_size,
                                 uint32_t *out_entry, uint32_t *out_heap_start) {
    struct UserImageHeader header;
    if (file_size < sizeof(header)) return PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT;
    if (marifs_read_offset(file_id, 0, &header, sizeof(header)) != (int32_t)sizeof(header))
        return PROCESS_CREATE_FAIL_FS_READ_FAILURE;
    if (header.magic != USER_IMAGE_MAGIC ||
        header.file_size != file_size ||
        header.memory_size < file_size ||
        header.memory_size > USER_IMAGE_LIMIT ||
        header.entry < USER_IMAGE_BASE + sizeof(header) ||
        header.entry >= USER_IMAGE_BASE + file_size) {
        return PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT;
    }

    uint32_t loaded_size = (file_size + PAGE_FRAME_SIZE - 1u) & ~(PAGE_FRAME_SIZE - 1u);
    for (uint32_t off = 0; off < loaded_size; off += PAGE_FRAME_SIZE) {
        void *va = (void *)(uintptr_t)(USER_IMAGE_BASE + off);
        if (!paging_allocate_user_page_frame(new_pd, va) || !pcb_track_page(new_pcb, va))
            return PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;
    }
    if (marifs_read_offset(file_id, 0, (void *)USER_IMAGE_BASE, file_size) != (int32_t)file_size)
        return PROCESS_CREATE_FAIL_FS_READ_FAILURE;
    for (uint32_t off = loaded_size; off < header.memory_size; off += PAGE_FRAME_SIZE) {
        void *va = (void *)(uintptr_t)(USER_IMAGE_BASE + off);
        if (!paging_reserve_user_demand_page(new_pd, va) || !pcb_track_page(new_pcb, va))
            return PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;
    }
    *out_entry = header.entry;
    *out_heap_start = (USER_IMAGE_BASE + header.memory_size + PAGE_FRAME_SIZE - 1u) & ~(PAGE_FRAME_SIZE - 1u);
    return PROCESS_CREATE_SUCCESS;
}

/*
 * process_create_user_process_ex: Full Ring-3 process loader.
 * 1. Looks up the executable in MariFS and copies argv/stdin into kernel heap
 *    *before* switching CR3 (since caller's user pointers won't be mapped in new_pd).
 * 2. Creates a new PageDirectory, switches CR3 to it, and loads MXEF/legacy code.
 * 3. Allocates the Ring-3 stack and pushes `argc`, `argv[]`, and arg strings
 *    matching the layout expected by `crt0.s`.
 * 4. Initializes Ring-3 Context (CS=0x1B, DS/ES/FS/GS=0x23, IF=1) and marks READY.
 */
int32_t process_create_user_process_ex(struct MariFSRequest request,
                                       uint32_t argc, const char *const *argv,
                                       uint32_t cwd_inode,
                                       const void *stdin_data, uint32_t stdin_len,
                                       bool capture_stdout,
                                       uint32_t *out_pid) {
    int32_t retcode = PROCESS_CREATE_SUCCESS;
    struct PageDirectory *prev_pd = paging_get_current_page_directory_addr();
    struct PageDirectory *new_pd = NULL;

    if (process_manager_state.active_process_count >= PROCESS_COUNT_MAX)
        return PROCESS_CREATE_FAIL_MAX_PROCESS_EXCEEDED;
    if ((uintptr_t)request.buf >= KERNEL_VIRTUAL_ADDRESS_BASE)
        return PROCESS_CREATE_FAIL_INVALID_ENTRYPOINT;
    if (!request.name || !request.name_len)
        return PROCESS_CREATE_FAIL_FS_READ_FAILURE;

    char name_copy[64];
    uint32_t nlen = request.name_len < 63u ? request.name_len : 63u;
    memcpy(name_copy, request.name, nlen);
    name_copy[nlen] = '\0';
    request.name = name_copy;
    request.name_len = (uint8_t)nlen;

    struct MariFSDirItem info;
    if (marifs_lookup(request, &info) != 0 || info.file_type != FS_FT_REG_FILE ||
        info.size < 16u || info.size > 0x400000u) {
        return PROCESS_CREATE_FAIL_FS_READ_FAILURE;
    }

    /* Copy arguments into kernel heap BEFORE switching page directory! */
    if (argc > USER_EXEC_MAX_ARGS) argc = USER_EXEC_MAX_ARGS;
    char *kargs[USER_EXEC_MAX_ARGS];
    uint32_t karg_lens[USER_EXEC_MAX_ARGS];
    uint32_t actual_argc = 0;
    uint32_t argv_bytes = 0;
    if (argc > 0 && argv != NULL) {
        for (uint32_t i = 0; i < argc; ++i) {
            const char *s = argv[i];
            if (!s) break;
            uint32_t slen = 0;
            while (s[slen] && slen < 255u) ++slen;
            kargs[actual_argc] = (char *)kmalloc(slen + 1u);
            if (!kargs[actual_argc]) {
                for (uint32_t j = 0; j < actual_argc; ++j) kfree(kargs[j]);
                return PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;
            }
            memcpy(kargs[actual_argc], s, slen);
            kargs[actual_argc][slen] = '\0';
            karg_lens[actual_argc] = slen + 1u;
            argv_bytes += slen + 1u;
            ++actual_argc;
        }
    } else {
        kargs[0] = (char *)kmalloc(nlen + 1u);
        if (!kargs[0]) return PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;
        memcpy(kargs[0], name_copy, nlen + 1u);
        karg_lens[0] = nlen + 1u;
        argv_bytes = nlen + 1u;
        actual_argc = 1;
    }
    if (argv_bytes + (actual_argc + 4u) * 4u + 16u > (USER_STACK_PAGES - 1u) * PAGE_FRAME_SIZE) {
        for (uint32_t j = 0; j < actual_argc; ++j) kfree(kargs[j]);
        return PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;
    }

    uint8_t *kstdin = NULL;
    if (stdin_data && stdin_len > 0) {
        kstdin = (uint8_t *)kmalloc(stdin_len);
        if (!kstdin) {
            for (uint32_t j = 0; j < actual_argc; ++j) kfree(kargs[j]);
            return PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;
        }
        memcpy(kstdin, stdin_data, stdin_len);
    }

    int32_t p_index = process_list_get_inactive_index();
    if (p_index < 0) {
        for (uint32_t j = 0; j < actual_argc; ++j) kfree(kargs[j]);
        if (kstdin) kfree(kstdin);
        return PROCESS_CREATE_FAIL_MAX_PROCESS_EXCEEDED;
    }

    new_pd = paging_create_new_page_directory();
    if (!new_pd) {
        for (uint32_t j = 0; j < actual_argc; ++j) kfree(kargs[j]);
        if (kstdin) kfree(kstdin);
        return PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;
    }

    struct ProcessControlBlock *parent = process_get_current_running_pcb_pointer();
    struct ProcessControlBlock *new_pcb = &_process_list[p_index];
    memset(new_pcb, 0, sizeof(*new_pcb));

    /* Switch to new process page directory */
    paging_use_page_directory(new_pd);

    /* Peek 4-byte magic to choose MXEF vs legacy loader */
    uint32_t magic = 0;
    uint32_t entry_point = 0;
    uint32_t heap_start = 0;
    if (marifs_read_offset(info.inode, 0, &magic, sizeof(magic)) != (int32_t)sizeof(magic)) {
        retcode = PROCESS_CREATE_FAIL_FS_READ_FAILURE;
        goto cleanup;
    }
    if (magic == MXEF_MAGIC) {
        retcode = load_mxef_image(new_pd, new_pcb, info.inode, info.size, &entry_point, &heap_start);
    } else {
        retcode = load_legacy_image(new_pd, new_pcb, info.inode, info.size, &entry_point, &heap_start);
    }
    if (retcode != PROCESS_CREATE_SUCCESS)
        goto cleanup;

    /* Allocate user call stack below USER_STACK_TOP */
    for (uint32_t i = 1; i <= USER_STACK_PAGES; ++i) {
        void *vaddr = (void *)(uintptr_t)(USER_STACK_TOP - i * PAGE_FRAME_SIZE);
        if (!paging_allocate_user_page_frame(new_pd, vaddr) || !pcb_track_page(new_pcb, vaddr)) {
            retcode = PROCESS_CREATE_FAIL_NOT_ENOUGH_MEMORY;
            goto cleanup;
        }
    }

    /* Push argc / argv strings & pointer array onto new process's Ring-3 stack! */
    uint32_t sp = USER_STACK_TOP;
    uint32_t arg_ptrs[USER_EXEC_MAX_ARGS];
    for (int32_t i = (int32_t)actual_argc - 1; i >= 0; --i) {
        sp -= karg_lens[i];
        memcpy((void *)(uintptr_t)sp, kargs[i], karg_lens[i]);
        arg_ptrs[i] = sp;
    }
    sp &= ~3u; /* 4-byte align */
    /* NULL-terminated char *argv[] array */
    sp -= 4u;
    *(uint32_t *)(uintptr_t)sp = 0u;
    for (int32_t i = (int32_t)actual_argc - 1; i >= 0; --i) {
        sp -= 4u;
        *(uint32_t *)(uintptr_t)sp = arg_ptrs[i];
    }
    uint32_t argv_user_ptr = sp;
    /* crt0.s expects [esp+0] = argc, [esp+4] = argv */
    sp -= 4u;
    *(uint32_t *)(uintptr_t)sp = argv_user_ptr;
    sp -= 4u;
    *(uint32_t *)(uintptr_t)sp = actual_argc;

    /* Initialize initial process CPU context (Ring 3) */
    uint32_t user_data_sel = GDT_USER_DATA_SEGMENT_SELECTOR | 0x3u;
    new_pcb->context.cpu.segment.ds = user_data_sel;
    new_pcb->context.cpu.segment.es = user_data_sel;
    new_pcb->context.cpu.segment.fs = user_data_sel;
    new_pcb->context.cpu.segment.gs = user_data_sel;
    new_pcb->context.cpu.stack.esp  = sp;
    new_pcb->context.cpu.stack.ebp  = sp;
    new_pcb->context.eip            = entry_point;
    new_pcb->context.eflags         = CPU_EFLAGS_BASE_FLAG | CPU_EFLAGS_FLAG_INTERRUPT_ENABLE;
    new_pcb->context.page_directory_virtual_addr = new_pd;

    /* Dynamic heap metadata */
    new_pcb->memory.heap_start = heap_start;
    new_pcb->memory.heap_break = heap_start;

    /* Pipe / CWD / Metadata */
    new_pcb->metadata.pid = process_generate_new_pid();
    new_pcb->metadata.parent_pid = parent ? parent->metadata.pid : 0;
    new_pcb->metadata.cwd_inode = cwd_inode ? cwd_inode : (parent ? parent->metadata.cwd_inode : MARIFS_ROOT_ID);
    new_pcb->metadata.waitable = (out_pid != NULL);
    uint32_t copy_len = nlen < (PROCESS_NAME_LENGTH_MAX - 1u) ? nlen : (PROCESS_NAME_LENGTH_MAX - 1u);
    memcpy(new_pcb->metadata.name, name_copy, copy_len);
    new_pcb->metadata.name[copy_len] = '\0';
    new_pcb->metadata.state = PROCESS_STATE_READY;

    new_pcb->io.stdin_buf = kstdin;
    new_pcb->io.stdin_len = kstdin ? stdin_len : 0;
    new_pcb->io.stdin_pos = 0;
    new_pcb->io.capture_stdout = capture_stdout;
    kstdin = NULL; /* ownership transferred */

    ++process_manager_state.active_process_count;
    if (out_pid) *out_pid = new_pcb->metadata.pid;

    paging_use_page_directory(prev_pd);
    for (uint32_t j = 0; j < actual_argc; ++j) kfree(kargs[j]);
    return PROCESS_CREATE_SUCCESS;

cleanup:
    paging_use_page_directory(prev_pd);
    pcb_free_page_list(new_pcb);
    pcb_free_io(new_pcb);
    if (new_pd)
        (void)paging_free_page_directory(new_pd);
    memset(new_pcb, 0, sizeof(*new_pcb));
    for (uint32_t j = 0; j < actual_argc; ++j) kfree(kargs[j]);
    if (kstdin) kfree(kstdin);
    return retcode;
}

int32_t process_create_user_process(struct MariFSRequest request) {
    return process_create_user_process_ex(request, 0, NULL, MARIFS_ROOT_ID, NULL, 0, false, NULL);
}

static void wake_waiting_parent(uint32_t child_pid) {
    for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
        struct ProcessControlBlock *p = &_process_list[i];
        if (p->metadata.state == PROCESS_STATE_BLOCKED &&
            p->metadata.waiting_on_pid == child_pid) {
            p->metadata.waiting_on_pid = 0;
            p->metadata.state = PROCESS_STATE_READY;
        }
    }
}

/*
 * release_process_resources: Tears down hardware/kernel resources owned by a
 * dying process (VGA graphics mode + SB16 audio if owned, GUI windows, tracked
 * user pages, and the process's PageDirectory after switching CR3 back to kernel).
 */
static void release_process_resources(struct ProcessControlBlock *pcb) {
    uint32_t pid = pcb->metadata.pid;
    if (vga_get_owner_pid() == pid) {
        vga_exit_mode13h();
        sb16_stop();
    }
    if (compositor_destroy_by_pid)
        compositor_destroy_by_pid(pid);
    pcb_free_page_list(pcb);
    struct PageDirectory *pd = pcb->context.page_directory_virtual_addr;
    if (pd && paging_get_current_page_directory_addr() == pd)
        paging_use_page_directory(&_paging_kernel_page_directory);
    if (pd)
        (void)paging_free_page_directory(pd);
    pcb->context.page_directory_virtual_addr = NULL;
}

/*
 * process_exit_current: Handles SYS_EXIT for the currently running process.
 * Releases memory/devices immediately; if a parent may `waitpid` or read
 * captured stdout, transitions to ZOMBIE and wakes the parent, else frees PCB.
 */
void process_exit_current(int32_t exit_code) {
    struct ProcessControlBlock *cur = process_get_current_running_pcb_pointer();
    if (!cur) return;
    uint32_t pid = cur->metadata.pid;
    uint32_t parent_pid = cur->metadata.parent_pid;
    cur->metadata.exit_code = exit_code;

    /* Check if parent is alive and might waitpid (or capture stdout) */
    struct ProcessControlBlock *parent = process_find_by_pid(parent_pid);
    bool keep_zombie = (parent != NULL) &&
                       (cur->metadata.waitable || parent->metadata.waiting_on_pid == pid || cur->io.capture_stdout);

    release_process_resources(cur);

    if (keep_zombie) {
        if (cur->io.stdin_buf) { kfree(cur->io.stdin_buf); cur->io.stdin_buf = NULL; cur->io.stdin_len = 0; }
        cur->metadata.state = PROCESS_STATE_ZOMBIE;
        wake_waiting_parent(pid);
    } else {
        pcb_free_io(cur);
        memset(cur, 0, sizeof(*cur));
        if (process_manager_state.active_process_count > 0)
            --process_manager_state.active_process_count;
        wake_waiting_parent(pid);
    }
}

/*
 * process_reap_zombie: Collects a ZOMBIE child's exit code and captured stdout
 * buffer (for pipelines) and frees its PCB slot. Returns 1 if still running.
 */
int32_t process_reap_zombie(uint32_t child_pid, int32_t *out_status,
                            void *stdout_dst, uint32_t stdout_cap, uint32_t *stdout_len_out) {
    struct ProcessControlBlock *child = process_find_by_pid(child_pid);
    if (!child) return -1;
    if (child->metadata.state != PROCESS_STATE_ZOMBIE) return 1; /* still running */

    if (out_status) *out_status = child->metadata.exit_code;
    if (stdout_len_out) *stdout_len_out = 0;
    if (stdout_dst && stdout_cap > 0 && child->io.stdout_buf && child->io.stdout_len > 0) {
        uint32_t copy_n = child->io.stdout_len < stdout_cap ? child->io.stdout_len : stdout_cap;
        memcpy(stdout_dst, child->io.stdout_buf, copy_n);
        if (stdout_len_out) *stdout_len_out = copy_n;
    }
    pcb_free_io(child);
    memset(child, 0, sizeof(*child));
    if (process_manager_state.active_process_count > 0)
        --process_manager_state.active_process_count;
    return 0;
}

/*
 * Terminates a process by `pid` (used by `SYS_KILL`, Ctrl+C interrupt handling,
 * and Ring-3 CPU exception containment). Releases all hardware/memory resources,
 * transitions to ZOMBIE with exit code `-1` if a parent is waiting to reap it
 * (waking that parent), or immediately clears the PCB slot otherwise.
 */
bool process_destroy(uint32_t pid) {
    for (uint32_t i = 0; i < PROCESS_COUNT_MAX; ++i) {
        struct ProcessControlBlock *pcb = &_process_list[i];
        if (pcb->metadata.state == PROCESS_STATE_INACTIVE || pcb->metadata.pid != pid)
            continue;
        uint32_t parent_pid = pcb->metadata.parent_pid;
        struct ProcessControlBlock *parent = process_find_by_pid(parent_pid);
        bool keep_zombie = (parent != NULL && (pcb->metadata.waitable || parent->metadata.waiting_on_pid == pid));

        release_process_resources(pcb);
        if (keep_zombie) {
            pcb->metadata.exit_code = -1;
            pcb->metadata.state = PROCESS_STATE_ZOMBIE;
            wake_waiting_parent(pid);
        } else {
            pcb_free_io(pcb);
            memset(pcb, 0, sizeof(*pcb));
            if (process_manager_state.active_process_count > 0)
                --process_manager_state.active_process_count;
            wake_waiting_parent(pid);
        }
        return true;
    }
    return false;
}
