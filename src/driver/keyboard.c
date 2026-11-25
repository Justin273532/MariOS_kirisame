#include "header/driver/keyboard.h"
#include "header/driver/compositor.h"
#include "header/cpu/portio.h"
#include "header/stdlib/string.h"

const char keyboard_scancode_1_to_ascii_map[256] = {
      0, 0x1B, '1', '2', '3', '4', '5', '6',  '7', '8', '9',  '0',  '-', '=', '\b', '\t',
    'q',  'w', 'e', 'r', 't', 'y', 'u', 'i',  'o', 'p', '[',  ']', '\n',   0,  'a',  's',
    'd',  'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',   0, '\\',  'z', 'x',  'c',  'v',
    'b',  'n', 'm', ',', '.', '/',   0, '*',    0, ' ',   0,    0,    0,   0,    0,    0,
      0,    0,   0,   0,   0,   0,   0,   0,    0,   0, '-',    0,    0,   0,  '+',    0,
      0,    0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,    0,   0,    0,    0,
      0,    0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,    0,   0,    0,    0,
      0,    0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,    0,   0,    0,    0,

      0,    0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,    0,   0,    0,    0,
      0,    0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,    0,   0,    0,    0,
      0,    0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,    0,   0,    0,    0,
      0,    0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,    0,   0,    0,    0,
      0,    0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,    0,   0,    0,    0,
      0,    0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,    0,   0,    0,    0,
      0,    0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,    0,   0,    0,    0,
      0,    0,   0,   0,   0,   0,   0,   0,    0,   0,   0,    0,    0,   0,    0,    0,
};

static const char shifted[128] = {
    [0x02] = '!', [0x03] = '@', [0x04] = '#', [0x05] = '$',
    [0x06] = '%', [0x07] = '^', [0x08] = '&', [0x09] = '*',
    [0x0A] = '(', [0x0B] = ')', [0x0C] = '_', [0x0D] = '+',
    [0x1A] = '{', [0x1B] = '}', [0x27] = ':', [0x28] = '"',
    [0x29] = '~', [0x2B] = '|', [0x33] = '<', [0x34] = '>',
    [0x35] = '?', [0x56] = '|'
};
static const char keypad[13] = {'7', '8', '9', '-', '4', '5', '6',
                                '+', '1', '2', '3', '0', '.'};
static volatile struct KeyboardDriverState keyboard_state;
static struct KeyboardEvent events[KEYBOARD_EVENT_CAPACITY];
static uint32_t head, tail, queued, dropped;
static bool down[256];
static uint16_t modifiers;
static uint8_t pause_position;
static volatile bool ctrl_c_pending = false;

static uint32_t keyboard_irq_save(void) {
    uint32_t flags;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(flags) : : "memory");
    return flags;
}

static void keyboard_irq_restore(uint32_t flags) {
    __asm__ volatile("pushl %0; popfl" : : "r"(flags) : "memory", "cc");
}

bool keyboard_consume_ctrl_c(void) {
    uint32_t flags = keyboard_irq_save();
    bool was = ctrl_c_pending;
    ctrl_c_pending = false;
    keyboard_irq_restore(flags);
    return was;
}


void keyboard_state_activate(void) {
    uint32_t flags = keyboard_irq_save();
    head = tail = queued = 0;
    keyboard_state.keyboard_buffer = 0;
    keyboard_state.keyboard_input_on = true;
    /* Retain held modifiers and prefixes: activation can occur mid-sequence. */
    keyboard_irq_restore(flags);
}

void keyboard_state_deactivate(void) {
    uint32_t flags = keyboard_irq_save();
    keyboard_state.keyboard_input_on = false;
    keyboard_state.keyboard_buffer = 0;
    head = tail = queued = 0;
    keyboard_irq_restore(flags);
}

bool keyboard_read_event(struct KeyboardEvent *event) {
    if (event == 0) return false;
    uint32_t flags = keyboard_irq_save();
    bool available = queued != 0;
    if (available) {
        *event = events[tail];
        tail = (tail + 1) % KEYBOARD_EVENT_CAPACITY;
        --queued;
    }
    keyboard_irq_restore(flags);
    return available;
}

uint16_t keyboard_get_modifiers(void) {
    uint32_t flags = keyboard_irq_save();
    uint16_t result = modifiers;
    keyboard_irq_restore(flags);
    return result;
}

