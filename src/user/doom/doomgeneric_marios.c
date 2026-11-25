#include "doomgeneric.h"
#include "doomkeys.h"
#include "doomtype.h"
#include "i_video.h"
#include "header/user/syscall.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

extern boolean palette_changed;
extern struct color colors[256];

static uint8_t dac_pal[768];

/* ============================================================================
 *  1. VGA Mode 13h 320x200x256 Direct Native Palette Video Backend
 * ============================================================================ */
void DG_Init(void) {
    if (user_syscall(SYS_GFX_ENTER, 0, 0, 0) != 0)
        exit(1);
}

/*
 * Presents one rendered 320x200 DOOM frame to the MariOS graphics subsystem.
 * Whenever DOOM updates its 256-color palette (damage flashes, item pickups,
 * radiation suit), scales 8-bit RGB channels down to 6-bit VGA DAC values and
 * pushes them via `SYS_GFX_PALETTE` before blitting `DG_ScreenBuffer`.
 */
void DG_DrawFrame(void) {
    if (palette_changed) {
        for (int i = 0; i < 256; ++i) {
            dac_pal[i * 3 + 0] = (uint8_t)(colors[i].r >> 2);
            dac_pal[i * 3 + 1] = (uint8_t)(colors[i].g >> 2);
            dac_pal[i * 3 + 2] = (uint8_t)(colors[i].b >> 2);
        }
        (void)user_syscall(SYS_GFX_PALETTE, (uintptr_t)dac_pal, 0, 0);
        palette_changed = false;
    }
    (void)user_syscall(SYS_GFX_BLIT, (uintptr_t)DG_ScreenBuffer, 0, 0);
}

uint32_t DG_GetTicksMs(void) {
    /* Kernel PIT runs at 100 Hz -> 1 tick = 10 ms */
    return (uint32_t)user_syscall(SYS_GET_TICKS, 0, 0, 0) * 10u;
}

void DG_SleepMs(uint32_t ms) {
    uint32_t start = DG_GetTicksMs();
    while ((uint32_t)(DG_GetTicksMs() - start) < ms)
        (void)user_syscall(SYS_YIELD, 0, 0, 0);
}

void DG_SetWindowTitle(const char *title) {
    (void)title;
}

void marios_print_error(const char *msg) {
    (void)user_syscall(SYS_GFX_EXIT, 0, 0, 0);
    static const char pfx[] = "DOOM ERROR: ";
    (void)user_syscall(SYS_PUTS, (uintptr_t)pfx, sizeof(pfx) - 1u, 12u);
    if (msg) {
        size_t n = strlen(msg);
        if (n > 0) (void)user_syscall(SYS_PUTS, (uintptr_t)msg, (uint32_t)n, 12u);
    }
    static const char nl[] = "\n";
    (void)user_syscall(SYS_PUTS, (uintptr_t)nl, 1u, 12u);
}

/* ============================================================================
 *  2. Full Make+Break PS/2 Keyboard Translation for Real DOOM 1993
 * ============================================================================ */
/*
 * Maps MariOS PS/2 scancodes and ASCII characters into DOOM's internal keycodes
 * (Ctrl=Fire, Space=Use, Shift=Run, Alt=Strafe, arrows, F1-F10, and lowercase
 * letters). Includes a Set-1 scancode fallback table so key-release events
 * without an ASCII character still unstick movement and action keys cleanly.
 */
static unsigned char translate_marios_key(uint16_t k, uint8_t ch) {
    switch (k) {
        case 0x0001u: return KEY_ESCAPE;
        case 0x000Eu: return KEY_BACKSPACE;
        case 0x000Fu: return KEY_TAB;
        case 0x001Cu:
        case 0x011Cu: return KEY_ENTER;
        case 0x001Du:
        case 0x011Du: return KEY_FIRE;      /* Left/Right Ctrl = Fire */
        case 0x002Au:
        case 0x0036u: return KEY_RSHIFT;    /* Left/Right Shift = Run */
        case 0x0038u:
        case 0x0138u: return KEY_LALT;      /* Alt = Strafe modifier */
        case 0x0039u: return KEY_USE;       /* Space = Open Doors / Switch */
        case 0x0148u: return KEY_UPARROW;
        case 0x0150u: return KEY_DOWNARROW;
        case 0x014Bu: return KEY_LEFTARROW;
        case 0x014Du: return KEY_RIGHTARROW;
        case 0x003Bu: return KEY_F1;
        case 0x003Cu: return KEY_F2;
        case 0x003Du: return KEY_F3;
        case 0x003Eu: return KEY_F4;
        case 0x003Fu: return KEY_F5;
        case 0x0040u: return KEY_F6;
        case 0x0041u: return KEY_F7;
        case 0x0042u: return KEY_F8;
        case 0x0043u: return KEY_F9;
        case 0x0044u: return KEY_F10;
        case 0x000Cu: return KEY_MINUS;
        case 0x000Du: return KEY_EQUALS;
        default: break;
    }
    if (ch >= 'A' && ch <= 'Z') return (unsigned char)(ch + ('a' - 'A'));
    if (ch >= 0x20 && ch <= 0x7E) return ch;
    /* Fallback for release events where driver didn't populate character */
    static const unsigned char sc1_lower[60] = {
        0, KEY_ESCAPE, '1','2','3','4','5','6','7','8','9','0','-','=', KEY_BACKSPACE, KEY_TAB,
        'q','w','e','r','t','y','u','i','o','p','[',']', KEY_ENTER, KEY_FIRE,
        'a','s','d','f','g','h','j','k','l',';','\'','`', KEY_RSHIFT, '\\',
        'z','x','c','v','b','n','m',',','.','/', KEY_RSHIFT, '*', KEY_LALT, KEY_USE, 0, 0
    };
    if (k < sizeof(sc1_lower)) return sc1_lower[k];
    return 0;
}

int DG_GetKey(int *pressed, unsigned char *doomKey) {
    struct UserKeyEvent ev;
    while (user_syscall(SYS_READ_KEY, (uintptr_t)&ev, 1, 0) == 1) {
        unsigned char dk = translate_marios_key(ev.key, ev.character);
        if (dk != 0) {
            *pressed = ev.pressed ? 1 : 0;
            *doomKey = dk;
            return 1;
        }
    }
    return 0;
}

/* ============================================================================
 *  3. Entrypoint (No Sound)
 * ============================================================================ */
int main(int argc, char **argv) {
    (void)argc; (void)argv;
    if (user_syscall(SYS_WAD_INFO, 0, 0, 0) <= 0) {
        static const char err[] = "error: /doom1.wad not found in MariFS\n";
        (void)user_syscall(SYS_PUTS, (uintptr_t)err, sizeof(err) - 1u, 12u);
        return 1;
    }

    static char arg0[] = "doom";
    static char arg1[] = "-iwad";
    static char arg2[] = "doom1.wad";
    static char arg3[] = "-nogui";
    char *dargv[] = { arg0, arg1, arg2, arg3, NULL };

    doomgeneric_Create(4, dargv);
    for (;;) {
        doomgeneric_Tick();
    }
    return 0;
}
