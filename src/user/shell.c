#include "user/lib/userlib.h"

#define SHELL_USERNAME "DaffaMT"
#define SHELL_HOSTNAME "MariOS"
#define LINE_CAP       512u
#define PATH_STR_CAP   1024u
#define SCROLL_MAX     512u
#define TERM_VIEW_ROWS 27u
#define TERM_VIEW_COLS 80u

/* ============================================================================
 *  1. Dynamic Heap-Backed PATH Array (Book 4.3.5 + Bonus IV.1)
 * ============================================================================ */
struct PathArray {
    char   **items;
    uint32_t size;
    uint32_t capacity;
};

static struct PathArray env_path = { NULL, 0, 0 };
static uint32_t cwd = MARIFS_ROOT_ID;
static char     cwd_path[PATH_STR_CAP];

static void path_ensure_cap(uint32_t need) {
    if (env_path.capacity >= need) return;
    uint32_t ncap = env_path.capacity ? env_path.capacity * 2u : 4u;
    while (ncap < need) ncap *= 2u;
    char **nitems = (char **)urealloc(env_path.items, ncap * sizeof(char *));
    if (!nitems) return;
    env_path.items = nitems;
    env_path.capacity = ncap;
}

static void path_clear(void) {
    for (uint32_t i = 0; i < env_path.size; ++i) ufree(env_path.items[i]);
    env_path.size = 0;
}

static bool path_contains(const char *dir) {
    for (uint32_t i = 0; i < env_path.size; ++i)
        if (u_streq(env_path.items[i], dir)) return true;
    return false;
}

static void path_push(const char *dir) {
    uint32_t n = u_strlen(dir);
    if (!n || path_contains(dir)) return;
    path_ensure_cap(env_path.size + 1u);
    if (env_path.size >= env_path.capacity) return;
    char *copy = (char *)umalloc(n + 1u);
    if (!copy) return;
    memcpy(copy, dir, n + 1u);
    env_path.items[env_path.size++] = copy;
}

static bool path_remove(const char *dir) {
    for (uint32_t i = 0; i < env_path.size; ++i) {
        if (u_streq(env_path.items[i], dir)) {
            ufree(env_path.items[i]);
            for (uint32_t j = i; j + 1u < env_path.size; ++j)
                env_path.items[j] = env_path.items[j + 1u];
            env_path.size--;
            return true;
        }
    }
    return false;
}

static void path_save_to_fs(void) {
    /* Ensure /etc exists and write /etc/path persistently into MariFS */
    struct MariFSDirItem etc_dir;
    if (u_fs_lookup(MARIFS_ROOT_ID, "etc", &etc_dir) != 0) {
        struct MariFSRequest mreq = {
            .buf = NULL, .name = "etc", .name_len = 3,
            .parent_inode = MARIFS_ROOT_ID, .buffer_size = 0, .is_directory = true
        };
        (void)user_syscall(SYS_WRITE, (uintptr_t)&mreq, 0, 0);
        if (u_fs_lookup(MARIFS_ROOT_ID, "etc", &etc_dir) != 0) return;
    }
    uint32_t total = 0;
    for (uint32_t i = 0; i < env_path.size; ++i)
        total += u_strlen(env_path.items[i]) + 1u;
    char *buf = (char *)umalloc(total + 2u);
    if (!buf) return;
    uint32_t pos = 0;
    for (uint32_t i = 0; i < env_path.size; ++i) {
        uint32_t len = u_strlen(env_path.items[i]);
        memcpy(buf + pos, env_path.items[i], len);
        pos += len;
        buf[pos++] = '\n';
    }
    (void)u_fs_write_file(etc_dir.inode, "path", buf, pos, true);
    ufree(buf);
}

static void path_load_from_fs(void) {
    path_clear();
    uint32_t sz = 0;
    uint8_t *data = u_fs_read_all(MARIFS_ROOT_ID, "/etc/path", &sz);
    if (data && sz > 0) {
        uint32_t pos = 0;
        while (pos < sz) {
            uint32_t start = pos;
            while (pos < sz && data[pos] != '\n' && data[pos] != ':' && data[pos] != '\r') ++pos;
            uint32_t len = pos - start;
            if (len > 0 && len < 255u) {
                char seg[256];
                memcpy(seg, data + start, len);
                seg[len] = '\0';
                path_push(seg);
            }
            while (pos < sz && (data[pos] == '\n' || data[pos] == ':' || data[pos] == '\r')) ++pos;
        }
        ufree(data);
    }
    if (env_path.size == 0) {
        path_push("/bin");
        path_push("/");
        path_save_to_fs();
    }
}

/* ============================================================================
 *  2. Dynamic Heap-Backed Command History (Up / Down Arrows, Bonus III.2)
 * ============================================================================ */
static char   **hist_items = NULL;
static uint32_t hist_size = 0;
static uint32_t hist_cap  = 0;

static void history_push(const char *cmd) {
    uint32_t n = u_strlen(cmd);
    if (!n) return;
    if (hist_size > 0 && u_streq(hist_items[hist_size - 1u], cmd)) return;
    if (hist_size >= hist_cap) {
        uint32_t ncap = hist_cap ? hist_cap * 2u : 16u;
        char **ni = (char **)urealloc(hist_items, ncap * sizeof(char *));
        if (!ni) return;
        hist_items = ni;
        hist_cap = ncap;
    }
    char *copy = (char *)umalloc(n + 1u);
    if (!copy) return;
    memcpy(copy, cmd, n + 1u);
    hist_items[hist_size++] = copy;
}

