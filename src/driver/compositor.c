#include "header/driver/compositor.h"
#include "header/driver/vbe.h"
#include "header/driver/keyboard.h"
#include "header/memory/kheap.h"
#include "header/stdlib/string.h"

#define WIN_EVENT_QSIZE 64u

struct CompositorWindow {
    bool               used;
    uint32_t           owner_pid;
    int32_t            x;
    int32_t            y;
    uint32_t           w;
    uint32_t           h;
    char               title[32];
    uint32_t          *pixels;
    struct UserWinEvent events[WIN_EVENT_QSIZE];
    uint8_t            ev_head;
    uint8_t            ev_tail;
    uint8_t            ev_count;
};

static struct CompositorWindow windows[COMPOSITOR_MAX_WINDOWS];
static int32_t  z_order[COMPOSITOR_MAX_WINDOWS]; /* bottom .. top */
static uint32_t z_count = 0;
static int32_t  focused_win = -1; /* -1 = shell has keyboard focus */

static int32_t  drag_win = -1;
static int32_t  drag_off_x = 0;
static int32_t  drag_off_y = 0;
static int32_t  mouse_capture_win = -1;
static uint8_t  prev_mouse_buttons = 0;

void compositor_init(void) {
    memset(windows, 0, sizeof(windows));
    z_count = 0;
    focused_win = -1;
    drag_win = -1;
    mouse_capture_win = -1;
    prev_mouse_buttons = 0;
}

/*
 * Enqueues a GUI input/lifecycle event into a window's 64-slot ring buffer.
 * Coalesces consecutive identical-button `MOUSE_MOVE` events in place so rapid
 * cursor motion never overflows the queue, and evicts the oldest entry when full
 * so critical `CLOSE`, click, and key events are never silently dropped.
 */
static void win_push_event(struct CompositorWindow *w, struct UserWinEvent ev) {
    if (!w || !w->used) return;
    /* Coalesce consecutive MOUSE_MOVE events so rapid cursor movement NEVER starves clicks or [X]! */
    if (ev.type == WIN_EVENT_MOUSE_MOVE && w->ev_count > 0) {
        uint8_t last = (uint8_t)((w->ev_head + WIN_EVENT_QSIZE - 1u) % WIN_EVENT_QSIZE);
        if (w->events[last].type == WIN_EVENT_MOUSE_MOVE && w->events[last].buttons == ev.buttons) {
            w->events[last] = ev;
            return;
        }
    }
    if (w->ev_count >= WIN_EVENT_QSIZE) {
        if (ev.type == WIN_EVENT_MOUSE_MOVE) return;
        /* Never drop critical events (CLOSE / MOUSE_DOWN / MOUSE_UP / KEY): evict oldest entry! */
        w->ev_tail = (uint8_t)((w->ev_tail + 1u) % WIN_EVENT_QSIZE);
        w->ev_count--;
    }
    w->events[w->ev_head] = ev;
    w->ev_head = (uint8_t)((w->ev_head + 1u) % WIN_EVENT_QSIZE);
    w->ev_count++;
}

static void z_bring_to_front(int32_t id) {
    for (uint32_t i = 0; i < z_count; ++i) {
        if (z_order[i] == id) {
            for (uint32_t j = i; j + 1u < z_count; ++j)
                z_order[j] = z_order[j + 1u];
            z_order[z_count - 1u] = id;
            return;
        }
    }
}

static void z_remove(int32_t id) {
    for (uint32_t i = 0; i < z_count; ++i) {
        if (z_order[i] == id) {
            for (uint32_t j = i; j + 1u < z_count; ++j)
                z_order[j] = z_order[j + 1u];
            z_count--;
            return;
        }
    }
}

uint32_t compositor_window_count(void) {
    return z_count;
}

bool compositor_get_window_dims(uint32_t caller_pid, int32_t win_id, uint32_t *out_w, uint32_t *out_h) {
    if (win_id < 0 || win_id >= (int32_t)COMPOSITOR_MAX_WINDOWS) return false;
    struct CompositorWindow *w = &windows[win_id];
    if (!w->used || w->owner_pid != caller_pid) return false;
    if (out_w) *out_w = w->w;
    if (out_h) *out_h = w->h;
    return true;
}

