#include "header/kernel-ui.h"
#include "header/driver/framebuffer.h"
#include "header/filesystem/ext2.h"
#include "header/cpu/portio.h"
#include "header/stdlib/string.h"

static uint16_t console[80 * 25];
static bool owns_file;
enum Page { CONSOLE, HOME, FILES, HELP };
static enum Page page;
static uint8_t selected;
static uint32_t directory;
static char directory_name[] = "demo-000";
static const char contents[] = "Hello from MariOS! This file lives on disk.";
static const char *result = "Start with N: make a folder. Then W: save a sample file.";
static char preview[sizeof(contents)];
static const char *actions[] = {
    "[N] New folder", "[W] Save a sample file",
    "[R] Read the file", "[D] Delete the file",
    "[X] Remove the empty folder", "[Esc] Back to typing pad"
};

static void line(uint8_t row, const char *text, uint8_t fg, uint8_t bg) {
    for (uint8_t c = 0; c < 80; ++c) framebuffer_write(row, c, ' ', fg, bg);
    for (uint8_t c = 0; text[c] && c < 76; ++c)
        framebuffer_write(row, c + 2, text[c], fg, bg);
}

static void text_at(uint8_t row, uint8_t col, const char *text, uint8_t fg, uint8_t bg) {
    while (*text && col < 80) framebuffer_write(row, col++, *text++, fg, bg);
}

/* Native text-mode illustrations: no graphics mode or external assets needed. */
static void mascot(void) {
    static const char *art[] = {
        "    .        *       .", "         /\\       .",
        "    *   /  \\         ", "       /____\\    *",
        "      /______\\       ", "      /\\ o o /\\",
        "     (  = ^ =  )     .", "      /|     |\\",
        "     (_|_____|_)  *", "    .   /   \\       ."
    };
    for (uint8_t i = 0; i < 10; ++i) text_at(5 + i, 51, art[i], i < 5 ? 11 : 15, 1);
}

static void frame(const char *title) {
    for (uint8_t r = 0; r < 25; ++r) line(r, "", 7, 1);
    line(0, title, 15, 3);
    line(2, filesystem_ext2_is_ready() ? "Storage ready - your saved files stay on disk."
                                        : "Storage unavailable - existing disk contents are untouched.", 14, 1);
    line(24, "F1: Files   F2: Typing pad   F3: Help   F4: Home", 15, 3);
}

static void draw_home(void) {
    frame("MariOS  /  Home");
    line(5, "A little space to type and explore.", 15, 1);
    line(7, "[F1] Try saving a file", 11, 1);
    line(8, "     Create a folder, save, read or delete.", 7, 1);
    line(10, "[F2] Open the typing pad", 11, 1);
    line(11, "     Type freely and move with arrow keys.", 7, 1);
    line(13, "[F3] Learn the controls", 11, 1);
    line(14, "     A guide to keys and unfamiliar words.", 7, 1);
    mascot();
    line(18, "Getting started", 14, 1);
    line(19, "F1 means the key labeled F1 near the top of your keyboard.", 7, 1);
    line(20, "Press a function key once to open a screen. No command to type!", 7, 1);
    line(22, "Tip: click inside the QEMU window first so it receives your keys.", 7, 1);
    framebuffer_set_cursor(24, 79);
}

static void draw_help(void) {
    frame("MariOS  /  Keyboard guide");
    line(4, "MOVING AROUND", 11, 1);
    line(5, "F1: open Files. F2: open the typing pad. F4: return Home.", 15, 1);
    line(6, "In Files, use Up/Down to choose, then Enter to run the action.", 7, 1);
    line(7, "Or press its letter key. Esc returns to your typing pad.", 7, 1);
    line(9, "TYPING PAD  (text here is not saved as a file)", 11, 1);
    line(10, "Ctrl+L: hold Ctrl, tap L, then release. Clears only the pad.", 15, 1);
    line(11, "Arrow keys: move the cursor. Enter: start a new line.", 7, 1);
    line(12, "Backspace: erase before the cursor. Delete: erase at the cursor.", 7, 1);
    line(13, "Insert: switch between inserting text and replacing text.", 7, 1);
    line(14, "Home/End: start/end of a line. Page Up/Down: top/bottom of pad.", 7, 1);
    line(16, "WORDS YOU MIGHT SEE", 11, 1);
    line(17, "Folder (directory): a place to keep files. hello.txt: our sample.", 7, 1);
    line(18, "Disk: storage that keeps saved files when you restart MariOS.", 7, 1);
    line(19, "Console: the typing pad. It does not run typed commands yet.", 7, 1);
    line(20, "Repository: the project's source files on your host computer.", 7, 1);
    line(21, "The repository's README.md explains how to build and run MariOS.", 7, 1);
    framebuffer_set_cursor(24, 79);
}