/* ============================================================================
 *  3. Full-Color Kernel Scrollback (PageUp / PageDown / Mouse Wheel, Bonus III.3)
 * ============================================================================ */
static int32_t last_mouse_wheel = 0;

static void sync_mouse_wheel(void) {
    struct UserMouseState ms;
    if (user_syscall(SYS_MOUSE_STATE, (uintptr_t)&ms, 0, 0) == 0)
        last_mouse_wheel = ms.wheel;
}

static int32_t poll_mouse_wheel_delta(void) {
    struct UserMouseState ms;
    if (user_syscall(SYS_MOUSE_STATE, (uintptr_t)&ms, 0, 0) != 0) return 0;
    int32_t delta = ms.wheel - last_mouse_wheel;
    last_mouse_wheel = ms.wheel;
    return delta;
}

static uint8_t *sh_cap_buf = NULL;
static uint32_t sh_cap_len = 0;
static uint32_t sh_cap_cap = 0;

static void sh_puts_color(const char *s, uint32_t len, uint8_t color) {
    if (sh_cap_buf && s && len) {
        if (sh_cap_len + len > sh_cap_cap) {
            uint32_t ncap = sh_cap_cap ? sh_cap_cap * 2u : 4096u;
            while (ncap < sh_cap_len + len && ncap < 65536u) ncap *= 2u;
            if (ncap > 65536u) ncap = 65536u;
            if (ncap > sh_cap_cap) {
                uint8_t *nb = (uint8_t *)urealloc(sh_cap_buf, ncap);
                if (nb) { sh_cap_buf = nb; sh_cap_cap = ncap; }
            }
        }
        uint32_t avail = sh_cap_cap > sh_cap_len ? sh_cap_cap - sh_cap_len : 0u;
        uint32_t take = len < avail ? len : avail;
        if (take) {
            memcpy(sh_cap_buf + sh_cap_len, s, take);
            sh_cap_len += take;
        }
        return;
    }
    u_puts_len(s, len, color);
}

static void sh_text_color(const char *s, uint8_t color) {
    sh_puts_color(s, u_strlen(s), color);
}

static void sh_text(const char *s) { sh_text_color(s, U_COLOR_WHITE); }

static void sh_putc(char c, uint8_t color) {
    if (sh_cap_buf) {
        sh_puts_color(&c, 1u, color);
        return;
    }
    u_putc_color(c, color);
}

static void sh_put_u32(uint32_t val, uint8_t color) {
    char buf[16], out[16];
    uint32_t n = 0;
    do { buf[n++] = (char)('0' + (val % 10u)); val /= 10u; } while (val);
    for (uint32_t i = 0; i < n; ++i) out[i] = buf[n - 1u - i];
    sh_puts_color(out, n, color);
}

static void sh_put_hex(uint32_t val, uint8_t color) {
    static const char hx[] = "0123456789ABCDEF";
    char out[10];
    out[0] = '0'; out[1] = 'x';
    for (int i = 0; i < 8; ++i)
        out[2 + i] = hx[(val >> ((7 - i) * 4)) & 0xFu];
    sh_puts_color(out, 10u, color);
}

/*
 * Interactive full-color terminal scrollback viewer. Requests the kernel VBE
 * console to shift its viewport into the 512-line history ring on mouse wheel,
 * PageUp/PageDown, or Up/Down keys, and returns to the live prompt on Esc/Enter
 * or when scrolled all the way back to offset 0.
 */
static void enter_scrollback_viewer(int32_t initial_step) {
    /* Scroll directly inside kernel VBE framebuffer: preserves 100% of original colors! */
    int32_t cur_off = user_syscall(SYS_TERM_SCROLL, (uint32_t)initial_step, 0, 0);
    if (cur_off <= 0) return;

    for (;;) {
        int32_t wdelta = poll_mouse_wheel_delta();
        if (wdelta < 0) {
            /* Mouse wheel UP -> older lines */
            cur_off = user_syscall(SYS_TERM_SCROLL, (uint32_t)(-wdelta * 3), 0, 0);
        } else if (wdelta > 0) {
            /* Mouse wheel DOWN -> newer lines; exits automatically at live bottom (0) */
            cur_off = user_syscall(SYS_TERM_SCROLL, (uint32_t)(-wdelta * 3), 0, 0);
            if (cur_off <= 0) return;
        }

        struct UserKeyEvent ev;
        if (user_syscall(SYS_READ_KEY, (uintptr_t)&ev, 0, 0) == 1 && ev.pressed) {
            if (ev.key == USER_KEY_PAGE_UP) {
                cur_off = user_syscall(SYS_TERM_SCROLL, 10u, 0, 0);
            } else if (ev.key == USER_KEY_UP) {
                cur_off = user_syscall(SYS_TERM_SCROLL, 1u, 0, 0);
            } else if (ev.key == USER_KEY_PAGE_DOWN) {
                cur_off = user_syscall(SYS_TERM_SCROLL, (uint32_t)-10, 0, 0);
                if (cur_off <= 0) return;
            } else if (ev.key == USER_KEY_DOWN) {
                cur_off = user_syscall(SYS_TERM_SCROLL, (uint32_t)-1, 0, 0);
                if (cur_off <= 0) return;
            } else if (ev.key == USER_KEY_ESCAPE || ev.key == USER_KEY_ENTER ||
                       ev.character == 'q' || ev.character == 'Q') {
                (void)user_syscall(SYS_TERM_SCROLL, (uint32_t)-999999, 0, 0);
                return;
            }
        }
        (void)user_syscall(SYS_YIELD, 0, 0, 0);
    }
}