static void fill_rect_clipped(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb,
                              int32_t cx0, int32_t cy0, int32_t cx1, int32_t cy1) {
    int32_t x0 = x > cx0 ? x : cx0;
    int32_t y0 = y > cy0 ? y : cy0;
    int32_t x1 = (x + w) < cx1 ? (x + w) : cx1;
    int32_t y1 = (y + h) < cy1 ? (y + h) : cy1;
    if (x0 < x1 && y0 < y1)
        vbe_fill_rect(x0, y0, x1 - x0, y1 - y0, rgb);
}

static void blend_rect_clipped(int32_t x, int32_t y, int32_t w, int32_t h, uint32_t rgb, uint8_t alpha,
                               int32_t cx0, int32_t cy0, int32_t cx1, int32_t cy1) {
    int32_t x0 = x > cx0 ? x : cx0;
    int32_t y0 = y > cy0 ? y : cy0;
    int32_t x1 = (x + w) < cx1 ? (x + w) : cx1;
    int32_t y1 = (y + h) < cy1 ? (y + h) : cy1;
    if (x0 < x1 && y0 < y1)
        vbe_blend_rect(x0, y0, x1 - x0, y1 - y0, rgb, alpha);
}

/*
 * Renders one decorated GUI window (drop shadow, border, titlebar, `[X]` button,
 * and client RGB32 buffer) strictly clipped to `[rx0, rx1) x [ry0, ry1)`.
 * Clipping keeps partial dirty-rect redraws fast and prevents translucent drop
 * shadows outside the dirty rectangle from being alpha-blended twice.
 */
static void draw_window_clipped(uint32_t *back, struct CompositorWindow *w, bool is_focus,
                                int32_t rx0, int32_t ry0, int32_t rx1, int32_t ry1) {
    int32_t fx = w->x;
    int32_t fy = w->y;
    int32_t fw = (int32_t)w->w + 4;
    int32_t fh = (int32_t)w->h + (int32_t)COMPOSITOR_TITLEBAR_H + 4;
    if (fx + fw + 4 <= rx0 || fx >= rx1 || fy + fh + 4 <= ry0 || fy >= ry1)
        return;

    /* Soft drop shadow (clipped so untouched regions never double-darken) */
    blend_rect_clipped(fx + 4, fy + 4, fw, fh, 0x00000000u, 110u, rx0, ry0, rx1, ry1);

    /* Outer window border */
    uint32_t border = is_focus ? 0x00FFE066u : 0x0052648Cu;
    fill_rect_clipped(fx, fy, fw, fh, border, rx0, ry0, rx1, ry1);

    /* Titlebar */
    uint32_t tb_bg = is_focus ? 0x00263668u : 0x001A223Cu;
    fill_rect_clipped(fx + 2, fy + 2, (int32_t)w->w, (int32_t)COMPOSITOR_TITLEBAR_H - 2, tb_bg, rx0, ry0, rx1, ry1);
    int32_t bx = fx + (int32_t)w->w - 16;
    int32_t by = fy + 3;
    int32_t title_clip_x1 = bx < rx1 ? bx : rx1;
    uint32_t title_fg = is_focus ? 0x00FFE066u : 0x00B8C8E4u;
    for (uint32_t ti = 0; w->title[ti]; ++ti) {
        vbe_draw_char_clipped(fx + 8 + (int32_t)ti * 8, fy + 3, w->title[ti], title_fg,
                              rx0, ry0, title_clip_x1, ry1);
    }

    /* Close [X] button at top-right */
    fill_rect_clipped(bx, by, 15, 14, 0x00D94352u, rx0, ry0, rx1, ry1);
    vbe_draw_char_clipped(bx + 4, by - 1, 'X', 0x00FFFFFFu, rx0, ry0, rx1, ry1);

    /* Clipped client RGB32 pixel buffer */
    if (w->pixels) {
        int32_t cx0 = fx + 2;
        int32_t cy0 = fy + (int32_t)COMPOSITOR_TITLEBAR_H;
        int32_t bx0 = cx0 > rx0 ? cx0 : rx0;
        int32_t by0 = cy0 > ry0 ? cy0 : ry0;
        int32_t bx1 = (cx0 + (int32_t)w->w) < rx1 ? (cx0 + (int32_t)w->w) : rx1;
        int32_t by1 = (cy0 + (int32_t)w->h) < ry1 ? (cy0 + (int32_t)w->h) : ry1;
        if (bx0 < bx1 && by0 < by1) {
            uint32_t span_bytes = (uint32_t)(bx1 - bx0) * sizeof(uint32_t);
            for (int32_t py = by0; py < by1; ++py) {
                uint32_t *dst = back + (uint32_t)py * VBE_WIDTH + (uint32_t)bx0;
                const uint32_t *src = w->pixels + (uint32_t)(py - cy0) * w->w + (uint32_t)(bx0 - cx0);
                memcpy(dst, src, span_bytes);
            }
        }
    }
}