uint32_t keyboard_get_held_mask(void) {
    uint32_t flags = keyboard_irq_save();
    uint32_t mask = 0;
    if (down[0x11]) mask |= (1u << 0);  /* W */
    if (down[0x1E]) mask |= (1u << 1);  /* A */
    if (down[0x1F]) mask |= (1u << 2);  /* S */
    if (down[0x20]) mask |= (1u << 3);  /* D */
    if (down[0x80 | 0x48]) mask |= (1u << 4);  /* UP */
    if (down[0x80 | 0x50]) mask |= (1u << 5);  /* DOWN */
    if (down[0x80 | 0x4B]) mask |= (1u << 6);  /* LEFT */
    if (down[0x80 | 0x4D]) mask |= (1u << 7);  /* RIGHT */
    if (down[0x39]) mask |= (1u << 8);  /* SPACE */
    if (down[0x1D] || down[0x80 | 0x1D]) mask |= (1u << 9);  /* CTRL */
    if (down[0x2A] || down[0x36]) mask |= (1u << 10); /* SHIFT */
    if (down[0x12]) mask |= (1u << 11); /* E */
    if (down[0x21]) mask |= (1u << 12); /* F */
    if (down[0x10]) mask |= (1u << 13); /* Q */
    if (down[0x01]) mask |= (1u << 14); /* ESC */
    if (down[0x02]) mask |= (1u << 15); /* 1 */
    if (down[0x03]) mask |= (1u << 16); /* 2 */
    if (down[0x04]) mask |= (1u << 17); /* 3 */
    if (down[0x05]) mask |= (1u << 18); /* 4 */
    if (down[0x0F] || down[0x32]) mask |= (1u << 19); /* TAB or M */
    if (down[0x13]) mask |= (1u << 20); /* R */
    keyboard_irq_restore(flags);
    return mask;
}

uint32_t keyboard_get_dropped_events(void) {
    uint32_t flags = keyboard_irq_save();
    uint32_t result = dropped;
    keyboard_irq_restore(flags);
    return result;
}

void get_keyboard_buffer(char *buf) {
    if (buf == 0) return;
    uint32_t flags = keyboard_irq_save();
    *buf = keyboard_state.keyboard_buffer;
    keyboard_state.keyboard_buffer = 0;
    keyboard_irq_restore(flags);
}

static void enqueue(struct KeyboardEvent event) {
    if (!keyboard_state.keyboard_input_on) return;
    if (event.pressed && event.has_character && event.character != 0)
        keyboard_state.keyboard_buffer = (char)event.character;
    if (queued == KEYBOARD_EVENT_CAPACITY) { ++dropped; return; }
    events[head] = event;
    head = (head + 1) % KEYBOARD_EVENT_CAPACITY;
    ++queued;
}

static uint16_t modifier_bit(uint16_t key) {
    switch (key) {
        case KEY_LEFT_SHIFT: return KEY_MOD_LSHIFT;
        case KEY_RIGHT_SHIFT: return KEY_MOD_RSHIFT;
        case KEY_LEFT_CTRL: return KEY_MOD_LCTRL;
        case KEY_RIGHT_CTRL: return KEY_MOD_RCTRL;
        case KEY_LEFT_ALT: return KEY_MOD_LALT;
        case KEY_RIGHT_ALT: return KEY_MOD_RALT;
        case KEY_LEFT_META: return KEY_MOD_LMETA;
        case KEY_RIGHT_META: return KEY_MOD_RMETA;
        default: return 0;
    }
}

/*
 * translate: Converts a raw key code + active modifier state (Shift, CapsLock,
 * NumLock, Ctrl, Alt/Meta) into an ASCII character and sets `has_character`.
 */
