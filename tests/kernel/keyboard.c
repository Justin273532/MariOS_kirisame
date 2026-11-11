#include "header/driver/keyboard.h"
#include "header/cpu/portio.h"

static void (*verify)(bool, const char *);

static void feed(uint16_t key, bool pressed) {
    if (key & 0x100) keyboard_handle_scancode(0xE0);
    keyboard_handle_scancode((key & 0x7F) | (pressed ? 0 : 0x80));
}

static struct KeyboardEvent next(void) {
    struct KeyboardEvent event = {0};
    verify(keyboard_read_event(&event), "FAIL missing decoder event");
    return event;
}

static void drain(void) {
    struct KeyboardEvent event;
    while (keyboard_read_event(&event)) {}
}

static void character(uint16_t key, uint8_t expected) {
    feed(key, true);
    struct KeyboardEvent event = next();
    verify(event.key == key && event.pressed && !event.repeat &&
           event.has_character && event.character == expected, "FAIL decoded character");
    feed(key, false);
    event = next();
    verify(event.key == key && !event.pressed && !event.has_character,
           "FAIL decoded key release");
}

static void tap(uint16_t key) { feed(key, true); feed(key, false); drain(); }

void keyboard_decoder_tests(void (*check)(bool, const char *)) {
    verify = check;
    __asm__ volatile("cli" : : : "memory");
    drain();
    verify(keyboard_get_modifiers() == 0, "FAIL initial keyboard modifiers");
    verify(!keyboard_read_event(0), "FAIL null event pointer");
    for (uint16_t key = 1; key < 0x3A; ++key) {
        uint8_t ascii = keyboard_scancode_1_to_ascii_map[key];
        if (ascii) character(key, ascii);
    }
    feed(0x1E, true); next(); feed(0x1E, true);
    struct KeyboardEvent event = next();
    verify(event.repeat && event.pressed && event.character == 'a', "FAIL typematic repeat");
    feed(0x1E, false); next();

    feed(KEY_LEFT_SHIFT, true); next(); character(0x1E, 'A'); character(0x02, '!');
    feed(KEY_RIGHT_SHIFT, true); next(); feed(KEY_LEFT_SHIFT, false); next();
    character(0x1E, 'A');
    verify(keyboard_get_modifiers() == KEY_MOD_RSHIFT, "FAIL independent shift state");
    feed(KEY_RIGHT_SHIFT, false); next();
    tap(KEY_CAPS_LOCK); character(0x1E, 'A'); character(0x02, '1');
    feed(KEY_LEFT_SHIFT, true); next(); character(0x1E, 'a');
    feed(KEY_LEFT_SHIFT, false); next();
    feed(KEY_CAPS_LOCK, true); next(); feed(KEY_CAPS_LOCK, true); next();
    verify(!(keyboard_get_modifiers() & KEY_MOD_CAPS), "FAIL repeated lock toggled twice");
    feed(KEY_CAPS_LOCK, false); next();
    char ctrl_byte = 0;
    get_keyboard_buffer(&ctrl_byte);
    feed(KEY_RIGHT_CTRL, true); next();
    feed(0x2E, true);
    event = next();
    verify(event.pressed && event.key == 0x2E && !event.has_character,
           "FAIL Ctrl+character suppression");
    ctrl_byte = 0x7F;
    get_keyboard_buffer(&ctrl_byte);
    verify(ctrl_byte == 0, "FAIL Ctrl+character reached legacy buffer");
    feed(0x2E, false); next();
    feed(KEY_SPACE, true);
    event = next();
    verify(event.pressed && event.key == KEY_SPACE && !event.has_character,
           "FAIL Ctrl+Space suppression");
    feed(KEY_SPACE, false); next();
    feed(KEY_RIGHT_CTRL, false); next();
    feed(KEY_RIGHT_ALT, true); next(); feed(0x2D, true); event = next();
    verify(!event.has_character && (event.modifiers & KEY_MOD_RALT), "FAIL Alt text suppression");
    feed(0x2D, false); next(); feed(KEY_RIGHT_ALT, false); next();
    tap(KEY_NUM_LOCK); character(KEY_KP_7, '7'); character(KEY_KP_ENTER, '\n');
    character(KEY_KP_DIVIDE, '/');
    feed(KEY_LEFT_SHIFT, true); next(); feed(KEY_KP_7, true); event = next();
    verify(!event.has_character, "FAIL Shift reverses NumLock");
    feed(KEY_KP_7, false); next(); feed(KEY_LEFT_SHIFT, false); next(); tap(KEY_NUM_LOCK);
    tap(KEY_SCROLL_LOCK);
    verify(keyboard_get_modifiers() == KEY_MOD_SCROLL, "FAIL ScrollLock state");
    tap(KEY_SCROLL_LOCK);

    const uint8_t print[] = {0xE0, 0x2A, 0xE0, 0x37, 0xE0, 0xB7, 0xE0, 0xAA};
    for (uint32_t i = 0; i < sizeof(print); ++i) keyboard_handle_scancode(print[i]);
    event = next(); verify(event.key == KEY_PRINT_SCREEN && event.pressed && !event.modifiers,
                          "FAIL PrintScreen make/fake shift");
    event = next(); verify(event.key == KEY_PRINT_SCREEN && !event.pressed,
                          "FAIL PrintScreen break");
    const uint8_t pause[] = {0xE1, 0x1D, 0x45, 0xE1, 0x9D, 0xC5};
    for (uint32_t i = 0; i < sizeof(pause); ++i) keyboard_handle_scancode(pause[i]);
    event = next(); verify(event.key == KEY_PAUSE && event.pressed && !event.modifiers,
                          "FAIL Pause sequence");
    event = next(); verify(event.key == KEY_PAUSE && !event.pressed, "FAIL Pause synthetic release");
    keyboard_handle_scancode(0xE1); keyboard_handle_scancode(0x1D);
    character(0x1E, 'a'); /* Recover from a truncated Pause prefix. */
    keyboard_handle_scancode(0xFA); keyboard_handle_scancode(0xFE);
    keyboard_handle_scancode(0); keyboard_handle_scancode(0xFF);
    verify(!keyboard_read_event(&event), "FAIL protocol bytes became keys");

    keyboard_state_deactivate();
    feed(KEY_LEFT_SHIFT, true);
    verify(!keyboard_read_event(&event), "FAIL disabled event delivery");
    keyboard_state_activate();
    character(0x1E, 'A'); /* Activation retains physically held modifiers. */
    feed(KEY_LEFT_SHIFT, false); next();
    uint32_t drops = keyboard_get_dropped_events();
    for (uint32_t i = 0; i < KEYBOARD_EVENT_CAPACITY + 2; ++i)
        feed(i % 2 ? 0x30 : 0x1E, true);
    verify(keyboard_get_dropped_events() == drops + 2, "FAIL queue overflow accounting");
    for (uint32_t i = 0; i < KEYBOARD_EVENT_CAPACITY; ++i) {
        event = next();
        verify(event.key == (i % 2 ? 0x30 : 0x1E) && event.pressed,
               "FAIL event FIFO order");
    }
    verify(!keyboard_read_event(&event), "FAIL queue overflow contents");
    feed(0x1E, false); feed(0x30, false); drain();
    tap(KEY_F1); feed(0x1E, true); feed(0x1E, false);
    char byte = 0;
    get_keyboard_buffer(&byte); verify(byte == 'a', "FAIL legacy character API");
    get_keyboard_buffer(&byte); verify(byte == 0, "FAIL legacy empty API");
    drain();
    feed(0x1E, true); feed(0x30, true);
    get_keyboard_buffer(&byte); verify(byte == 'b', "FAIL latest character buffer");
    get_keyboard_buffer(&byte); verify(byte == 0, "FAIL cleared character buffer");
    event = next();
    verify(event.key == 0x1E && event.character == 'a',
           "FAIL character getter consumed event FIFO");
    event = next();
    verify(event.key == 0x30 && event.character == 'b',
           "FAIL event FIFO independent of character getter");
    feed(0x1E, false); feed(0x30, false);
    drain();
    feed(KEY_BACKSPACE, true);
    get_keyboard_buffer(&byte);
    verify(byte == '\b', "FAIL legacy Backspace character");
    event = next();
    verify(event.key == KEY_BACKSPACE && event.has_character &&
           event.character == '\b', "FAIL Backspace event character");
    feed(KEY_BACKSPACE, false);
    next();
    verify(keyboard_get_modifiers() == 0, "FAIL decoder left modifiers active");
    __asm__ volatile("sti" : : : "memory");
}