/*
 * Composites all active GUI windows bottom-to-top in Z-order onto the VBE
 * backbuffer inside the dirty rectangle `(rx, ry, rw, rh)`. Takes a fast direct
 * `memcpy` path when the dirty rect lies entirely inside a window's client area,
 * and falls back to full clipped chrome + shadow drawing otherwise.
 */
void compositor_composite_rect(int32_t rx, int32_t ry, int32_t rw, int32_t rh) {
    if (!vbe_is_active() || vbe_is_fullscreen() || z_count == 0 || rw <= 0 || rh <= 0) return;
    uint32_t *back = vbe_get_backbuffer();
    if (!back) return;
    int32_t rx0 = rx < 0 ? 0 : rx;
    int32_t ry0 = ry < 0 ? 0 : ry;
    int32_t rx1 = (rx + rw > (int32_t)VBE_WIDTH) ? (int32_t)VBE_WIDTH : (rx + rw);
    int32_t ry1 = (ry + rh > (int32_t)VBE_TASKBAR_Y) ? (int32_t)VBE_TASKBAR_Y : (ry + rh);
    if (rx0 >= rx1 || ry0 >= ry1) return;

    for (uint32_t zi = 0; zi < z_count; ++zi) {
        int32_t id = z_order[zi];
        if (id < 0 || id >= (int32_t)COMPOSITOR_MAX_WINDOWS || !windows[id].used) continue;
        struct CompositorWindow *w = &windows[id];
        int32_t cx0 = w->x + 2;
        int32_t cy0 = w->y + (int32_t)COMPOSITOR_TITLEBAR_H;
        int32_t cx1 = cx0 + (int32_t)w->w;
        int32_t cy1 = cy0 + (int32_t)w->h;
        if (w->pixels && rx0 >= cx0 && ry0 >= cy0 && rx1 <= cx1 && ry1 <= cy1) {
            uint32_t span_bytes = (uint32_t)(rx1 - rx0) * sizeof(uint32_t);
            for (int32_t py = ry0; py < ry1; ++py) {
                uint32_t *dst = back + (uint32_t)py * VBE_WIDTH + (uint32_t)rx0;
                const uint32_t *src = w->pixels + (uint32_t)(py - cy0) * w->w + (uint32_t)(rx0 - cx0);
                memcpy(dst, src, span_bytes);
            }
        } else {
            draw_window_clipped(back, w, id == focused_win, rx0, ry0, rx1, ry1);
        }
    }
}

void compositor_composite_on_vbe(void) {
    compositor_composite_rect(0, 0, (int32_t)VBE_WIDTH, (int32_t)VBE_TASKBAR_Y);
}

/*
 * Allocates a new compositor window owned by `owner_pid` with an RGB32 backing
 * buffer from `kheap`. Cascades default screen coordinates when `x` or `y` is
 * negative, appends the window to the top of Z-order while leaving keyboard
 * focus on the shell until clicked, and triggers a full desktop redraw.
 */