/* ============================================================================
 *  4. CWD & Prompt Helpers
 * ============================================================================ */
/*
 * Rebuilds the human-readable `cwd_path` string (e.g. `/bin`) by climbing `..`
 * links up to root and matching each inode in its parent's listing, then syncs
 * the numeric `cwd` inode to the kernel PCB via `SYS_SET_CWD`.
 */
static bool refresh_cwd(void) {
    uint32_t inode = cwd, pos = PATH_STR_CAP - 1u;
    cwd_path[pos] = '\0';
    for (uint32_t depth = 0; inode != MARIFS_ROOT_ID; ++depth) {
        struct MariFSDirItem up, child;
        if (depth >= MARIFS_MAX_ENTRIES || u_fs_lookup(inode, "..", &up) != 0) return false;
        bool found = false;
        for (uint32_t idx = 0;; ++idx) {
            int32_t r = u_fs_list(up.inode, idx, &child);
            if (r != 0) break;
            if (child.inode == inode) { found = true; break; }
        }
        if (!found || pos < (uint32_t)child.name_len + 1u) return false;
        pos -= child.name_len;
        memcpy(cwd_path + pos, child.name, child.name_len);
        cwd_path[--pos] = '/';
        inode = up.inode;
    }
    if (pos == PATH_STR_CAP - 1u) cwd_path[--pos] = '/';
    memmove(cwd_path, cwd_path + pos, PATH_STR_CAP - pos);
    (void)user_syscall(SYS_SET_CWD, cwd, 0, 0);
    return true;
}

static void print_prompt(void) {
    sh_text_color(SHELL_USERNAME "@" SHELL_HOSTNAME, U_COLOR_GREEN);
    sh_text_color(":", U_COLOR_WHITE);
    sh_text_color(cwd_path, U_COLOR_BLUE);
    sh_text_color("$ ", U_COLOR_WHITE);
}

/* ============================================================================
 *  5. Executable Lookup via Dynamic PATH + Tab Autocomplete (Bonus III.4)
 * ============================================================================ */
static const char *const builtins[] = {
    "cd", "export", "pathdump", "history", "clear", "sh", "waifu", "help", "exec", "exit", NULL
};

/*
 * Resolves a command name to its `(parent_inode, filename)` in MariFS. Commands
 * containing `/` are looked up directly relative to `cwd`; bare names are
 * searched in order across every directory listed in the heap-backed `PATH` array.
 */
static bool resolve_executable(const char *cmd, uint32_t *out_parent, char out_name[256]) {
    /* If command contains '/', resolve directly */
    bool has_slash = false;
    for (uint32_t i = 0; cmd[i]; ++i) if (cmd[i] == '/') { has_slash = true; break; }
    if (has_slash) {
        struct MariFSDirItem info;
        if (u_fs_parent_path(cwd, cmd, out_parent, out_name) == 0 &&
            u_fs_lookup(*out_parent, out_name, &info) == 0 &&
            info.file_type == FS_FT_REG_FILE)
            return true;
        return false;
    }
    /* Search each directory in dynamic PATH array */
    for (uint32_t i = 0; i < env_path.size; ++i) {
        struct MariFSDirItem dir_item, exe_item;
        if (u_fs_resolve(MARIFS_ROOT_ID, env_path.items[i], &dir_item) != 0 ||
            dir_item.file_type != FS_FT_DIR)
            continue;
        if (u_fs_lookup(dir_item.inode, cmd, &exe_item) == 0 &&
            exe_item.file_type == FS_FT_REG_FILE) {
            *out_parent = dir_item.inode;
            uint32_t n = u_strlen(cmd);
            memcpy(out_name, cmd, n + 1u);
            return true;
        }
    }
    return false;
}

/*
 * Performs Bash-style Tab autocompletion on the current word in `line`. Gathers
 * unique candidates from shell built-ins, `PATH` executables (for the first word),
 * and the target directory, auto-completes a unique match or longest common
 * prefix, or prints all matching options and redraws the prompt.
 */