static void draw(void) {
    frame("MariOS  /  Files");
    line(3, "Choose with Up/Down, then press Enter. Or press a letter below.", 7, 1);
    for (uint8_t i = 0; i < 6; ++i)
        for (uint8_t c = 2; c < 44; ++c)
            framebuffer_write(5 + i, c, ' ', 15, i == selected ? 3 : 1);
    for (uint8_t i = 0; i < 6; ++i)
        text_at(5 + i, 3, actions[i], i == selected ? 15 : 7, i == selected ? 3 : 1);
    text_at(5, 53, "   __________", 14, 1);
    text_at(6, 53, " _/          |", 14, 1);
    text_at(7, 53, "|  MY FILES  |", 14, 1);
    text_at(8, 53, "|   ______   |", 14, 1);
    text_at(9, 53, "|__| .txt |__|", 14, 1);
    text_at(10, 53, "   |______|", 15, 1);
    line(12, "Current folder:", 11, 1);
    text_at(12, 19, directory ? directory_name : "none yet - press N to create one", 15, 1);
    line(13, owns_file ? "File: hello.txt is saved. Press R to read it."
                       : "File: no sample saved here yet. Press W after creating a folder.", 7, 1);
    line(15, "RESULT", 11, 1);
    line(16, result, 14, 1);
    line(18, preview, 15, 1);
    line(21, "Try this: N (folder), W (save), R (read), D (delete), X (remove).", 7, 1);
    line(22, "Each visit after a restart uses a new folder; older files stay saved.", 7, 1);
    line(23, "Only files created in this session can be deleted here.", 7, 1);
    framebuffer_set_cursor(5 + selected, 0);
}

static void close_menu(void) {
    volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
    for (uint32_t i = 0; i < 80 * 25; ++i) video[i] = console[i];
    page = CONSOLE;
}

static void new_directory(void) {
    if (directory) { result = "Remove this folder with X before creating another. Delete its file first."; return; }
    struct EXT2DriverRequest request = {.name = directory_name, .name_len = 8,
        .parent_inode = 1, .is_directory = true};
    int8_t status = 1;
    for (uint32_t i = 0; i < 1000 && status == 1; ++i) {
        directory_name[5] = '0' + i / 100;
        directory_name[6] = '0' + i / 10 % 10;
        directory_name[7] = '0' + i % 10;
        status = write(&request);
    }
    if (status != 0) { result = "Could not make a folder: storage full, no free name, or disk error."; return; }
    struct EXT2Inode node;
    request.buf = &node;
    request.buffer_size = sizeof(node);
    if (read_directory(&request) != 0) { result = "Folder saved, but could not open it. Your disk may need checking."; return; }
    /* read_directory returns its inode; the immutable dot entry gives its ID. */
    struct BlockBuffer block;
    read_blocks(&block, node.i_block[0], 1);
    if (disk_has_error()) {
        result = "Folder saved, but could not open it. Your disk may need checking."; return;
    }
    struct EXT2DirectoryEntry dot;
    memcpy(&dot, &block, sizeof(dot));
    if (dot.inode == 0 || dot.name_len != 1) {
        result = "Folder saved, but could not open it. Your disk may need checking."; return;
    }
    directory = dot.inode;
    result = "Created folder. Press W to save the sample file hello.txt.";
}