int32_t compositor_create_window(uint32_t owner_pid, int32_t x, int32_t y,
                                 uint32_t w, uint32_t h, const char *title) {
    if (!vbe_is_active() || owner_pid == 0 || w < 32u || h < 32u || w > 560u || h > 400u)
        return -1;
    int32_t slot = -1;
    for (uint32_t i = 0; i < COMPOSITOR_MAX_WINDOWS; ++i) {
        if (!windows[i].used) { slot = (int32_t)i; break; }
    }
    if (slot < 0) return -1;

    uint32_t *buf = (uint32_t *)kzalloc(w * h * sizeof(uint32_t));
    if (!buf) return -1;

    /* Default smart side-by-side placement if x or y < 0 */
    if (x < 0) x = (int32_t)VBE_WIDTH - (int32_t)w - 14 - (slot * 18);
    if (y < 0) y = 16 + (slot * 26);
    if (x < 4) x = 4;
    if (y < 4) y = 4;

    struct CompositorWindow *win = &windows[slot];
    memset(win, 0, sizeof(*win));
    win->used = true;
    win->owner_pid = owner_pid;
    win->x = x;
    win->y = y;
    win->w = w;
    win->h = h;
    win->pixels = buf;
    if (title) {
        uint32_t i = 0;
        for (; i < 31u && title[i]; ++i) win->title[i] = title[i];
        win->title[i] = '\0';
    } else {
        memcpy(win->title, "Window", 7u);
    }

    z_order[z_count++] = slot;
    /* Keep shell focused by default unless user clicks window or presses Alt+Tab */
    vbe_term_redraw_all();
    return slot;
}

bool compositor_present_window(uint32_t caller_pid, int32_t win_id, const uint32_t *rgb32) {
    if (win_id < 0 || win_id >= (int32_t)COMPOSITOR_MAX_WINDOWS || !rgb32) return false;
    struct CompositorWindow *w = &windows[win_id];
    if (!w->used || w->owner_pid != caller_pid || !w->pixels) return false;
    memcpy(w->pixels, rgb32, w->w * w->h * sizeof(uint32_t));
    if (!vbe_is_fullscreen()) {
        /* Composite only this window's client area (respecting z-order, without re-darkening shadows!) */
        int32_t cx = w->x + 2;
        int32_t cy = w->y + (int32_t)COMPOSITOR_TITLEBAR_H;
        compositor_composite_rect(cx, cy, (int32_t)w->w, (int32_t)w->h);
        vbe_present_rect(cx, cy, (int32_t)w->w, (int32_t)w->h);
    }
    return true;
}

bool compositor_destroy_window(uint32_t caller_pid, int32_t win_id) {
    if (win_id < 0 || win_id >= (int32_t)COMPOSITOR_MAX_WINDOWS) return false;
    struct CompositorWindow *w = &windows[win_id];
    if (!w->used) return false;
    if (caller_pid != 0 && w->owner_pid != caller_pid) return false;
    if (w->pixels) kfree(w->pixels);
    memset(w, 0, sizeof(*w));
    z_remove(win_id);
    if (focused_win == win_id) focused_win = -1;
    if (drag_win == win_id) drag_win = -1;
    if (mouse_capture_win == win_id) mouse_capture_win = -1;
    vbe_term_redraw_all();
    return true;
}

void compositor_destroy_by_pid(uint32_t pid) {
    bool changed = false;
    for (uint32_t i = 0; i < COMPOSITOR_MAX_WINDOWS; ++i) {
        if (windows[i].used && windows[i].owner_pid == pid) {
            if (windows[i].pixels) kfree(windows[i].pixels);
            memset(&windows[i], 0, sizeof(windows[i]));
            z_remove((int32_t)i);
            if (focused_win == (int32_t)i) focused_win = -1;
            if (drag_win == (int32_t)i) drag_win = -1;
            if (mouse_capture_win == (int32_t)i) mouse_capture_win = -1;
            changed = true;
        }
    }
    if (changed) vbe_term_redraw_all();
}