static void handle_tab_autocomplete(char *line, uint32_t *len_ptr) {
    uint32_t len = *len_ptr;
    line[len] = '\0';

    /* Locate start of current word */
    uint32_t wstart = len;
    while (wstart > 0 && line[wstart - 1u] != ' ' && line[wstart - 1u] != '|') --wstart;
    bool is_first_word = (wstart == 0);
    if (!is_first_word) {
        /* Check if only spaces precede wstart */
        bool only_sp = true;
        for (uint32_t i = 0; i < wstart; ++i) {
            if (line[i] != ' ') { only_sp = false; break; }
        }
        if (only_sp) is_first_word = true;
    }

    const char *word = line + wstart;
    uint32_t wlen = len - wstart;

    char matches[48][64];
    bool is_dir[48];
    uint32_t mcount = 0;

    /* Helper lambda-style duplicate check */
    #define ADD_MATCH(nm, dirflag) do { \
        if (mcount < 48u && u_strstarts((nm), prefix)) { \
            bool dup = false; \
            for (uint32_t _k = 0; _k < mcount; ++_k) \
                if (u_streq(matches[_k], (nm))) { dup = true; break; } \
            if (!dup) { \
                uint32_t _l = u_strlen(nm); if (_l > 62u) _l = 62u; \
                memcpy(matches[mcount], (nm), _l); matches[mcount][_l] = '\0'; \
                is_dir[mcount] = (dirflag); \
                ++mcount; \
            } \
        } \
    } while (0)

    const char *prefix = word;
    uint32_t search_dir = cwd;
    uint32_t slash_pos = 0;
    bool has_subpath = false;

    for (uint32_t i = 0; i < wlen; ++i) {
        if (word[i] == '/') { slash_pos = i; has_subpath = true; }
    }
    if (has_subpath) {
        char dir_part[256];
        uint32_t dlen = slash_pos == 0 ? 1u : slash_pos;
        if (dlen < sizeof(dir_part)) {
            memcpy(dir_part, word, dlen);
            dir_part[dlen] = '\0';
            struct MariFSDirItem di;
            if (u_fs_resolve(cwd, dir_part, &di) == 0 && di.file_type == FS_FT_DIR)
                search_dir = di.inode;
            else
                return;
        }
        prefix = word + slash_pos + 1u;
    }

    if (is_first_word && !has_subpath) {
        /* Search built-ins */
        for (uint32_t i = 0; builtins[i]; ++i)
            ADD_MATCH(builtins[i], false);
        /* Search all PATH directories */
        for (uint32_t pi = 0; pi < env_path.size; ++pi) {
            struct MariFSDirItem di;
            if (u_fs_resolve(MARIFS_ROOT_ID, env_path.items[pi], &di) != 0 || di.file_type != FS_FT_DIR)
                continue;
            struct MariFSDirItem ch;
            for (uint32_t idx = 0; u_fs_list(di.inode, idx, &ch) == 0; ++idx) {
                if (ch.file_type == FS_FT_REG_FILE)
                    ADD_MATCH(ch.name, false);
            }
        }
    }

    /* Always also search files/folders in search_dir */
    struct MariFSDirItem ch;
    for (uint32_t idx = 0; u_fs_list(search_dir, idx, &ch) == 0; ++idx)
        ADD_MATCH(ch.name, ch.file_type == FS_FT_DIR);

    #undef ADD_MATCH
    if (mcount == 0) return;

    uint32_t plen = u_strlen(prefix);
    if (mcount == 1u) {
        const char *m = matches[0];
        uint32_t mlen = u_strlen(m);
        for (uint32_t i = plen; i < mlen && len + 2u < LINE_CAP; ++i) {
            line[len++] = m[i];
            sh_putc(m[i], U_COLOR_WHITE);
        }
        if (is_dir[0] && len + 1u < LINE_CAP) {
            line[len++] = '/';
            sh_putc('/', U_COLOR_WHITE);
        } else if (is_first_word && len + 1u < LINE_CAP) {
            line[len++] = ' ';
            sh_putc(' ', U_COLOR_WHITE);
        }
        line[len] = '\0';
        *len_ptr = len;
        return;
    }

    /* Multiple matches: extend longest common prefix, then list candidates */
    uint32_t lcp = u_strlen(matches[0]);
    for (uint32_t i = 1u; i < mcount; ++i) {
        uint32_t j = 0;
        while (j < lcp && matches[0][j] && matches[0][j] == matches[i][j]) ++j;
        lcp = j;
    }
    if (lcp > plen) {
        for (uint32_t i = plen; i < lcp && len + 1u < LINE_CAP; ++i) {
            line[len++] = matches[0][i];
            sh_putc(matches[0][i], U_COLOR_WHITE);
        }
        line[len] = '\0';
        *len_ptr = len;
        return;
    }

    sh_putc('\n', U_COLOR_WHITE);
    for (uint32_t i = 0; i < mcount; ++i) {
        sh_text_color(matches[i], is_dir[i] ? U_COLOR_BLUE : U_COLOR_CYAN);
        if (is_dir[i]) sh_putc('/', U_COLOR_BLUE);
        sh_text("  ");
    }
    sh_putc('\n', U_COLOR_WHITE);
    print_prompt();
    sh_puts_color(line, len, U_COLOR_WHITE);
}

/* ============================================================================
 *  6. Command Execution Engine (Built-ins + External MXEF + Pipelines + Scripts)
 * ============================================================================ */
static void execute_line(char *raw_line, uint32_t depth);

/*
 * Reads a `.sh` script from MariFS and executes each non-blank, non-`#`-comment
 * line sequentially via `execute_line`, enforcing a recursion depth limit of 8
 * so self-invoking scripts cannot overflow the user stack.
 */