static void action(uint8_t index) {
    preview[0] = 0;
    if (index == 5) { close_menu(); return; }
    if (!filesystem_ext2_is_ready()) { result = "Storage unavailable. Your disk has not been changed."; draw(); return; }
    struct EXT2DriverRequest request = {.buf = (void *)contents, .name = "hello.txt",
        .name_len = 9, .parent_inode = directory, .buffer_size = sizeof(contents) - 1};
    if (index == 0) new_directory();
    else if (!directory) result = "Press N to make a folder first, then try this action again.";
    else if (index == 1) {
        int8_t status = write(&request);
        if (status == 0) { owns_file = true; result = "Saved hello.txt to disk."; }
        else result = status == 1 ? "hello.txt already exists; kept unchanged. Press R to read it." : "Could not save: storage full or disk error.";
    } else if (index == 2) {
        request.buf = preview;
        int8_t status = read(request);
        if (status == 0) { preview[sizeof(preview) - 1] = 0; result = "Read hello.txt from disk:"; }
        else { preview[0] = 0; result = "Could not read: hello.txt missing or disk error. Try W to save it."; }
    } else if (index == 3) {
        if (!owns_file) result = "No file to delete here. Use W to save a sample first.";
        else if (delete(request) == 0) { owns_file = false; result = "Deleted hello.txt. Its disk space is free again."; }
        else result = "Could not delete the file. Check storage and try again.";
    } else if (index == 4) {
        request.name = directory_name; request.name_len = 8;
        request.parent_inode = 1; request.is_directory = true;
        if (delete(request) == 0) { directory = 0; owns_file = false; result = "Removed empty folder. Its disk space is free again."; }
        else result = "Could not remove folder: delete its file first with D.";
    }
    for (const char *p = result; *p; ++p) out(0xe9, *p);
    out(0xe9, '\n');
    draw();
}

static void open_page(enum Page next_page) {
    if (page == CONSOLE) {
        volatile uint16_t *video = (volatile uint16_t *)FRAMEBUFFER_MEMORY_OFFSET;
        for (uint32_t i = 0; i < 80 * 25; ++i) console[i] = video[i];
    }
    page = next_page;
    if (page == HOME) draw_home();
    else if (page == HELP) draw_help();
    else draw();
}

void kernel_ui_initialize(void) {
    /* Replace the entire startup header, so there is only one title. */
    line(0, "MariOS  /  Typing pad", 15, 3);
    line(1, "Text here is not saved. Hold Ctrl and tap L to clear the pad.", 7, 0);
    line(2, "F1: Files   F3: Key guide   F4: Home   Arrow keys: move cursor", 15, 3);
    open_page(HOME);
}

bool kernel_ui_active(void) { return page != CONSOLE; }

bool kernel_ui_handle(struct KeyboardEvent event) {
    if (event.pressed && !event.repeat) {
        if (event.key == KEY_F1) {
            if (page == FILES) close_menu(); else open_page(FILES);
            return true;
        }
        if (event.key == KEY_F2) {
            if (page != CONSOLE) close_menu();
            return true;
        }
        if (event.key == KEY_F3) {
            if (page == HELP) close_menu(); else open_page(HELP);
            return true;
        }
        if (event.key == KEY_F4) { open_page(HOME); return true; }
    }
    if (page == CONSOLE) return false;
    if (!event.pressed || event.repeat) return true;
    if (event.key == KEY_ESCAPE) close_menu();
    else if (page != FILES) return true;
    else if (event.key == KEY_UP) { selected = (selected + 5) % 6; draw(); }
    else if (event.key == KEY_DOWN) { selected = (selected + 1) % 6; draw(); }
    else if (event.key == KEY_ENTER || event.key == KEY_KP_ENTER) action(selected);
    else if (event.has_character && !(event.modifiers & (KEY_MOD_CTRL | KEY_MOD_ALT | KEY_MOD_META))) {
        const char keys[] = "nwrdx";
        char c = event.character;
        if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        for (uint8_t i = 0; i < 5; ++i) if (c == keys[i]) { selected = i; action(i); break; }
    }
    return true;
}
