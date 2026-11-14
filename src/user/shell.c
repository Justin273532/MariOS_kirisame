#include "header/user/syscall.h"
#include "header/stdlib/string.h"

#define LINE_CAPACITY 1024u
#define PATH_CAPACITY 4096u
#define OUTPUT_CAPACITY DISK_SPACE
#define INODE_COUNT (INODES_PER_GROUP * GROUPS_COUNT)
static char line[LINE_CAPACITY], cwd_path[PATH_CAPACITY];
static char pipeline_a[OUTPUT_CAPACITY], pipeline_b[OUTPUT_CAPACITY];
static uint8_t file_buffer[DISK_SPACE];
static uint32_t cwd = 1;
struct Output { char *data; uint32_t size; bool overflow; };
static uint32_t length(const char *s) { uint32_t n = 0; while (s[n]) ++n; return n; }
static bool equal(const char *a, const char *b) { uint32_t n = length(a); return n == length(b) && memcmp(a, b, n) == 0; }
static void print(const char *text, uint32_t size) { (void)user_syscall(SYS_PUTS, (uintptr_t)text, size, 15); }
static void text(const char *s) { print(s, length(s)); }
static void character(char c) { (void)user_syscall(SYS_PUTCHAR, (uint8_t)c, 15, 0); }
static void append(struct Output *out, const void *bytes, uint32_t size) {
    if (size > OUTPUT_CAPACITY - out->size) { out->overflow = true; return; }
    memcpy(out->data + out->size, bytes, size);
    out->size += size;
}
static void append_text(struct Output *out, const char *s) { append(out, s, length(s)); }
static void append_u32(struct Output *out, uint32_t value) {
    char buffer[16];
    uint32_t used = 0;
    do {
        buffer[used++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value != 0 && used < sizeof(buffer));
    if (!used) buffer[used++] = '0';
    for (uint32_t i = 0; i < used / 2; ++i) {
        char temp = buffer[i];
        buffer[i] = buffer[used - 1 - i];
        buffer[used - 1 - i] = temp;
    }
    append(out, buffer, used);
}
static bool parse_u32(const char *text, uint32_t *value) {
    uint32_t result = 0;
    if (!text[0]) return false;
    for (uint32_t i = 0; text[i]; ++i) {
        char ch = text[i];
        if (ch < '0' || ch > '9') return false;
        uint32_t digit = (uint32_t)(ch - '0');
        result = result * 10u + digit;
    }
    *value = result;
    return true;
}
static int error(struct Output *out, const char *message) {
    out->size = 0;
    append_text(out, "error: "); append_text(out, message); append_text(out, "\n");
    return -1;
}
static struct EXT2DriverRequest request(uint32_t parent, const char *name) {
    return (struct EXT2DriverRequest){.name = (char *)name, .name_len = (uint8_t)length(name), .parent_inode = parent};
}
static int lookup(uint32_t parent, const char *name, struct EXT2DirectoryItem *item) {
    uint32_t n = length(name);
    if (!n || n > 255) return -1;
    struct EXT2DriverRequest r = request(parent, name);
    return user_syscall(SYS_LOOKUP, (uintptr_t)&r, (uintptr_t)item, 0);
}
static int list(uint32_t parent, uint32_t index, struct EXT2DirectoryItem *item) {
    return user_syscall(SYS_LIST, parent, index, (uintptr_t)item);
}
static int parent_path(const char *path, uint32_t *parent, char name[256]) {
    uint32_t n = length(path);
    if (!n || n >= PATH_CAPACITY) return -1;
    uint32_t inode = path[0] == '/' ? 1 : cwd;
    uint32_t pos = path[0] == '/' ? 1 : 0;
    while (pos < n && path[pos] == '/') ++pos;
    if (pos == n) { *parent = 1; memcpy(name, ".", 2); return 0; }
    for (;;) {
        uint32_t start = pos;
        while (pos < n && path[pos] != '/') ++pos;
        uint32_t bytes = pos - start;
        if (!bytes || bytes > 255) return -1;
        memcpy(name, path + start, bytes); name[bytes] = 0;
        while (pos < n && path[pos] == '/') ++pos;
        if (pos == n) { *parent = inode; return 0; }
        struct EXT2DirectoryItem info;
        if (lookup(inode, name, &info) != 0 || info.file_type != EXT2_FT_DIR) return -1;
        inode = info.inode;
    }
}
static int resolve(const char *path, struct EXT2DirectoryItem *item) {
    uint32_t parent;
    char name[256];
    return parent_path(path, &parent, name) == 0 ? lookup(parent, name, item) : -1;
}
static bool refresh_cwd(void) {
    uint32_t inode = cwd, pos = PATH_CAPACITY - 1;
    cwd_path[pos] = 0;
    for (uint32_t depth = 0; inode != 1; ++depth) {
        struct EXT2DirectoryItem up, child;
        if (depth >= INODE_COUNT || lookup(inode, "..", &up) != 0) return false;
        bool found = false;
        for (uint32_t index = 0;; ++index) {
            int result = list(up.inode, index, &child);
            if (result != 0) break;
            if (child.inode == inode) { found = true; break; }
        }
        if (!found || pos < (uint32_t)child.name_len + 1) return false;
        pos -= child.name_len;
        memcpy(cwd_path + pos, child.name, child.name_len);
        cwd_path[--pos] = '/';
        inode = up.inode;
    }
    if (pos == PATH_CAPACITY - 1) cwd_path[--pos] = '/';
    memmove(cwd_path, cwd_path + pos, PATH_CAPACITY - pos);
    return true;
}
static int file_read(const char *path, uint32_t *size) {
    uint32_t parent;
    char name[256];
    struct EXT2DirectoryItem info;
    if (parent_path(path, &parent, name) != 0 || lookup(parent, name, &info) != 0 ||
        info.file_type != EXT2_FT_REG_FILE || info.size > sizeof(file_buffer)) return -1;
    struct EXT2DriverRequest r = request(parent, name);
    r.buf = file_buffer; r.buffer_size = sizeof(file_buffer);
    if (user_syscall(SYS_READ, (uintptr_t)&r, 0, 0) != 0) return -1;
    *size = info.size;
    return 0;
}
static bool contains(const char *data, uint32_t size, const char *pattern) {
    uint32_t n = length(pattern);
    if (n > size) return false;
    for (uint32_t i = 0; i <= size - n; ++i) if (memcmp(data + i, pattern, n) == 0) return true;
    return false;
}
static int destination(const char *path, const struct EXT2DirectoryItem *source,
                       uint32_t *parent, char name[256]) {
    struct EXT2DirectoryItem target;
    if (resolve(path, &target) == 0 && target.file_type == EXT2_FT_DIR) {
        *parent = target.inode;
        memcpy(name, source->name, source->name_len + 1);
        return 0;
    }
    return parent_path(path, parent, name);
}
struct FindFrame { uint32_t inode, index, path_length; };
static struct FindFrame traversal[INODE_COUNT];
static bool visited[INODE_COUNT + 1];
static char find_path[PATH_CAPACITY];
static int find(const char *name, struct Output *out) {
    memset(visited, 0, sizeof(visited));
    uint32_t depth = 1;
    traversal[0] = (struct FindFrame){1, 0, 0}; visited[1] = true;
    while (depth) {
        struct FindFrame *frame = &traversal[depth - 1];
        struct EXT2DirectoryItem child;
        int result = list(frame->inode, frame->index++, &child);
        if (result == 1) { --depth; continue; }
        if (result != 0 || child.inode > INODE_COUNT) return error(out, "cannot traverse filesystem");
        uint32_t bytes = frame->path_length + 1 + child.name_len;
        if (bytes >= PATH_CAPACITY) return error(out, "path too long");
        find_path[frame->path_length] = '/';
        memcpy(find_path + frame->path_length + 1, child.name, child.name_len);
        find_path[bytes] = 0;
        if (equal(child.name, name)) { append(out, find_path, bytes); append_text(out, "\n"); }
        if (child.file_type == EXT2_FT_DIR && !visited[child.inode]) {
            if (depth >= INODE_COUNT) return error(out, "directory depth exceeded");
            visited[child.inode] = true;
            traversal[depth++] = (struct FindFrame){child.inode, 0, bytes};
        }
    }
    return 0;
}
static int command(uint32_t argc, char **argv, const char *input, uint32_t input_size,
                    bool piped, struct Output *out) {
    if (!argc) return error(out, "empty pipeline command");
    if (equal(argv[0], "ps")) {
        if (argc != 1) return error(out, "usage: ps");
        struct ProcessInfo list[16];
        int count = user_syscall(SYS_PS, (uintptr_t)list, 16, 0);
        if (count < 0) return error(out, "cannot list processes");
        append_text(out, "PID STATE NAME\n");
        for (int i = 0; i < count; ++i) {
            const char *state = list[i].state == 0 ? "ready" :
                (list[i].state == 1 ? "running" : "blocked");
            append_u32(out, list[i].pid);
            append_text(out, " ");
            append_text(out, state);
            append_text(out, " ");
            append_text(out, list[i].name);
            append_text(out, "\n");
        }
    } else if (equal(argv[0], "kill")) {
        if (argc != 2) return error(out, "usage: kill pid");
        uint32_t pid;
        if (!parse_u32(argv[1], &pid) || user_syscall(SYS_KILL, pid, 0, 0) != 0)
            return error(out, "process not found");
    } else if (equal(argv[0], "exec")) {
        if (argc != 2) return error(out, "usage: exec program");
        uint32_t parent;
        char name[256];
        struct EXT2DriverRequest req = {.name = name, .name_len = 0, .parent_inode = 1};
        if (parent_path(argv[1], &parent, name) != 0) return error(out, "invalid program path");
        req.parent_inode = parent;
        req.name = name;
        req.name_len = length(name);
        int pid = user_syscall(SYS_EXEC, (uintptr_t)&req, 0, 0);
        if (pid < 0) return error(out, "cannot exec program");
        append_text(out, "PID=");
        append_u32(out, (uint32_t)pid);
        append_text(out, "\n");
    } else if (equal(argv[0], "cd")) {
        if (argc != 2 || piped) return error(out, "usage: cd directory");
        struct EXT2DirectoryItem item;
        if (resolve(argv[1], &item) != 0 || item.file_type != EXT2_FT_DIR) return error(out, "directory not found");
        uint32_t before = cwd; cwd = item.inode;
        if (!refresh_cwd()) { cwd = before; return error(out, "cannot resolve current directory"); }
    } else if (equal(argv[0], "ls")) {
        if (argc > 2) return error(out, "usage: ls [directory]");
        uint32_t parent = cwd;
        struct EXT2DirectoryItem item;
        if (argc == 2) {
            if (resolve(argv[1], &item) != 0 || item.file_type != EXT2_FT_DIR) return error(out, "directory not found");
            parent = item.inode;
        }
        for (uint32_t index = 0;; ++index) {
            int result = list(parent, index, &item);
            if (result == 1) break;
            if (result != 0) return error(out, "cannot list directory");
            append(out, item.name, item.name_len);
            if (item.file_type == EXT2_FT_DIR) append_text(out, "/");
            append_text(out, "\n");
        }
    } else if (equal(argv[0], "mkdir") || equal(argv[0], "rm")) {
        if (argc != 2) return error(out, "usage: mkdir/rm name");
        uint32_t parent; char name[256];
        if (parent_path(argv[1], &parent, name) != 0) return error(out, "invalid path");
        struct EXT2DriverRequest r = request(parent, name);
        r.is_directory = equal(argv[0], "mkdir");
        int result = user_syscall(r.is_directory ? SYS_WRITE : SYS_DELETE, (uintptr_t)&r, 0, 0);
        if (result != 0) return error(out, "filesystem operation failed");
    } else if (equal(argv[0], "cat")) {
        uint32_t size;
        if (argc != 2) return error(out, "usage: cat file");
        if (file_read(argv[1], &size) != 0) return error(out, "cannot read file");
        append(out, file_buffer, size);
    } else if (equal(argv[0], "cp") || equal(argv[0], "mv")) {
        if (argc != 3) return error(out, "usage: cp/mv source destination");
        uint32_t parent, target_parent; char name[256], target_name[256];
        struct EXT2DirectoryItem source;
        if (parent_path(argv[1], &parent, name) != 0 || lookup(parent, name, &source) != 0 ||
            destination(argv[2], &source, &target_parent, target_name) != 0) return error(out, "invalid source or destination");
        struct EXT2DriverRequest r = request(parent, name), target = request(target_parent, target_name);
        if (equal(argv[0], "mv")) {
            if (user_syscall(SYS_MOVE, (uintptr_t)&r, (uintptr_t)&target, 0) != 0) return error(out, "cannot move entry");
            if (!refresh_cwd()) return error(out, "cannot resolve current directory");
        } else {
            uint32_t size;
            if (source.file_type != EXT2_FT_REG_FILE || file_read(argv[1], &size) != 0) return error(out, "cannot copy file");
            target.buf = file_buffer; target.buffer_size = size;
            if (user_syscall(SYS_WRITE, (uintptr_t)&target, 0, 0) != 0) return error(out, "cannot create destination");
        }
    } else if (equal(argv[0], "find")) {
        if (argc != 2) return error(out, "usage: find name");
        return find(argv[1], out);
    } else if (equal(argv[0], "grep")) {
        if (argc < 2 || argc > 3 || (argc == 2 && !piped)) return error(out, "usage: grep pattern file, or input | grep pattern");
        const char *data = input; uint32_t size = input_size;
        if (argc == 3) {
            if (file_read(argv[2], &size) != 0) return error(out, "cannot read file");
            data = (const char *)file_buffer;
        }
        for (uint32_t begin = 0; begin < size;) {
            uint32_t end = begin;
            while (end < size && data[end] != '\n') ++end;
            if (contains(data + begin, end - begin, argv[1])) {
                append(out, data + begin, end - begin); append_text(out, "\n");
            }
            begin = end < size ? end + 1 : size;
        }
    } else return error(out, "unknown command");
    return 0;
}
/* Tokenize one stage in place. Quotes keep whitespace and '|' inside arguments. */
static bool stage(char **cursor, char **argv, uint32_t *argc, bool *more) {
    char *read = *cursor, *write = read;
    *argc = 0; *more = false;
    while (*read) {
        while (*read == ' ' || *read == '\t') ++read;
        if (!*read) break;
        if (*read == '|') { ++read; *more = true; break; }
        if (*argc == 8) return false;
        argv[(*argc)++] = write;
        char quote = 0;
        while (*read) {
            char c = *read;
            if (!quote && (c == ' ' || c == '\t' || c == '|')) break;
            ++read;
            if ((c == '\'' || c == '"') && (!quote || c == quote)) { quote = quote ? 0 : c; continue; }
            *write++ = c;
        }
        if (quote) return false;
        char delimiter = *read;
        if (delimiter) ++read;
        *write++ = 0;
        if (delimiter == '|') { *more = true; break; }
    }
    *cursor = read;
    return true;
}
static void evaluate(void) {
    char *cursor = line;
    const char *input = NULL;
    uint32_t input_size = 0;
    bool piped = false;
    for (uint32_t index = 0;; ++index) {
        struct Output out = {.data = index % 2 ? pipeline_b : pipeline_a};
        char *argv[8]; uint32_t argc; bool more;
        if (!stage(&cursor, argv, &argc, &more)) { error(&out, "invalid arguments or quotes"); print(out.data, out.size); break; }
        if (!argc && !piped && !more) break;
        int result = command(argc, argv, input, input_size, piped, &out);
        if (out.overflow) result = error(&out, "output buffer exhausted");
        if (result != 0 || !more) { print(out.data, out.size); break; }
        input = out.data; input_size = out.size; piped = true;
    }
}
int main(void) {
    (void)user_syscall(SYS_KEYBOARD_ACTIVATE, 0, 0, 0);
    for (;;) {
        if (!refresh_cwd()) { text("error: current directory unavailable\n"); return 1; }
        text(cwd_path); text(" $ ");
        uint32_t used = 0;
        for (;;) {
            char c = 0;
            (void)user_syscall(SYS_GETCHAR, (uintptr_t)&c, 0, 0);
            if (c == '\n') { character(c); break; }
            if (c == '\b') { if (used) { --used; character(c); } }
            else if (((c >= 32 && c <= 126) || c == '\t') && used + 1 < LINE_CAPACITY) {
                line[used++] = c; character(c);
            }
        }
        line[used] = 0;
        evaluate();
    }
}