static int32_t run_script_file(const char *path, uint32_t depth) {
    if (depth > 8u) { sh_text_color("error: script recursion limit\n", U_COLOR_RED); return -1; }
    uint32_t sz = 0;
    uint8_t *buf = u_fs_read_all(cwd, path, &sz);
    if (!buf) {
        sh_text_color("error: cannot open script: ", U_COLOR_RED);
        sh_text_color(path, U_COLOR_RED);
        sh_putc('\n', U_COLOR_RED);
        return -1;
    }
    uint32_t pos = 0;
    char lbuf[LINE_CAP];
    while (pos < sz) {
        uint32_t l = 0;
        while (pos < sz && buf[pos] != '\n' && buf[pos] != '\r') {
            if (l + 1u < LINE_CAP) lbuf[l++] = (char)buf[pos];
            ++pos;
        }
        lbuf[l] = '\0';
        while (pos < sz && (buf[pos] == '\n' || buf[pos] == '\r')) ++pos;
        /* Skip leading spaces & # comments */
        uint32_t s = 0;
        while (lbuf[s] == ' ' || lbuf[s] == '\t') ++s;
        if (lbuf[s] == '\0' || lbuf[s] == '#') continue;
        execute_line(lbuf + s, depth + 1u);
    }
    ufree(buf);
    return 0;
}

static bool handle_builtin(uint32_t argc, char **argv, uint32_t depth) {
    if (u_streq(argv[0], "cd")) {
        if (argc != 2u) { sh_text_color("usage: cd <directory>\n", U_COLOR_RED); return true; }
        struct MariFSDirItem target;
        if (u_fs_resolve(cwd, argv[1], &target) != 0 || target.file_type != FS_FT_DIR) {
            sh_text_color("error: directory not found\n", U_COLOR_RED);
            return true;
        }
        cwd = target.inode;
        (void)refresh_cwd();
        return true;
    }
    if (u_streq(argv[0], "clear")) {
        (void)user_syscall(SYS_CLEAR_SCREEN, 0, 0, 0);
        return true;
    }
    if (u_streq(argv[0], "exit")) {
        sh_text_color("Exiting MariOS_kirisame...\n", U_COLOR_YELLOW);
        (void)user_syscall(SYS_POWER, 0, 0, 0);
        return true;
    }
    if (u_streq(argv[0], "history")) {
        for (uint32_t i = 0; i < hist_size; ++i) {
            sh_put_u32(i + 1u, U_COLOR_YELLOW);
            sh_text("  ");
            sh_text(hist_items[i]);
            sh_putc('\n', U_COLOR_WHITE);
        }
        return true;
    }
    if (u_streq(argv[0], "export")) {
        if (argc == 1u) {
            sh_text_color("PATH=", U_COLOR_YELLOW);
            for (uint32_t i = 0; i < env_path.size; ++i) {
                if (i) sh_putc(':', U_COLOR_WHITE);
                sh_text_color(env_path.items[i], U_COLOR_CYAN);
            }
            sh_putc('\n', U_COLOR_WHITE);
            return true;
        }
        if (argc == 3u && u_streq(argv[1], "-a")) {
            path_push(argv[2]);
            path_save_to_fs();
            return true;
        }
        if (argc == 3u && u_streq(argv[1], "-r")) {
            if (!path_remove(argv[2]))
                sh_text_color("error: entry not in PATH\n", U_COLOR_RED);
            else
                path_save_to_fs();
            return true;
        }
        if (argc == 2u && u_strstarts(argv[1], "PATH=")) {
            const char *val = argv[1] + 5;
            if (u_strstarts(val, "$PATH:")) {
                const char *p = val + 6;
                while (*p) {
                    const char *s = p;
                    while (*p && *p != ':') ++p;
                    uint32_t len = (uint32_t)(p - s);
                    if (len > 0 && len < 255u) {
                        char seg[256]; memcpy(seg, s, len); seg[len] = '\0';
                        path_push(seg);
                    }
                    if (*p == ':') ++p;
                }
            } else {
                path_clear();
                const char *p = val;
                while (*p) {
                    const char *s = p;
                    while (*p && *p != ':') ++p;
                    uint32_t len = (uint32_t)(p - s);
                    if (len > 0 && len < 255u) {
                        char seg[256]; memcpy(seg, s, len); seg[len] = '\0';
                        path_push(seg);
                    }
                    if (*p == ':') ++p;
                }
            }
            path_save_to_fs();
            return true;
        }
        sh_text_color("usage: export [PATH=d1:d2 | PATH=$PATH:dir | -a dir | -r dir]\n", U_COLOR_YELLOW);
        return true;
    }
    if (u_streq(argv[0], "pathdump")) {
        sh_text_color("=== Dynamic Heap PATH Array ===\n", U_COLOR_YELLOW);
        sh_text("  struct addr : "); sh_put_hex((uint32_t)(uintptr_t)&env_path, U_COLOR_CYAN); sh_putc('\n', U_COLOR_WHITE);
        sh_text("  items heap  : "); sh_put_hex((uint32_t)(uintptr_t)env_path.items, U_COLOR_CYAN); sh_putc('\n', U_COLOR_WHITE);
        sh_text("  size / cap  : "); sh_put_u32(env_path.size, U_COLOR_GREEN); sh_text(" / "); sh_put_u32(env_path.capacity, U_COLOR_GREEN); sh_putc('\n', U_COLOR_WHITE);
        for (uint32_t i = 0; i < env_path.size; ++i) {
            sh_text("  ["); sh_put_u32(i, U_COLOR_YELLOW); sh_text("] @ ");
            sh_put_hex((uint32_t)(uintptr_t)env_path.items[i], U_COLOR_BLUE);
            sh_text(" -> "); sh_text_color(env_path.items[i], U_COLOR_WHITE);
            sh_putc('\n', U_COLOR_WHITE);
        }
        return true;
    }
    if (u_streq(argv[0], "sh")) {
        if (argc != 2u) { sh_text_color("usage: sh <script.sh>\n", U_COLOR_RED); return true; }
        (void)run_script_file(argv[1], depth);
        return true;
    }
    if (u_streq(argv[0], "waifu")) {
        static bool alt = false;
        const char *target = NULL;
        if (argc >= 2u) {
            target = u_streq(argv[1], "2") ? "waifu2.bg" :
                     u_streq(argv[1], "1") ? "marisa.bg" : argv[1];
        } else {
            alt = !alt;
            target = alt ? "waifu2.bg" : "marisa.bg";
        }
        if (user_syscall(SYS_SET_WALLPAPER, (uintptr_t)target, 0, 0) == 0) {
            sh_text_color("Wallpaper switched to ", U_COLOR_YELLOW);
            sh_text_color(target, U_COLOR_CYAN);
            sh_putc('\n', U_COLOR_WHITE);
        } else {
            sh_text_color("error: wallpaper not found in MariFS\n", U_COLOR_RED);
        }
        return true;
    }
    if (u_streq(argv[0], "help")) {
        sh_text_color("=== MariOS_kirisame Commands ===\n", U_COLOR_YELLOW);
        sh_text("  Files   : ls, cd, cat, cp [-r], rm [-r], mv, mkdir, find [-v], grep <regex>\n");
        sh_text("  Shell   : export, pathdump, history, sh <file.sh>, clear, Up/Dn, Wheel/PgUp\n");
        sh_text("  System  : ps, kill <pid>, fsinfo, heapinfo, rotest, Ctrl+C, shutdown, reboot\n");
        sh_text("  Drivers : beep [melody], netinfo, udp <selftest|send|listen>\n");
        sh_text("  Windows : winclock &, sysmon &, paint &  (drag / F2 or Ctrl+Tab to switch!)\n");
        sh_text("  Fun/Art : waifu [1|2], marisa, doom, badapple, pacman, clock, hello\n");
        return true;
    }
    return false;
}