bool compositor_poll_event(uint32_t caller_pid, int32_t win_id, struct UserWinEvent *out_ev) {
    if (win_id < 0 || win_id >= (int32_t)COMPOSITOR_MAX_WINDOWS || !out_ev) return false;
    struct CompositorWindow *w = &windows[win_id];
    if (!w->used || w->owner_pid != caller_pid) return false;
    if (w->ev_count == 0) {
        memset(out_ev, 0, sizeof(*out_ev));
        return false;
    }
    *out_ev = w->events[w->ev_tail];
    w->ev_tail = (uint8_t)((w->ev_tail + 1u) % WIN_EVENT_QSIZE);
    w->ev_count--;
    return true;
}

/*
 * compositor_handle_mouse: Routes mouse events top-down through Z-ordered GUI
 * windows—handling dirty-rect titlebar dragging, [X] close button, focus switching,
 * mouse-button capture across client boundaries, and client mouse events.
 */
void compositor_handle_mouse(int32_t x, int32_t y, uint8_t buttons) {
    if (!vbe_is_active() || vbe_is_fullscreen()) return;
    uint8_t prev_buttons = prev_mouse_buttons;
    prev_mouse_buttons = buttons;
    bool left_now = (buttons & 1u) != 0;
    bool left_was = (prev_buttons & 1u) != 0;
    uint8_t newly_pressed  = (uint8_t)(buttons & ~prev_buttons);
    uint8_t newly_released = (uint8_t)(prev_buttons & ~buttons);

    /* Active titlebar drag (redraw only union of old + new window rects!) */
    if (drag_win >= 0) {
        if (!left_now || !windows[drag_win].used) {
            drag_win = -1;
        } else {
            struct CompositorWindow *w = &windows[drag_win];
            int32_t old_x = w->x;
            int32_t old_y = w->y;
            int32_t nx = x - drag_off_x;
            int32_t ny = y - drag_off_y;
            if (nx < 0) nx = 0;
            if (ny < 0) ny = 0;
            if (nx > (int32_t)VBE_WIDTH - 48) nx = (int32_t)VBE_WIDTH - 48;
            if (ny > (int32_t)VBE_TASKBAR_Y - 24) ny = (int32_t)VBE_TASKBAR_Y - 24;
            if (nx != old_x || ny != old_y) {
                int32_t fw = (int32_t)w->w + 8;
                int32_t fh = (int32_t)w->h + (int32_t)COMPOSITOR_TITLEBAR_H + 8;
                int32_t ux0 = old_x < nx ? old_x : nx;
                int32_t uy0 = old_y < ny ? old_y : ny;
                int32_t ux1 = (old_x > nx ? old_x : nx) + fw;
                int32_t uy1 = (old_y > ny ? old_y : ny) + fh;
                w->x = nx;
                w->y = ny;
                vbe_term_redraw_rect(ux0, uy0, ux1 - ux0, uy1 - uy0);
            }
            return;
        }
    }

    if (mouse_capture_win >= 0 && !windows[mouse_capture_win].used)
        mouse_capture_win = -1;

    /* Hit test top-down */
    int32_t hit = -1;
    for (int32_t zi = (int32_t)z_count - 1; zi >= 0; --zi) {
        int32_t id = z_order[zi];
        struct CompositorWindow *w = &windows[id];
        if (!w->used) continue;
        if (x >= w->x && x < w->x + (int32_t)w->w + 4 &&
            y >= w->y && y < w->y + (int32_t)w->h + (int32_t)COMPOSITOR_TITLEBAR_H + 4) {
            hit = id;
            break;
        }
    }

    if (left_now && !left_was) {
        if (hit >= 0) {
            struct CompositorWindow *w = &windows[hit];
            focused_win = hit;
            z_bring_to_front(hit);
            /* Check close button [X] */
            int32_t bx = w->x + (int32_t)w->w - 16;
            int32_t by = w->y + 3;
            if (x >= bx && x < bx + 15 && y >= by && y < by + 15) {
                struct UserWinEvent ev = { .type = WIN_EVENT_CLOSE };
                win_push_event(w, ev);
            } else if (y < w->y + (int32_t)COMPOSITOR_TITLEBAR_H) {
                drag_win = hit;
                drag_off_x = x - w->x;
                drag_off_y = y - w->y;
            } else {
                mouse_capture_win = hit;
                struct UserWinEvent ev = {
                    .type = WIN_EVENT_MOUSE_DOWN, .buttons = buttons,
                    .mx = (int16_t)(x - (w->x + 2)),
                    .my = (int16_t)(y - (w->y + (int32_t)COMPOSITOR_TITLEBAR_H)),
                };
                win_push_event(w, ev);
            }
            vbe_term_redraw_all();
        } else {
            /* Clicked desktop/shell area -> return focus to shell! */
            mouse_capture_win = -1;
            if (focused_win != -1) {
                focused_win = -1;
                vbe_term_redraw_all();
            }
        }
    } else if (mouse_capture_win >= 0) {
        struct CompositorWindow *w = &windows[mouse_capture_win];
        struct UserWinEvent ev = {
            .type = newly_released ? WIN_EVENT_MOUSE_UP :
                    (newly_pressed ? WIN_EVENT_MOUSE_DOWN : WIN_EVENT_MOUSE_MOVE),
            .buttons = buttons,
            .mx = (int16_t)(x - (w->x + 2)),
            .my = (int16_t)(y - (w->y + (int32_t)COMPOSITOR_TITLEBAR_H)),
        };
        win_push_event(w, ev);
        if (buttons == 0)
            mouse_capture_win = -1;
    } else if (hit >= 0 && hit == focused_win) {
        struct CompositorWindow *w = &windows[hit];
        if (y >= w->y + (int32_t)COMPOSITOR_TITLEBAR_H) {
            uint8_t ev_type = WIN_EVENT_MOUSE_MOVE;
            if (newly_pressed) {
                ev_type = WIN_EVENT_MOUSE_DOWN;
                mouse_capture_win = hit;
            } else if (newly_released) {
                ev_type = WIN_EVENT_MOUSE_UP;
            }
            struct UserWinEvent ev = {
                .type = ev_type,
                .buttons = buttons,
                .mx = (int16_t)(x - (w->x + 2)),
                .my = (int16_t)(y - (w->y + (int32_t)COMPOSITOR_TITLEBAR_H)),
            };
            win_push_event(w, ev);
        }
    }
}