void keyboard_qmp_tests(void (*check)(bool, const char *)) {
    /* Independent expectations for run_qemu_tests.py's 25 physical key chords. */
    static const struct {
        uint16_t key, modifiers;
        uint8_t character;
        bool text;
    } cases[] = {
        {0x1E, 0, 'a', true}, {0x1E, KEY_MOD_LSHIFT, 'A', true},
        {0x02, KEY_MOD_RSHIFT, '!', true}, {0x1E, KEY_MOD_CAPS, 'A', true},
        {0x1E, KEY_MOD_CAPS | KEY_MOD_LSHIFT, 'a', true}, {0x1E, 0, 'a', true},
        {0x2E, KEY_MOD_LCTRL, 0, false}, {KEY_SPACE, KEY_MOD_RCTRL, 0, false},
        {0x2D, KEY_MOD_LALT, 0, false}, {0x2D, KEY_MOD_RALT, 0, false},
        {KEY_KP_7, KEY_MOD_NUM, '7', true}, {KEY_KP_7, KEY_MOD_NUM | KEY_MOD_LSHIFT, 0, false},
        {KEY_KP_ENTER, KEY_MOD_NUM, '\n', true}, {KEY_KP_DIVIDE, KEY_MOD_NUM, '/', true},
        {KEY_UP, KEY_MOD_NUM, 0, false}, {KEY_DELETE, KEY_MOD_NUM, 0, false},
        {KEY_F1, KEY_MOD_NUM, 0, false}, {KEY_F12, KEY_MOD_NUM, 0, false},
        {KEY_PRINT_SCREEN, KEY_MOD_NUM, 0, false}, {KEY_PAUSE, KEY_MOD_NUM, 0, false},
        {0x1E, KEY_MOD_NUM | KEY_MOD_SCROLL, 'a', true}, {0x1E, 0, 'a', true},
        {0x1E, KEY_MOD_LMETA, 0, false}, {KEY_TAB, 0, '\t', true},
        {KEY_ESCAPE, 0, 27, true},
    };
    for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const char *ready = "READY_KEYBOARD_";
        while (*ready) out(0xE9, *ready++);
        out(0xE9, '0' + i / 10); out(0xE9, '0' + i % 10); out(0xE9, '\n');
        bool pressed = false, released = false;
        uint32_t spins = 0;
        for (;;) {
            struct KeyboardEvent event;
            if (keyboard_read_event(&event)) {
                if (event.key != cases[i].key) continue;
                if (event.pressed) {
                    check(!pressed && !event.repeat, "FAIL duplicate QMP key press");
                    check(event.modifiers == cases[i].modifiers && event.has_character == cases[i].text &&
                          (!event.has_character || event.character == cases[i].character),
                          "FAIL QMP key translation/modifiers");
                    pressed = true;
                } else {
                    check(pressed && !event.has_character, "FAIL QMP key release");
                    released = true;
                }
            } else if (pressed && released && !(keyboard_get_modifiers() & 0xFF)) break;
            else {
                check(++spins < 100000000, "FAIL QMP input timeout");
                __asm__ volatile("pause");
            }
        }
    }
    check(keyboard_get_modifiers() == 0, "FAIL QMP final modifier state");
}