/*
 * Parses and runs a full shell command line with quotes, multi-stage pipelines
 * (`cmd1 | cmd2`), background jobs (`&`), built-ins, and `.sh` scripts. Chains
 * captured stdout buffers into the next stage's stdin via `SYS_EXEC_EX` and
 * `SYS_WAITPID` while preserving live terminal colors on the final stage.
 */
static void execute_line(char *raw_line, uint32_t depth) {
    /* Tokenize pipeline stages separated by unquoted '|' */
    char *stages[8];
    uint32_t stage_cnt = 0;
    bool in_q = false;
    char qchar = 0;
    stages[stage_cnt++] = raw_line;
    for (uint32_t i = 0; raw_line[i]; ++i) {
        char c = raw_line[i];
        if (in_q) {
            if (c == qchar) in_q = false;
        } else if (c == '"' || c == '\'') {
            in_q = true; qchar = c;
        } else if (c == '|') {
            if (stage_cnt >= 8u) { sh_text_color("error: too many pipe stages\n", U_COLOR_RED); return; }
            raw_line[i] = '\0';
            stages[stage_cnt++] = raw_line + i + 1u;
        }
    }
    if (in_q) { sh_text_color("error: unterminated quote\n", U_COLOR_RED); return; }

    uint8_t *pipe_data = NULL;
    uint32_t pipe_len = 0;

    for (uint32_t si = 0; si < stage_cnt; ++si) {
        char *argv[USER_EXEC_MAX_ARGS];
        uint32_t argc = 0;
        char *p = stages[si];
        while (*p) {
            while (*p == ' ' || *p == '\t') ++p;
            if (!*p) break;
            if (argc >= USER_EXEC_MAX_ARGS) break;
            char *dst = p;
            argv[argc++] = dst;
            while (*p && *p != ' ' && *p != '\t') {
                if (*p == '"' || *p == '\'') {
                    char q = *p++;
                    while (*p && *p != q) *dst++ = *p++;
                    if (*p == q) ++p;
                } else {
                    *dst++ = *p++;
                }
            }
            if (*p) ++p;
            *dst = '\0';
        }
        if (argc == 0) {
            if (stage_cnt > 1u) sh_text_color("error: empty pipeline stage\n", U_COLOR_RED);
            break;
        }

        /* Background execution with trailing '&' */
        bool background = false;
        if (argc >= 2u && u_streq(argv[argc - 1u], "&")) {
            background = true;
            argc--;
        }

        /* Legacy `exec <prog> [args...]` syntax (for Milestone 4 `exec clock`, run clock in bg!) */
        bool used_exec_kw = false;
        if (u_streq(argv[0], "exec") && argc >= 2u) {
            used_exec_kw = true;
            for (uint32_t i = 0; i + 1u < argc; ++i) argv[i] = argv[i + 1u];
            argc--;
        }
        if (used_exec_kw && u_streq(argv[0], "clock")) {
            background = true;
        }
        static char bg_flag[] = "--bg";
        if (background && u_streq(argv[0], "clock") && argc < USER_EXEC_MAX_ARGS) {
            argv[argc++] = bg_flag;
        }

        /* Built-ins (single stage, or read-only built-in as pipeline source) */
        if (stage_cnt == 1u && !background && handle_builtin(argc, argv, depth))
            break;
        if (stage_cnt > 1u && si == 0 && !background &&
            (u_streq(argv[0], "help") || u_streq(argv[0], "history") ||
             u_streq(argv[0], "pathdump") || (u_streq(argv[0], "export") && argc == 1u))) {
            sh_cap_cap = 4096u;
            sh_cap_len = 0;
            sh_cap_buf = (uint8_t *)umalloc(sh_cap_cap);
            if (!sh_cap_buf) { sh_cap_cap = 0; break; }
            (void)handle_builtin(argc, argv, depth);
            pipe_data = sh_cap_buf;
            pipe_len = sh_cap_len;
            sh_cap_buf = NULL;
            sh_cap_len = sh_cap_cap = 0;
            continue;
        }

        /* Direct .sh script execution (Bonus III.5) */
        if (stage_cnt == 1u && u_strends(argv[0], ".sh")) {
            (void)run_script_file(argv[0], depth);
            break;
        }

        /* Resolve executable via dynamic PATH */
        uint32_t exe_parent = MARIFS_ROOT_ID;
        char exe_name[256];
        if (!resolve_executable(argv[0], &exe_parent, exe_name)) {
            sh_text_color("error: command not found: ", U_COLOR_RED);
            sh_text_color(argv[0], U_COLOR_RED);
            sh_putc('\n', U_COLOR_RED);
            break;
        }

        bool is_last = (si + 1u == stage_cnt);
        /* Only capture stdout when piping into another stage! Direct commands keep 100% live colors! */
        bool capture = !is_last;

        struct UserExecExReq ereq = {
            .parent_inode = exe_parent,
            .name = exe_name,
            .name_len = (uint8_t)u_strlen(exe_name),
            .capture_stdout = capture ? 1u : 0u,
            .argc = (uint16_t)argc,
            .argv = (const char *const *)argv,
            .cwd_inode = cwd,
            .stdin_buf = pipe_data,
            .stdin_len = pipe_len,
        };
        int32_t child_pid = user_syscall(SYS_EXEC_EX, (uintptr_t)&ereq, background ? 0u : 1u, 0);
        if (pipe_data) { ufree(pipe_data); pipe_data = NULL; pipe_len = 0; }
        if (child_pid <= 0) {
            sh_text_color("error: failed to execute ", U_COLOR_RED);
            sh_text_color(argv[0], U_COLOR_RED);
            sh_putc('\n', U_COLOR_RED);
            break;
        }

        if (background) {
            sh_text_color("[bg pid ", U_COLOR_YELLOW);
            u_put_u32((uint32_t)child_pid, U_COLOR_YELLOW);
            sh_text_color("] ", U_COLOR_YELLOW);
            sh_text_color(argv[0], U_COLOR_CYAN);
            sh_putc('\n', U_COLOR_WHITE);
            break;
        }

        /* Blocking waitpid (Book 4.3.6 + Bonus IV.4)! */
        int32_t exit_code = 0;
        if (capture) {
            uint32_t cap_sz = 524288u; /* 512 KiB dynamic pipe capture */
            uint8_t *out_buf = (uint8_t *)umalloc(cap_sz);
            if (!out_buf) {
                cap_sz = 131072u;
                out_buf = (uint8_t *)umalloc(cap_sz);
            }
            struct UserPipeCapture cap = { .buf = out_buf, .capacity = out_buf ? cap_sz : 0u, .out_len = 0 };
            (void)user_syscall(SYS_WAITPID, (uint32_t)child_pid, (uintptr_t)&exit_code, (uintptr_t)&cap);
            if (is_last) {
                if (out_buf && cap.out_len > 0)
                    sh_puts_color((const char *)out_buf, cap.out_len, U_COLOR_WHITE);
                if (out_buf) ufree(out_buf);
            } else {
                pipe_data = out_buf;
                pipe_len = cap.out_len;
            }
        } else {
            (void)user_syscall(SYS_WAITPID, (uint32_t)child_pid, (uintptr_t)&exit_code, 0);
        }
    }
    if (pipe_data) ufree(pipe_data);
}