/*
 * Intercepts keyboard events before they reach the terminal shell when GUI
 * windows exist. Handles `F2`, `Ctrl+Tab`, and `Alt+Tab` to cycle focus
 * deterministically across Shell and open windows, or forwards key presses to
 * the currently focused window's event queue (returning true when consumed).
 */
bool compositor_handle_key(uint16_t key, uint8_t ch, bool pressed, uint16_t mods) {
    if (!vbe_is_active() || vbe_is_fullscreen() || z_count == 0)
        return false;
    /* F2, Ctrl+Tab, or Alt+Tab cycles focus between Shell (-1) and GUI windows!
     * (F2 and Ctrl+Tab never get intercepted by the host OS window manager in QEMU.) */
    bool is_switch = pressed && (
        key == KEY_F2 ||
        (key == KEY_TAB && (mods & (KEY_MOD_ALT | KEY_MOD_CTRL)))
    );
    if (is_switch) {
        /* Cycle deterministically by window slot ID: Shell (-1) -> win0 -> win1 -> ... -> Shell (-1) */
        int32_t next_focus = -1;
        for (int32_t id = focused_win + 1; id < (int32_t)COMPOSITOR_MAX_WINDOWS; ++id) {
            if (windows[id].used) {
                next_focus = id;
                break;
            }
        }
        focused_win = next_focus;
        if (focused_win >= 0) z_bring_to_front(focused_win);
        vbe_term_redraw_all();
        return true;
    }
    if (focused_win >= 0 && windows[focused_win].used) {
        struct UserWinEvent ev = {
            .type = WIN_EVENT_KEY, .key = key, .character = ch, .pressed = pressed ? 1u : 0u,
        };
        win_push_event(&windows[focused_win], ev);
        return true;
    }
    return false;
}