static void translate(struct KeyboardEvent *event) {
    uint16_t key = event->key;
    bool shift = (modifiers & KEY_MOD_SHIFT) != 0;
    uint8_t c = 0;
    if (key == KEY_BACKSPACE) c = '\b';
    else if (key == KEY_ENTER || key == KEY_KP_ENTER) c = '\n';
    else if (key == KEY_KP_DIVIDE) c = '/';
    else if (key >= KEY_KP_7 && key <= KEY_KP_DECIMAL) {
        if (key == KEY_KP_PLUS || key == KEY_KP_MINUS ||
            (((modifiers & KEY_MOD_NUM) != 0) != shift))
            c = (uint8_t)keypad[key - KEY_KP_7];
    } else if (key < 128) {
        c = (uint8_t)keyboard_scancode_1_to_ascii_map[key];
        if (key == 0x56) c = '\\'; /* ISO extra key with US mapping. */
        if (c >= 'a' && c <= 'z') {
            if (shift != ((modifiers & KEY_MOD_CAPS) != 0)) c -= 'a' - 'A';
        } else if (shift && shifted[key]) c = (uint8_t)shifted[key];
    }
    event->has_character = c != 0 && !(modifiers & KEY_MOD_CTRL);
    /* Alt/Meta shortcuts are events, not accidental plain-text input. */
    if (modifiers & (KEY_MOD_ALT | KEY_MOD_META)) event->has_character = false;
    event->character = c;
}

/*
 * keyboard_handle_scancode: State machine for PS/2 Scancode Set 1.
 * Handles 0xE1 (6-byte Pause), 0xE0 (extended keys like arrows), make/break
 * (bit 7 = 1 on release), modifier/lock keys, Ctrl+C interrupt flagging,
 * compositor hotkeys (F2/Ctrl+Tab/Alt+Tab), and pushes events into the ring buffer.
 */
void keyboard_handle_scancode(uint8_t scancode) {
    if (scancode == 0xFA || scancode == 0xFE) {
        return;
    }
    if (pause_position) {
        static const uint8_t sequence[5] = {0x1D, 0x45, 0xE1, 0x9D, 0xC5};
        if (scancode == sequence[pause_position - 1]) {
            if (++pause_position == 6) {
                pause_position = 0;
                struct KeyboardEvent event = {.key = KEY_PAUSE, .modifiers = modifiers, .pressed = true};
                enqueue(event);
                event.pressed = false; /* Pause has no separate break sequence. */
                enqueue(event);
            }
            return;
        }
        pause_position = 0; /* Recover using the current byte as a new key. */
    }
    if (scancode == 0xE1) {
        keyboard_state.read_extended_mode = false;
        pause_position = 1;
        return;
    }
    if (scancode == 0xE0) { keyboard_state.read_extended_mode = true; return; }
    bool extended = keyboard_state.read_extended_mode;
    keyboard_state.read_extended_mode = false;
    uint8_t code = scancode & 0x7F;
    /* E0 fake shifts surround Print Screen and some keypad sequences. */
    if (code == 0 || code == 0x7F || (extended && (code == 0x2A || code == 0x36))) return;
    uint16_t key = code | (extended ? 0x100 : 0);
    uint8_t index = code | (extended ? 0x80 : 0);
    bool pressed = (scancode & 0x80) == 0;
    bool repeat = pressed && down[index];
    down[index] = pressed;
    uint16_t bit = modifier_bit(key);
    if (pressed) modifiers |= bit;
    else modifiers &= (uint16_t)~bit;
    if (pressed && !repeat) {
        if (key == KEY_CAPS_LOCK) modifiers ^= KEY_MOD_CAPS;
        if (key == KEY_NUM_LOCK) modifiers ^= KEY_MOD_NUM;
        if (key == KEY_SCROLL_LOCK) modifiers ^= KEY_MOD_SCROLL;
    }
    struct KeyboardEvent event = {
        .key = key, .modifiers = modifiers, .pressed = pressed, .repeat = repeat
    };
    if (pressed) translate(&event);
    /* Ctrl+C interrupts any blocking foreground process cleanly */
    if (pressed && !repeat && key == 0x2Eu && (modifiers & KEY_MOD_CTRL)) {
        ctrl_c_pending = true;
    }
    /* Handle F2 / Ctrl+Tab / Alt+Tab and focused GUI window keys immediately on IRQ1 */
    if (compositor_handle_key(event.key, event.has_character ? event.character : 0,
                              event.pressed, event.modifiers)) {
        return;
    }
    enqueue(event);
}

void keyboard_isr(void) {
    uint8_t st = in(KEYBOARD_STATUS_PORT);
    if ((st & 0x01u) == 0 || (st & 0x20u) != 0) {
        /* Ignore empty buffer or PS/2 AUX mouse byte so we never desync mouse packets */
        pic_ack(IRQ_KEYBOARD);
        return;
    }
    uint8_t scancode = in(KEYBOARD_DATA_PORT);
    keyboard_handle_scancode(scancode);
    pic_ack(IRQ_KEYBOARD);
}