/* ============================================================================
 *  7. Interactive Shell Main Loop (History, Scrollback, Tab, Arrow Line Editor)
 * ============================================================================ */
static void move_cursor_steps(int32_t delta) {
    while (delta < 0) { sh_putc('\x02', U_COLOR_WHITE); ++delta; }
    while (delta > 0) { sh_putc('\x06', U_COLOR_WHITE); --delta; }
}

static void redraw_input(char *line, uint32_t *cur_len, uint32_t *cur_pos, const char *replacement) {
    if (*cur_pos < *cur_len)
        move_cursor_steps((int32_t)(*cur_len - *cur_pos));
    while (*cur_len > 0) {
        sh_putc('\b', U_COLOR_WHITE);
        (*cur_len)--;
    }
    uint32_t n = u_strlen(replacement);
    if (n >= LINE_CAP) n = LINE_CAP - 1u;
    memcpy(line, replacement, n);
    line[n] = '\0';
    *cur_len = n;
    *cur_pos = n;
    if (n > 0) sh_puts_color(line, n, U_COLOR_WHITE);
}

int main(int argc, char **argv) {
    (void)argc; (void)argv;
    (void)user_syscall(SYS_KEYBOARD_ACTIVATE, 0, 0, 0);
    (void)refresh_cwd();
    path_load_from_fs();

    sh_text_color("* Welcome to MariOS_kirisame! Type 'help' to explore.\n", U_COLOR_YELLOW);
    sync_mouse_wheel();

    char line[LINE_CAP];
    for (;;) {
        print_prompt();
        uint32_t len = 0;
        uint32_t cursor = 0;
        line[0] = '\0';
        int32_t hist_cursor = (int32_t)hist_size;

        for (;;) {
            /* Mouse scroll wheel UP -> full-color kernel scrollback immediately! */
            int32_t wdelta = poll_mouse_wheel_delta();
            if (wdelta < 0) {
                enter_scrollback_viewer(-wdelta * 3);
                continue;
            }

            struct UserKeyEvent ev;
            if (user_syscall(SYS_READ_KEY, (uintptr_t)&ev, 0, 0) != 1 || !ev.pressed) {
                (void)user_syscall(SYS_YIELD, 0, 0, 0);
                continue;
            }
            uint32_t mods = (uint32_t)user_syscall(SYS_GET_MODIFIERS, 0, 0, 0);

            /* Scrollable shell: PageUp or Shift+Up (preserves all colors!) */
            if (ev.key == USER_KEY_PAGE_UP || (ev.key == USER_KEY_UP && (mods & USER_MOD_SHIFT))) {
                enter_scrollback_viewer(3);
                continue;
            }

            /* Full Line Editor Navigation: Left / Right / Home / End */
            if (ev.key == USER_KEY_LEFT) {
                if (cursor > 0) {
                    --cursor;
                    sh_putc('\x02', U_COLOR_WHITE);
                }
                continue;
            }
            if (ev.key == USER_KEY_RIGHT) {
                if (cursor < len) {
                    ++cursor;
                    sh_putc('\x06', U_COLOR_WHITE);
                }
                continue;
            }
            if (ev.key == USER_KEY_HOME) {
                if (cursor > 0) {
                    move_cursor_steps(-(int32_t)cursor);
                    cursor = 0;
                }
                continue;
            }
            if (ev.key == USER_KEY_END) {
                if (cursor < len) {
                    move_cursor_steps((int32_t)(len - cursor));
                    cursor = len;
                }
                continue;
            }

            /* History navigation: Up / Down arrows */
            if (ev.key == USER_KEY_UP) {
                if (hist_size > 0 && hist_cursor > 0) {
                    hist_cursor--;
                    redraw_input(line, &len, &cursor, hist_items[hist_cursor]);
                }
                continue;
            }
            if (ev.key == USER_KEY_DOWN) {
                if (hist_cursor < (int32_t)hist_size) {
                    hist_cursor++;
                    if (hist_cursor == (int32_t)hist_size) redraw_input(line, &len, &cursor, "");
                    else redraw_input(line, &len, &cursor, hist_items[hist_cursor]);
                }
                continue;
            }

            /* Tab autocomplete */
            if (ev.key == USER_KEY_TAB) {
                if (cursor < len) {
                    move_cursor_steps((int32_t)(len - cursor));
                    cursor = len;
                }
                handle_tab_autocomplete(line, &len);
                cursor = len;
                continue;
            }

            char c = (char)ev.character;
            if (ev.key == USER_KEY_ENTER || c == '\n') {
                if (cursor < len) {
                    move_cursor_steps((int32_t)(len - cursor));
                    cursor = len;
                }
                sh_putc('\n', U_COLOR_WHITE);
                break;
            }
            if (ev.key == USER_KEY_BACKSPACE || c == '\b') {
                if (cursor > 0) {
                    --cursor;
                    sh_putc('\x02', U_COLOR_WHITE);
                    memmove(line + cursor, line + cursor + 1u, len - cursor);
                    --len;
                    line[len] = '\0';
                    uint32_t tail = len - cursor;
                    if (tail > 0) sh_puts_color(line + cursor, tail, U_COLOR_WHITE);
                    sh_putc(' ', U_COLOR_WHITE);
                    move_cursor_steps(-(int32_t)(tail + 1u));
                }
                continue;
            }
            if (ev.key == USER_KEY_DELETE) {
                if (cursor < len) {
                    memmove(line + cursor, line + cursor + 1u, len - cursor);
                    --len;
                    line[len] = '\0';
                    uint32_t tail = len - cursor;
                    if (tail > 0) sh_puts_color(line + cursor, tail, U_COLOR_WHITE);
                    sh_putc(' ', U_COLOR_WHITE);
                    move_cursor_steps(-(int32_t)(tail + 1u));
                }
                continue;
            }
            if (c >= 0x20 && c <= 0x7E && len + 1u < LINE_CAP) {
                memmove(line + cursor + 1u, line + cursor, len - cursor + 1u);
                line[cursor] = c;
                ++len;
                ++cursor;
                uint32_t tail = len - cursor;
                sh_puts_color(line + cursor - 1u, tail + 1u, U_COLOR_WHITE);
                if (tail > 0) move_cursor_steps(-(int32_t)tail);
            }
        }

        line[len] = '\0';
        /* Trim leading spaces */
        uint32_t s = 0;
        while (line[s] == ' ' || line[s] == '\t') ++s;
        if (line[s] != '\0') {
            history_push(line + s);
            execute_line(line + s, 0);
        }
    }
    return 0;
}
