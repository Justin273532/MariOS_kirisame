#include "header/user/syscall.h"
#include "header/stdlib/string.h"
#include <stdbool.h>
#include <stdint.h>

/* ============================================================================
 *  Google Doodle Pac-Man for MariOS — VGA Mode 13h (320x200, 256-color)
 *  Authentic GOOGLE neon maze, 4-ghost Namco/Google AI (Blinky/Pinky/Inky/Clyde),
 *  Scatter/Chase waves, Frightened combo (200/400/800/1600), Warp Tunnel,
 *  Bonus Fruits, Extra Life, Level Progression, and Clean Exit to Shell.
 * ============================================================================ */

#define SCREEN_W 320
#define SCREEN_H 200
#define TILE_SZ  8
#define MAZE_W   39
#define MAZE_H   21
#define MAZE_OX  4
#define MAZE_OY  16

/* Custom 256-color VGA DAC palette indices */
enum Color {
    COL_BLACK        = 0,
    COL_WALL_BLUE    = 1,
    COL_WALL_FILL_B  = 2,
    COL_WALL_HI_B    = 3,
    COL_PACMAN       = 4,
    COL_PACMAN_HI    = 5,
    COL_PELLET       = 6,
    COL_WHITE        = 7,
    COL_BLINKY       = 8,
    COL_PINKY        = 9,
    COL_INKY         = 10,
    COL_CLYDE        = 11,
    COL_PUPIL        = 12,
    COL_FRIGHT_BLUE  = 13,
    COL_FRIGHT_FACE  = 14,
    COL_GATE_PINK    = 15,
    COL_CHERRY_RED   = 16,
    COL_LEAF_GREEN   = 17,
    COL_STEM_BROWN   = 18,
    COL_POPUP_CYAN   = 19,
    COL_READY_YEL    = 20,
    COL_GAMEOVER_RED = 21,
    COL_GOOGLE_G_BD  = 22, /* Google Blue border */
    COL_GOOGLE_G_IN  = 23, /* Google Blue fill */
    COL_GOOGLE_R_BD  = 24, /* Google Red border */
    COL_GOOGLE_R_IN  = 25, /* Google Red fill */
    COL_GOOGLE_Y_BD  = 26, /* Google Yellow border */
    COL_GOOGLE_Y_IN  = 27, /* Google Yellow fill */
    COL_GOOGLE_L_BD  = 28, /* Google Green border */
    COL_GOOGLE_L_IN  = 29, /* Google Green fill */
    COL_HUD_GRAY     = 30,
    COL_HUD_DIM      = 31,
    COL_FRIGHT_RED   = 32,
    COL_ORANGE_FRUIT = 33,
    COL_MELON_DARK   = 34,
};

/* Directions ordered by authentic Pac-Man tie-break priority: UP, LEFT, DOWN, RIGHT */
enum Dir {
    DIR_UP    = 0,
    DIR_LEFT  = 1,
    DIR_DOWN  = 2,
    DIR_RIGHT = 3,
    DIR_NONE  = 4,
};

static const int8_t DIR_DX[5] = {  0, -1,  0,  1,  0 };
static const int8_t DIR_DY[5] = { -1,  0,  1,  0,  0 };
static const uint8_t DIR_OPP[5] = { DIR_DOWN, DIR_RIGHT, DIR_UP, DIR_LEFT, DIR_NONE };

enum GhostId {
    GHOST_BLINKY = 0,
    GHOST_PINKY  = 1,
    GHOST_INKY   = 2,
    GHOST_CLYDE  = 3,
};

enum GhostMode {
    GM_HOUSE      = 0,
    GM_EXITING    = 1,
    GM_ACTIVE     = 2,
    GM_FRIGHTENED = 3,
    GM_EATEN      = 4,
    GM_ENTERING   = 5,
};

enum GameState {
    GS_READY       = 0,
    GS_PLAYING     = 1,
    GS_EAT_PAUSE   = 2,
    GS_DYING       = 3,
    GS_LEVEL_CLEAR = 4,
    GS_GAME_OVER   = 5,
    GS_PAUSED      = 6,
};

/*
 * Iconic 39x21 Google Doodle Pac-Man Maze ("G O O G L E"):
 *   '#' = outer classic Pac-Man neon blue wall
 *   '1' = 'G' (Google Blue)      '2' = 'O' (Google Red)
 *   '3' = 'O' Ghost House (Yel)  '4' = 'g' (Google Blue)
 *   '5' = 'l' (Google Green)     '6' = 'e' (Google Red)
 *   '-' = Ghost House pink gate  'H' = Ghost House interior
 *   '.' = Pellet (10 pts)        'o' = Power Pellet (50 pts)
 *   ' ' = Empty walkable space (warp tunnel / spawn)
 */
static const char MAZE_TEMPLATE[MAZE_H][MAZE_W + 1] = {
    "#######################################", /* 00 */
    "#o.................#.................o#", /* 01 */
    "#.#####.#####.###..#..###.#####.#####.#", /* 02 */
    "#.....................................#", /* 03 */
    "#.11111.22.22.333---333.44444.5...666.#", /* 04 G O O G L E */
    "#.1.....2...2.3HHHHHHH3.4.....5...6...#", /* 05 */
    "#.1.111.2.2.2.3HHHHHHH3.4.444.5...6.6.#", /* 06 */
    "#.1...1.2.2.2.3HHHHHHH3.4...4.5...6...#", /* 07 */
    "#.1.1.1.2.2.2.333333333.4.4.4.5...6.6.#", /* 08 */
    "#.1...1.2...2...........4...4.5...6...#", /* 09 Fruit at (18,9) */
    " .......2.2.2..#######..4...4.....6.6. ", /* 10 warp tunnel */
    "#.1...1.2...2...........4...4.5...6...#", /* 11 */
    "#.11111.22.22.####.####.44444.555.666.#", /* 12 bottom of G O O G L E */
    "#.............#... ...#...............#", /* 13 Pac-Man at (18,13) */
    "#.#####.#####.#.#####.#.#####.#######.#", /* 14 */
    "#.#...#.#...#.#.#...#.#.#...#.#.....#.#", /* 15 */
    "#.#.#.#.#.#.#...#.#.#...#.#.#.#.###.#.#", /* 16 */
    "#...#...#.#.#####.#.#####.#.#...#...#.#", /* 17 */
    "#.#######.#.......#.......#.#####.###.#", /* 18 */
    "#o...................................o#", /* 19 */
    "#######################################", /* 20 */
};

/* Ghost House geometry constants */
#define HOUSE_EXIT_TX  18
#define HOUSE_EXIT_TY   3
#define HOUSE_DOOR_TY   4
#define HOUSE_HOME_TX  18
#define HOUSE_HOME_TY   6
#define PACMAN_START_TX 18
#define PACMAN_START_TY 13
#define FRUIT_TX        18
#define FRUIT_TY        9

struct Pacman {
    int32_t x, y;      /* sub-pixel coordinates: tile * 8 */
    uint8_t dir;
    uint8_t want_dir;
    uint16_t speed_acc;
    uint8_t anim_tick;
    bool moving;
};

struct Ghost {
    uint8_t id;
    int32_t x, y;
    uint8_t dir;
    uint8_t mode;
    uint16_t speed_acc;
    uint16_t release_timer;
    int32_t home_x, home_y;
    int32_t scatter_tx, scatter_ty;
    uint8_t color;
};

struct Popup {
    int32_t x, y;
    uint16_t value;
    uint16_t timer;
};

static uint8_t fb[SCREEN_W * SCREEN_H];
static uint8_t palette[768];
static char maze[MAZE_H][MAZE_W];

static struct Pacman pac;
static struct Ghost ghosts[4];
static struct Popup popup;

static uint32_t score = 0;
static uint32_t high_score = 0;
static uint8_t lives = 3;
static uint8_t level = 1;
static bool extra_life_awarded = false;

static uint16_t dots_total = 0;
static uint16_t dots_eaten = 0;
static uint8_t game_state = GS_READY;
static uint16_t state_timer = 0;
static uint16_t fright_timer = 0;
static uint8_t ghost_eat_combo = 0;

static uint8_t wave_index = 0;
static uint16_t wave_timer = 0;
static bool global_scatter = true;

static bool fruit_active = false;
static uint16_t fruit_timer = 0;
static uint8_t fruit_spawned_count = 0;

static uint32_t frame_count = 0;
static uint32_t rng_state = 0x13579BDFu;

/* Scatter / Chase wave durations in 50 Hz frames */
static const uint16_t WAVE_FRAMES[8] = {
    350, 1000, 350, 1000, 250, 1000, 250, 60000
};

static const uint16_t FRUIT_SCORES[5] = { 100, 300, 500, 700, 1000 };

/* ---------------- Helper utilities ---------------- */
static uint32_t rng_next(void) {
    rng_state = rng_state * 1664525u + 1013904223u;
    return rng_state;
}

static bool is_wall_char(char c) {
    return c == '#' || (c >= '1' && c <= '6');
}

static bool is_tile_passable_pacman(int32_t tx, int32_t ty) {
    if (ty < 0 || ty >= MAZE_H) return false;
    if (tx < 0 || tx >= MAZE_W) return (ty == 10);
    char c = maze[ty][tx];
    return !is_wall_char(c) && c != '-' && c != 'H';
}

static bool is_tile_passable_ghost(int32_t tx, int32_t ty, uint8_t mode) {
    if (ty < 0 || ty >= MAZE_H) return false;
    if (tx < 0 || tx >= MAZE_W) return (ty == 10);
    char c = maze[ty][tx];
    if (is_wall_char(c)) return false;
    if (c == '-' || c == 'H') {
        return (mode == GM_EXITING || mode == GM_EATEN || mode == GM_ENTERING || mode == GM_HOUSE);
    }
    return true;
}

/* ---------------- Palette Setup (6-bit VGA RGB 0..63) ---------------- */
static void set_pal(uint8_t idx, uint8_t r8, uint8_t g8, uint8_t b8) {
    palette[idx * 3 + 0] = (uint8_t)(r8 >> 2);
    palette[idx * 3 + 1] = (uint8_t)(g8 >> 2);
    palette[idx * 3 + 2] = (uint8_t)(b8 >> 2);
}

static void init_palette(void) {
    memset(palette, 0, sizeof(palette));
    set_pal(COL_BLACK,        0x00, 0x00, 0x00);
    set_pal(COL_WALL_BLUE,    0x21, 0x21, 0xDE);
    set_pal(COL_WALL_FILL_B,  0x06, 0x06, 0x3C);
    set_pal(COL_WALL_HI_B,    0x58, 0x64, 0xFF);
    set_pal(COL_PACMAN,       0xFF, 0xFF, 0x00);
    set_pal(COL_PACMAN_HI,    0xFF, 0xFF, 0x90);
    set_pal(COL_PELLET,       0xFF, 0xB8, 0x97);
    set_pal(COL_WHITE,        0xFF, 0xFF, 0xFF);
    set_pal(COL_BLINKY,       0xFF, 0x10, 0x10);
    set_pal(COL_PINKY,        0xFF, 0xB8, 0xFF);
    set_pal(COL_INKY,         0x00, 0xFF, 0xFF);
    set_pal(COL_CLYDE,        0xFF, 0xB8, 0x52);
    set_pal(COL_PUPIL,        0x18, 0x38, 0xF8);
    set_pal(COL_FRIGHT_BLUE,  0x20, 0x28, 0xFF);
    set_pal(COL_FRIGHT_FACE,  0xFF, 0xB8, 0xAE);
    set_pal(COL_GATE_PINK,    0xFF, 0xB8, 0xDE);
    set_pal(COL_CHERRY_RED,   0xFF, 0x18, 0x30);
    set_pal(COL_LEAF_GREEN,   0x00, 0xE8, 0x20);
    set_pal(COL_STEM_BROWN,   0xCC, 0x80, 0x30);
    set_pal(COL_POPUP_CYAN,   0x00, 0xF0, 0xFF);
    set_pal(COL_READY_YEL,    0xFF, 0xF0, 0x10);
    set_pal(COL_GAMEOVER_RED, 0xFF, 0x24, 0x24);
    /* Google Logo Tints (Authentic Google Doodle Pac-Man palette) */
    set_pal(COL_GOOGLE_G_BD,  0x38, 0x78, 0xFF);
    set_pal(COL_GOOGLE_G_IN,  0x0C, 0x1C, 0x5C);
    set_pal(COL_GOOGLE_R_BD,  0xF0, 0x44, 0x38);
    set_pal(COL_GOOGLE_R_IN,  0x54, 0x10, 0x10);
    set_pal(COL_GOOGLE_Y_BD,  0xFF, 0xC4, 0x18);
    set_pal(COL_GOOGLE_Y_IN,  0x4C, 0x38, 0x06);
    set_pal(COL_GOOGLE_L_BD,  0x30, 0xB8, 0x54);
    set_pal(COL_GOOGLE_L_IN,  0x0C, 0x44, 0x18);
    set_pal(COL_HUD_GRAY,     0xA8, 0xB0, 0xC8);
    set_pal(COL_HUD_DIM,      0x34, 0x38, 0x50);
    set_pal(COL_FRIGHT_RED,   0xFF, 0x28, 0x28);
    set_pal(COL_ORANGE_FRUIT, 0xFF, 0x88, 0x00);
    set_pal(COL_MELON_DARK,   0x00, 0x8C, 0x20);
}

/* ---------------- Low-level 320x200 Drawing Primitives ---------------- */
static inline void put_px(int32_t x, int32_t y, uint8_t col) {
    if ((uint32_t)x < SCREEN_W && (uint32_t)y < SCREEN_H)
        fb[y * SCREEN_W + x] = col;
}

static void fill_rect(int32_t x, int32_t y, int32_t w, int32_t h, uint8_t col) {
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > SCREEN_W) w = SCREEN_W - x;
    if (y + h > SCREEN_H) h = SCREEN_H - y;
    if (w <= 0 || h <= 0) return;
    for (int32_t row = 0; row < h; ++row)
        memset(&fb[(y + row) * SCREEN_W + x], col, (size_t)w);
}

/* Crisp 5x7 arcade bitmap font */
static uint8_t glyph_row(char ch, int row) {
    static const uint8_t digits[10][7] = {
        {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* 0 */
        {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* 1 */
        {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, /* 2 */
        {0x0E,0x11,0x01,0x06,0x01,0x11,0x0E}, /* 3 */
        {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* 4 */
        {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* 5 */
        {0x06,0x08,0x10,0x1E,0x11,0x11,0x0E}, /* 6 */
        {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* 7 */
        {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* 8 */
        {0x0E,0x11,0x11,0x0F,0x01,0x02,0x0C}, /* 9 */
    };
    static const uint8_t letters[26][7] = {
        {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* A */
        {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* B */
        {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* C */
        {0x1C,0x12,0x11,0x11,0x11,0x12,0x1C}, /* D */
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* E */
        {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* F */
        {0x0E,0x11,0x10,0x17,0x11,0x11,0x0F}, /* G */
        {0x11,0x11,0x11,0x1F,0x11,0x11,0x11}, /* H */
        {0x0E,0x04,0x04,0x04,0x04,0x04,0x0E}, /* I */
        {0x07,0x02,0x02,0x02,0x02,0x12,0x0C}, /* J */
        {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, /* K */
        {0x10,0x10,0x10,0x10,0x10,0x10,0x1F}, /* L */
        {0x11,0x1B,0x15,0x15,0x11,0x11,0x11}, /* M */
        {0x11,0x19,0x15,0x13,0x11,0x11,0x11}, /* N */
        {0x0E,0x11,0x11,0x11,0x11,0x11,0x0E}, /* O */
        {0x1E,0x11,0x11,0x1E,0x10,0x10,0x10}, /* P */
        {0x0E,0x11,0x11,0x11,0x15,0x12,0x0D}, /* Q */
        {0x1E,0x11,0x11,0x1E,0x14,0x12,0x11}, /* R */
        {0x0F,0x10,0x10,0x0E,0x01,0x01,0x1E}, /* S */
        {0x1F,0x04,0x04,0x04,0x04,0x04,0x04}, /* T */
        {0x11,0x11,0x11,0x11,0x11,0x11,0x0E}, /* U */
        {0x11,0x11,0x11,0x11,0x11,0x0A,0x04}, /* V */
        {0x11,0x11,0x11,0x15,0x15,0x1B,0x11}, /* W */
        {0x11,0x11,0x0A,0x04,0x0A,0x11,0x11}, /* X */
        {0x11,0x11,0x0A,0x04,0x04,0x04,0x04}, /* Y */
        {0x1F,0x01,0x02,0x04,0x08,0x10,0x1F}, /* Z */
    };
    if (ch >= '0' && ch <= '9') return digits[ch - '0'][row];
    if (ch >= 'A' && ch <= 'Z') return letters[ch - 'A'][row];
    if (ch >= 'a' && ch <= 'z') return letters[ch - 'a'][row];
    if (ch == '!') { static const uint8_t g[7] = {0x04,0x04,0x04,0x04,0x04,0x00,0x04}; return g[row]; }
    if (ch == ':') { static const uint8_t g[7] = {0x00,0x04,0x04,0x00,0x04,0x04,0x00}; return g[row]; }
    if (ch == '/') { static const uint8_t g[7] = {0x01,0x02,0x02,0x04,0x08,0x08,0x10}; return g[row]; }
    if (ch == '-') { static const uint8_t g[7] = {0x00,0x00,0x00,0x1F,0x00,0x00,0x00}; return g[row]; }
    return 0;
}

static void draw_char(int32_t x, int32_t y, char ch, uint8_t col) {
    for (int r = 0; r < 7; ++r) {
        uint8_t bits = glyph_row(ch, r);
        for (int c = 0; c < 5; ++c) {
            if (bits & (1u << (4 - c)))
                put_px(x + c, y + r, col);
        }
    }
}

static void draw_text(int32_t x, int32_t y, const char *s, uint8_t col) {
    while (*s) {
        draw_char(x, y, *s++, col);
        x += 6;
    }
}

static void draw_number(int32_t x, int32_t y, uint32_t value, int min_digits, uint8_t col) {
    char buf[12];
    int n = 0;
    do {
        buf[n++] = (char)('0' + (value % 10u));
        value /= 10u;
    } while (value > 0 || n < min_digits);
    for (int i = n - 1; i >= 0; --i) {
        draw_char(x, y, buf[i], col);
        x += 6;
    }
}

/* ---------------- Pixel-Art Sprites ---------------- */

/* 11x11 Pac-Man circle mask + directional chomp wedge */
static void draw_pacman_sprite(int32_t cx, int32_t cy, uint8_t dir, uint8_t mouth_phase) {
    /* mouth_phase: 0=closed, 1=half, 2=wide */
    for (int32_t dy = -5; dy <= 5; ++dy) {
        for (int32_t dx = -5; dx <= 5; ++dx) {
            int32_t r2 = dx * dx + dy * dy;
            if (r2 > 27) continue;
            /* Rotate coordinates so facing direction maps to +rx */
            int32_t rx = dx, ry = dy;
            if (dir == DIR_LEFT)  { rx = -dx; ry = dy; }
            else if (dir == DIR_UP)   { rx = -dy; ry = dx; }
            else if (dir == DIR_DOWN) { rx = dy;  ry = -dx; }

            int32_t abs_ry = ry < 0 ? -ry : ry;
            bool in_mouth = false;
            if (mouth_phase == 1 && rx >= 0 && abs_ry * 3 <= rx) in_mouth = true;
            else if (mouth_phase == 2 && rx >= 0 && abs_ry <= rx) in_mouth = true;
            if (in_mouth) continue;

            uint8_t col = (dy < -1 && dx < 1) ? COL_PACMAN_HI : COL_PACMAN;
            put_px(cx + dx, cy + dy, col);
        }
    }
}

/* Authentic 360-degree Pac-Man death animation */
static void draw_pacman_death(int32_t cx, int32_t cy, uint8_t step) {
    /* step 0..10: mouth opens wider upward until starburst at step 11..13 */
    if (step >= 11) {
        int32_t d = (int32_t)(step - 10) * 2;
        put_px(cx - d, cy, COL_PACMAN);
        put_px(cx + d, cy, COL_PACMAN);
        put_px(cx, cy - d, COL_PACMAN);
        put_px(cx, cy + d, COL_PACMAN);
        put_px(cx - d + 1, cy - d + 1, COL_PACMAN_HI);
        put_px(cx + d - 1, cy - d + 1, COL_PACMAN_HI);
        put_px(cx - d + 1, cy + d - 1, COL_PACMAN_HI);
        put_px(cx + d - 1, cy + d - 1, COL_PACMAN_HI);
        return;
    }
    int32_t cut_y = -5 + (int32_t)step;
    for (int32_t dy = -5; dy <= 5; ++dy) {
        for (int32_t dx = -5; dx <= 5; ++dx) {
            if (dx * dx + dy * dy > 27) continue;
            if (dy < cut_y) continue;
            if (step > 2 && dy < cut_y + 3 && (dx < 0 ? -dx : dx) <= (int32_t)(step - 1)) continue;
            put_px(cx + dx, cy + dy, COL_PACMAN);
        }
    }
}

/* 11x11 Classic Arcade Ghost with animated wavy skirt & directional eyes */
static void draw_ghost_sprite(int32_t cx, int32_t cy, const struct Ghost *g) {
    static const uint16_t body_rows[2][11] = {
        { /* Skirt frame 0 */
            0b00011111000,
            0b00111111100,
            0b01111111110,
            0b01111111110,
            0b11111111111,
            0b11111111111,
            0b11111111111,
            0b11111111111,
            0b11111111111,
            0b11011111011,
            0b10001110001,
        },
        { /* Skirt frame 1 */
            0b00011111000,
            0b00111111100,
            0b01111111110,
            0b01111111110,
            0b11111111111,
            0b11111111111,
            0b11111111111,
            0b11111111111,
            0b11111111111,
            0b11101110111,
            0b01000100010,
        },
    };

    bool eyes_only = (g->mode == GM_EATEN || g->mode == GM_ENTERING);
    bool fright = (g->mode == GM_FRIGHTENED);
    bool flash_white = fright && (fright_timer < 120u) && (((frame_count >> 3) & 1u) != 0);
    uint8_t skirt_frame = (uint8_t)((frame_count >> 2) & 1u);

    if (!eyes_only) {
        uint8_t body_col = g->color;
        if (fright) body_col = flash_white ? COL_WHITE : COL_FRIGHT_BLUE;
        for (int r = 0; r < 11; ++r) {
            uint16_t bits = body_rows[skirt_frame][r];
            for (int c = 0; c < 11; ++c) {
                if (bits & (1u << (10 - c)))
                    put_px(cx - 5 + c, cy - 5 + r, body_col);
            }
        }
    }

    if (fright) {
        /* Frightened face: 2 small eyes + wavy squiggly mouth */
        uint8_t face = flash_white ? COL_FRIGHT_RED : COL_FRIGHT_FACE;
        put_px(cx - 2, cy - 2, face); put_px(cx - 2, cy - 1, face);
        put_px(cx + 2, cy - 2, face); put_px(cx + 2, cy - 1, face);
        for (int dx = -4; dx <= 4; ++dx)
            put_px(cx + dx, cy + 2 + ((dx & 1) ? 0 : 1), face);
        return;
    }

    /* Directional sclera + blue pupils */
    int32_t ox = DIR_DX[g->dir];
    int32_t oy = DIR_DY[g->dir];
    for (int eye = 0; eye < 2; ++eye) {
        int32_t ex = cx + (eye == 0 ? -2 : 2);
        int32_t ey = cy - 1;
        /* White sclera (3x3 rounded) */
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx)
                put_px(ex + dx, ey + dy, COL_WHITE);
        }
        /* Blue pupil offset toward travel direction */
        put_px(ex + ox, ey + oy, COL_PUPIL);
        put_px(ex + ox, ey + oy + (oy == 0 ? 1 : 0), COL_PUPIL);
    }
}

/* 9x9 Bonus Fruit Sprites (Cherry, Strawberry, Orange, Apple, Melon) */
static void draw_fruit_sprite(int32_t cx, int32_t cy, uint8_t kind) {
    kind %= 5;
    if (kind == 0) {
        /* Cherry: two red berries + green stem */
        fill_rect(cx - 3, cy, 3, 3, COL_CHERRY_RED);
        fill_rect(cx + 1, cy + 1, 3, 3, COL_CHERRY_RED);
        put_px(cx - 2, cy + 1, COL_WHITE);
        put_px(cx + 2, cy + 2, COL_WHITE);
        put_px(cx - 1, cy - 1, COL_STEM_BROWN);
        put_px(cx,     cy - 2, COL_STEM_BROWN);
        put_px(cx + 1, cy - 3, COL_LEAF_GREEN);
        put_px(cx + 2, cy - 3, COL_LEAF_GREEN);
        put_px(cx + 1, cy - 1, COL_STEM_BROWN);
        put_px(cx + 2, cy,     COL_STEM_BROWN);
    } else if (kind == 1) {
        /* Strawberry */
        fill_rect(cx - 2, cy - 1, 5, 4, COL_CHERRY_RED);
        fill_rect(cx - 1, cy + 3, 3, 1, COL_CHERRY_RED);
        fill_rect(cx - 2, cy - 2, 5, 1, COL_LEAF_GREEN);
        put_px(cx, cy - 3, COL_LEAF_GREEN);
        put_px(cx - 1, cy, COL_WHITE);
        put_px(cx + 1, cy + 1, COL_WHITE);
        put_px(cx, cy + 2, COL_WHITE);
    } else if (kind == 2) {
        /* Orange */
        fill_rect(cx - 2, cy - 2, 5, 5, COL_ORANGE_FRUIT);
        fill_rect(cx - 3, cy - 1, 7, 3, COL_ORANGE_FRUIT);
        put_px(cx - 1, cy - 1, COL_PACMAN_HI);
        put_px(cx, cy - 3, COL_LEAF_GREEN);
        put_px(cx + 1, cy - 3, COL_LEAF_GREEN);
    } else if (kind == 3) {
        /* Apple */
        fill_rect(cx - 3, cy - 1, 7, 4, COL_CHERRY_RED);
        fill_rect(cx - 2, cy - 2, 5, 6, COL_CHERRY_RED);
        put_px(cx, cy - 2, COL_BLACK);
        put_px(cx, cy - 3, COL_STEM_BROWN);
        put_px(cx + 1, cy - 3, COL_LEAF_GREEN);
        put_px(cx - 1, cy - 1, COL_WHITE);
    } else {
        /* Melon */
        fill_rect(cx - 3, cy - 2, 7, 5, COL_LEAF_GREEN);
        fill_rect(cx - 2, cy - 3, 5, 7, COL_LEAF_GREEN);
        for (int dy = -2; dy <= 2; ++dy) {
            put_px(cx - 1, cy + dy, COL_MELON_DARK);
            put_px(cx + 1, cy + dy, COL_MELON_DARK);
        }
        put_px(cx, cy - 4, COL_STEM_BROWN);
    }
}

/* Mini 7x7 Pac-Man life icon for bottom HUD */
static void draw_life_icon(int32_t cx, int32_t cy) {
    for (int dy = -3; dy <= 3; ++dy) {
        for (int dx = -3; dx <= 3; ++dx) {
            if (dx * dx + dy * dy > 10) continue;
            int ady = dy < 0 ? -dy : dy;
            if (dx < 0 && ady <= -dx) continue; /* Facing left like arcade HUD */
            put_px(cx + dx, cy + dy, COL_PACMAN);
        }
    }
}

/* ---------------- Wall Auto-Tiling Renderer (Google Neon Double Walls) ---------------- */
static void wall_colors(char c, bool flash_white, uint8_t *border, uint8_t *fill) {
    if (flash_white) {
        *border = COL_WHITE;
        *fill   = COL_WALL_BLUE;
        return;
    }
    switch (c) {
        case '1':
        case '4': *border = COL_GOOGLE_G_BD; *fill = COL_GOOGLE_G_IN; break;
        case '2':
        case '6': *border = COL_GOOGLE_R_BD; *fill = COL_GOOGLE_R_IN; break;
        case '3': *border = COL_GOOGLE_Y_BD; *fill = COL_GOOGLE_Y_IN; break;
        case '5': *border = COL_GOOGLE_L_BD; *fill = COL_GOOGLE_L_IN; break;
        default:  *border = COL_WALL_BLUE;   *fill = COL_WALL_FILL_B; break;
    }
}

static bool same_wall(int32_t tx, int32_t ty) {
    if (tx < 0 || tx >= MAZE_W || ty < 0 || ty >= MAZE_H) return true;
    return is_wall_char(maze[ty][tx]);
}

/*
 * Renders the 39x21 Google Doodle Pac-Man maze onto the 320x200 framebuffer.
 * Auto-tiles neon double walls by checking orthogonal and diagonal neighbors
 * (rounding outer corners and filling inner junctions), draws the pink ghost
 * gate, and paints regular plus blinking power pellets.
 */
static void draw_maze(bool flash_white) {
    for (int32_t ty = 0; ty < MAZE_H; ++ty) {
        for (int32_t tx = 0; tx < MAZE_W; ++tx) {
            char c = maze[ty][tx];
            int32_t px = MAZE_OX + tx * TILE_SZ;
            int32_t py = MAZE_OY + ty * TILE_SZ;

            if (is_wall_char(c)) {
                uint8_t bd, fl;
                wall_colors(c, flash_white, &bd, &fl);
                bool u = same_wall(tx, ty - 1);
                bool d = same_wall(tx, ty + 1);
                bool l = same_wall(tx - 1, ty);
                bool r = same_wall(tx + 1, ty);

                /* Subtle Google-colored interior fill */
                fill_rect(px, py, TILE_SZ, TILE_SZ, fl);

                /* Draw crisp neon outer perimeter wherever touching corridor */
                if (!u) { fill_rect(px, py, TILE_SZ, 2, bd); }
                if (!d) { fill_rect(px, py + TILE_SZ - 2, TILE_SZ, 2, bd); }
                if (!l) { fill_rect(px, py, 2, TILE_SZ, bd); }
                if (!r) { fill_rect(px + TILE_SZ - 2, py, 2, TILE_SZ, bd); }

                /* Inner concave corners for smooth Pac-Man double-line junctions */
                if (u && l && !same_wall(tx - 1, ty - 1)) fill_rect(px, py, 2, 2, bd);
                if (u && r && !same_wall(tx + 1, ty - 1)) fill_rect(px + TILE_SZ - 2, py, 2, 2, bd);
                if (d && l && !same_wall(tx - 1, ty + 1)) fill_rect(px, py + TILE_SZ - 2, 2, 2, bd);
                if (d && r && !same_wall(tx + 1, ty + 1)) fill_rect(px + TILE_SZ - 2, py + TILE_SZ - 2, 2, 2, bd);

                /* Round outer convex corners by carving 1px corner notch */
                if (!u && !l) put_px(px, py, COL_BLACK);
                if (!u && !r) put_px(px + TILE_SZ - 1, py, COL_BLACK);
                if (!d && !l) put_px(px, py + TILE_SZ - 1, COL_BLACK);
                if (!d && !r) put_px(px + TILE_SZ - 1, py + TILE_SZ - 1, COL_BLACK);
            } else if (c == '-') {
                /* Iconic pink horizontal ghost house door */
                fill_rect(px, py + 3, TILE_SZ, 2, COL_GATE_PINK);
            } else if (c == '.') {
                /* Classic 2x2 peach pellet */
                fill_rect(px + 3, py + 3, 2, 2, COL_PELLET);
            } else if (c == 'o') {
                /* Blinking 6x6 circular power pellet */
                if (((frame_count >> 3) & 1u) == 0 || game_state == GS_READY) {
                    fill_rect(px + 2, py + 1, 4, 6, COL_PELLET);
                    fill_rect(px + 1, py + 2, 6, 4, COL_PELLET);
                    fill_rect(px + 3, py + 2, 2, 2, COL_WHITE);
                }
            }
        }
    }
}

/* ---------------- Game Logic: Setup, AI, Collisions ---------------- */
static void add_score(uint32_t pts) {
    score += pts;
    if (score > high_score) high_score = score;
    if (!extra_life_awarded && score >= 10000u) {
        extra_life_awarded = true;
        if (lives < 5) ++lives;
    }
}

static void reset_entities(void) {
    pac.x = PACMAN_START_TX * TILE_SZ;
    pac.y = PACMAN_START_TY * TILE_SZ;
    pac.dir = DIR_LEFT;
    pac.want_dir = DIR_LEFT;
    pac.speed_acc = 0;
    pac.anim_tick = 0;
    pac.moving = false;

    /* Blinky starts outside just above the pink door */
    ghosts[GHOST_BLINKY] = (struct Ghost){
        .id = GHOST_BLINKY,
        .x = HOUSE_EXIT_TX * TILE_SZ, .y = HOUSE_EXIT_TY * TILE_SZ,
        .dir = DIR_LEFT, .mode = GM_ACTIVE, .speed_acc = 0, .release_timer = 0,
        .home_x = 18 * TILE_SZ, .home_y = 6 * TILE_SZ,
        .scatter_tx = MAZE_W - 2, .scatter_ty = 0,
        .color = COL_BLINKY,
    };
    /* Pinky starts inside center pen, exits right away */
    ghosts[GHOST_PINKY] = (struct Ghost){
        .id = GHOST_PINKY,
        .x = 18 * TILE_SZ, .y = 6 * TILE_SZ,
        .dir = DIR_UP, .mode = GM_EXITING, .speed_acc = 0, .release_timer = 0,
        .home_x = 18 * TILE_SZ, .home_y = 6 * TILE_SZ,
        .scatter_tx = 1, .scatter_ty = 0,
        .color = COL_PINKY,
    };
    /* Inky starts left inside pen, releases shortly after start */
    ghosts[GHOST_INKY] = (struct Ghost){
        .id = GHOST_INKY,
        .x = 16 * TILE_SZ, .y = 6 * TILE_SZ,
        .dir = DIR_UP, .mode = GM_HOUSE, .speed_acc = 0,
        .release_timer = (level == 1) ? 150u : 75u,
        .home_x = 16 * TILE_SZ, .home_y = 6 * TILE_SZ,
        .scatter_tx = MAZE_W - 2, .scatter_ty = MAZE_H - 1,
        .color = COL_INKY,
    };
    /* Clyde starts right inside pen, releases last */
    ghosts[GHOST_CLYDE] = (struct Ghost){
        .id = GHOST_CLYDE,
        .x = 20 * TILE_SZ, .y = 6 * TILE_SZ,
        .dir = DIR_DOWN, .mode = GM_HOUSE, .speed_acc = 0,
        .release_timer = (level == 1) ? 350u : 180u,
        .home_x = 20 * TILE_SZ, .home_y = 6 * TILE_SZ,
        .scatter_tx = 1, .scatter_ty = MAZE_H - 1,
        .color = COL_CLYDE,
    };

    fright_timer = 0;
    ghost_eat_combo = 0;
    wave_index = 0;
    wave_timer = WAVE_FRAMES[0];
    global_scatter = true;
    popup.timer = 0;
}

static void load_level(uint8_t new_level) {
    level = new_level;
    dots_total = 0;
    dots_eaten = 0;
    fruit_active = false;
    fruit_timer = 0;
    fruit_spawned_count = 0;

    for (int y = 0; y < MAZE_H; ++y) {
        for (int x = 0; x < MAZE_W; ++x) {
            char c = MAZE_TEMPLATE[y][x];
            maze[y][x] = c;
            if (c == '.' || c == 'o') ++dots_total;
        }
    }
    reset_entities();
    game_state = GS_READY;
    state_timer = 90; /* ~1.8s READY! banner */
}

static void start_new_game(void) {
    score = 0;
    lives = 3;
    extra_life_awarded = false;
    load_level(1);
}

static void trigger_frightened(void) {
    /* Level-scaled frightened duration (50 Hz frames) */
    uint16_t dur = 350u;
    if (level == 2) dur = 280u;
    else if (level == 3) dur = 220u;
    else if (level == 4) dur = 160u;
    else if (level >= 5) dur = 110u;

    fright_timer = dur;
    ghost_eat_combo = 0;
    for (int i = 0; i < 4; ++i) {
        if (ghosts[i].mode == GM_ACTIVE || ghosts[i].mode == GM_FRIGHTENED) {
            ghosts[i].mode = GM_FRIGHTENED;
            if (ghosts[i].dir < 4)
                ghosts[i].dir = DIR_OPP[ghosts[i].dir];
        }
    }
}

/*
 * Advances Pac-Man using a fixed-point speed accumulator (1/256 px per frame).
 * Allows instant mid-tile 180-degree reversals, turns onto `want_dir` at tile
 * boundaries, wraps through the row-10 warp tunnel, and handles pellet eating,
 * power-pellet frightened triggers, bonus fruit spawns, and level completion.
 */
static void update_pacman(void) {
    /* Speed in 1/256 px per frame: level 1 = 230 (~0.90 px/frame), scales up to 270 */
    uint16_t speed = (uint16_t)(230u + (level > 5 ? 40u : (uint16_t)(level - 1u) * 10u));
    pac.speed_acc += speed;
    pac.moving = false;

    while (pac.speed_acc >= 256u) {
        pac.speed_acc -= 256u;

        /* Instant 180-degree reversal allowed mid-tile just like real Google Pac-Man */
        if (pac.want_dir != DIR_NONE && pac.want_dir == DIR_OPP[pac.dir]) {
            pac.dir = pac.want_dir;
        }

        if ((pac.x % TILE_SZ) == 0 && (pac.y % TILE_SZ) == 0) {
            int32_t tx = pac.x / TILE_SZ;
            int32_t ty = pac.y / TILE_SZ;

            if (pac.want_dir != DIR_NONE &&
                is_tile_passable_pacman(tx + DIR_DX[pac.want_dir], ty + DIR_DY[pac.want_dir])) {
                pac.dir = pac.want_dir;
            }
            if (!is_tile_passable_pacman(tx + DIR_DX[pac.dir], ty + DIR_DY[pac.dir])) {
                pac.speed_acc = 0;
                break;
            }
        }

        pac.x += DIR_DX[pac.dir];
        pac.y += DIR_DY[pac.dir];
        pac.moving = true;
        ++pac.anim_tick;

        /* Horizontal warp tunnel wrap-around */
        if (pac.x < 0) pac.x = (MAZE_W - 1) * TILE_SZ;
        else if (pac.x > (MAZE_W - 1) * TILE_SZ) pac.x = 0;

        /* Eat pellet / power pellet when passing tile center */
        int32_t tx = (pac.x + TILE_SZ / 2) / TILE_SZ;
        int32_t ty = (pac.y + TILE_SZ / 2) / TILE_SZ;
        if (tx >= 0 && tx < MAZE_W && ty >= 0 && ty < MAZE_H) {
            char cell = maze[ty][tx];
            if (cell == '.' || cell == 'o') {
                maze[ty][tx] = ' ';
                ++dots_eaten;
                if (cell == '.') {
                    add_score(10);
                } else {
                    add_score(50);
                    trigger_frightened();
                }

                /* Spawn bonus fruit twice per level */
                if ((fruit_spawned_count == 0 && dots_eaten >= 60u) ||
                    (fruit_spawned_count == 1 && dots_eaten >= 140u)) {
                    ++fruit_spawned_count;
                    fruit_active = true;
                    fruit_timer = 500; /* 10 seconds */
                }

                if (dots_eaten >= dots_total) {
                    game_state = GS_LEVEL_CLEAR;
                    state_timer = 110;
                    return;
                }
            }
        }

        /* Eat bonus fruit */
        if (fruit_active) {
            int32_t fdx = pac.x - FRUIT_TX * TILE_SZ;
            int32_t fdy = pac.y - FRUIT_TY * TILE_SZ;
            if (fdx < 0) fdx = -fdx;
            if (fdy < 0) fdy = -fdy;
            if (fdx <= 5 && fdy <= 5) {
                fruit_active = false;
                uint16_t pts = FRUIT_SCORES[(level - 1u) % 5u];
                add_score(pts);
                popup = (struct Popup){
                    .x = MAZE_OX + FRUIT_TX * TILE_SZ - 4,
                    .y = MAZE_OY + FRUIT_TY * TILE_SZ,
                    .value = pts,
                    .timer = 45,
                };
            }
        }
    }
}

/*
 * Computes each ghost's authentic Namco/Google target tile: eyes-only ghosts
 * head straight to the house door, scatter waves send ghosts to their home
 * corners (unless Blinky enters Cruise Elroy mode), and chase mode uses Blinky's
 * direct pursuit, Pinky's 4-tile ambush, Inky's flank vector, and Clyde's shy retreat.
 */
static void choose_ghost_target(const struct Ghost *g, int32_t *out_tx, int32_t *out_ty) {
    if (g->mode == GM_EATEN) {
        *out_tx = HOUSE_EXIT_TX;
        *out_ty = HOUSE_EXIT_TY;
        return;
    }

    bool elroy = (g->id == GHOST_BLINKY && (int32_t)dots_total - (int32_t)dots_eaten <= 25);
    if (global_scatter && !elroy) {
        *out_tx = g->scatter_tx;
        *out_ty = g->scatter_ty;
        return;
    }

    int32_t ptx = (pac.x + TILE_SZ / 2) / TILE_SZ;
    int32_t pty = (pac.y + TILE_SZ / 2) / TILE_SZ;

    if (g->id == GHOST_BLINKY) {
        /* Direct chaser */
        *out_tx = ptx;
        *out_ty = pty;
    } else if (g->id == GHOST_PINKY) {
        /* Ambusher: 4 tiles ahead of Pac-Man */
        *out_tx = ptx + 4 * DIR_DX[pac.dir];
        *out_ty = pty + 4 * DIR_DY[pac.dir];
        if (pac.dir == DIR_UP) *out_tx -= 4; /* Authentic original Pac-Man upward offset */
    } else if (g->id == GHOST_INKY) {
        /* Flanker: vector from Blinky to 2 tiles ahead of Pac-Man, doubled */
        int32_t piv_x = ptx + 2 * DIR_DX[pac.dir];
        int32_t piv_y = pty + 2 * DIR_DY[pac.dir];
        int32_t btx = (ghosts[GHOST_BLINKY].x + TILE_SZ / 2) / TILE_SZ;
        int32_t bty = (ghosts[GHOST_BLINKY].y + TILE_SZ / 2) / TILE_SZ;
        *out_tx = piv_x + (piv_x - btx);
        *out_ty = piv_y + (piv_y - bty);
    } else {
        /* Clyde: chase when far (>8 tiles), retreat to scatter corner when close */
        int32_t gtx = (g->x + TILE_SZ / 2) / TILE_SZ;
        int32_t gty = (g->y + TILE_SZ / 2) / TILE_SZ;
        int32_t dx = ptx - gtx;
        int32_t dy = pty - gty;
        if (dx * dx + dy * dy > 64) {
            *out_tx = ptx;
            *out_ty = pty;
        } else {
            *out_tx = g->scatter_tx;
            *out_ty = g->scatter_ty;
        }
    }
}

/*
 * Picks the next direction for ghost `g` at tile intersection `(tx, ty)` without
 * reversing 180 degrees. Frightened ghosts choose randomly among legal exits;
 * active and eaten ghosts minimize squared Euclidean distance to their target
 * tile using classic UP > LEFT > DOWN > RIGHT tie-breaking priority.
 */
static uint8_t pick_ghost_dir(const struct Ghost *g, int32_t tx, int32_t ty) {
    uint8_t opp = (g->dir < 4) ? DIR_OPP[g->dir] : DIR_NONE;

    if (g->mode == GM_FRIGHTENED) {
        /* Pseudo-random valid direction (never reverse unless forced) */
        uint8_t valid[4];
        int count = 0;
        for (uint8_t d = 0; d < 4; ++d) {
            if (d == opp) continue;
            if (is_tile_passable_ghost(tx + DIR_DX[d], ty + DIR_DY[d], GM_ACTIVE))
                valid[count++] = d;
        }
        if (count > 0) return valid[rng_next() % (uint32_t)count];
        return opp < 4 ? opp : DIR_LEFT;
    }

    int32_t target_tx = 0, target_ty = 0;
    choose_ghost_target(g, &target_tx, &target_ty);

    uint8_t best_dir = DIR_NONE;
    int32_t best_dist = 0x7FFFFFFF;
    /* Tie-break order matches authentic Namco/Google Pac-Man: UP, LEFT, DOWN, RIGHT */
    for (uint8_t d = 0; d < 4; ++d) {
        if (d == opp) continue;
        int32_t nx = tx + DIR_DX[d];
        int32_t ny = ty + DIR_DY[d];
        if (!is_tile_passable_ghost(nx, ny, GM_ACTIVE)) continue;
        int32_t dx = nx - target_tx;
        int32_t dy = ny - target_ty;
        int32_t dist = dx * dx + dy * dy;
        if (dist < best_dist) {
            best_dist = dist;
            best_dir = d;
        }
    }
    if (best_dir == DIR_NONE) best_dir = (opp < 4) ? opp : DIR_LEFT;
    return best_dir;
}

/*
 * Steps one ghost's finite-state machine (`HOUSE`, `EXITING`, `ENTERING`,
 * `ACTIVE`, `FRIGHTENED`, `EATEN`). Handles pen bobbing, exit/re-entry homing,
 * mode- and level-dependent fixed-point speeds (including Cruise Elroy and warp
 * tunnel slowdown), intersection steering, and horizontal wrap-around.
 */
static void update_ghost(struct Ghost *g) {
    if (g->mode == GM_HOUSE) {
        /* Bob gently up/down inside Ghost House until release timer hits 0 */
        if (g->release_timer > 0) {
            --g->release_timer;
            if ((frame_count & 3u) == 0) {
                if (g->dir == DIR_UP) {
                    g->y -= 1;
                    if (g->y <= 5 * TILE_SZ + 2) g->dir = DIR_DOWN;
                } else {
                    g->y += 1;
                    if (g->y >= 7 * TILE_SZ - 2) g->dir = DIR_UP;
                }
            }
            return;
        }
        g->mode = GM_EXITING;
    }

    if (g->mode == GM_EXITING) {
        int32_t cx = HOUSE_EXIT_TX * TILE_SZ;
        int32_t cy = HOUSE_EXIT_TY * TILE_SZ;
        if (g->x < cx) { ++g->x; g->dir = DIR_RIGHT; }
        else if (g->x > cx) { --g->x; g->dir = DIR_LEFT; }
        else if (g->y > cy) { --g->y; g->dir = DIR_UP; }
        else {
            g->mode = (fright_timer > 0) ? GM_FRIGHTENED : GM_ACTIVE;
            g->dir = DIR_LEFT;
        }
        return;
    }

    if (g->mode == GM_ENTERING) {
        int32_t hx = HOUSE_HOME_TX * TILE_SZ;
        int32_t hy = HOUSE_HOME_TY * TILE_SZ;
        if (g->y < hy) { g->y += 2; if (g->y > hy) g->y = hy; g->dir = DIR_DOWN; }
        else if (g->x < hx) { ++g->x; g->dir = DIR_RIGHT; }
        else if (g->x > hx) { --g->x; g->dir = DIR_LEFT; }
        else {
            g->mode = GM_EXITING;
            g->dir = DIR_UP;
        }
        return;
    }

    /* Speed selection (1/256 px per frame) */
    uint16_t speed = (uint16_t)(210u + (level > 5 ? 45u : (uint16_t)(level - 1u) * 11u));
    if (g->id == GHOST_BLINKY && (int32_t)dots_total - (int32_t)dots_eaten <= 25)
        speed += 18u; /* Cruise Elroy speedup */
    if (g->mode == GM_FRIGHTENED)
        speed = 135u;
    else if (g->mode == GM_EATEN)
        speed = 460u;
    else if ((g->y / TILE_SZ) == 10 && (g->x < 3 * TILE_SZ || g->x > (MAZE_W - 4) * TILE_SZ))
        speed = 125u; /* Warp tunnel slowdown */

    g->speed_acc += speed;
    while (g->speed_acc >= 256u) {
        g->speed_acc -= 256u;

        if ((g->x % TILE_SZ) == 0 && (g->y % TILE_SZ) == 0) {
            int32_t tx = g->x / TILE_SZ;
            int32_t ty = g->y / TILE_SZ;

            if (g->mode == GM_EATEN && tx == HOUSE_EXIT_TX && ty == HOUSE_EXIT_TY) {
                g->mode = GM_ENTERING;
                g->speed_acc = 0;
                return;
            }
            g->dir = pick_ghost_dir(g, tx, ty);
        }

        g->x += DIR_DX[g->dir];
        g->y += DIR_DY[g->dir];

        if (g->x < 0) g->x = (MAZE_W - 1) * TILE_SZ;
        else if (g->x > (MAZE_W - 1) * TILE_SZ) g->x = 0;
    }
}

static void check_collisions(void) {
    for (int i = 0; i < 4; ++i) {
        struct Ghost *g = &ghosts[i];
        if (g->mode != GM_ACTIVE && g->mode != GM_FRIGHTENED) continue;

        int32_t dx = pac.x - g->x;
        int32_t dy = pac.y - g->y;
        if (dx < 0) dx = -dx;
        if (dy < 0) dy = -dy;
        if (dx <= 5 && dy <= 5) {
            if (g->mode == GM_FRIGHTENED) {
                /* Eat ghost with cascading 200 -> 400 -> 800 -> 1600 bonus! */
                static const uint16_t COMBO[4] = { 200, 400, 800, 1600 };
                uint16_t pts = COMBO[ghost_eat_combo < 4 ? ghost_eat_combo : 3];
                if (ghost_eat_combo < 4) ++ghost_eat_combo;
                add_score(pts);
                g->mode = GM_EATEN;
                g->speed_acc = 0;
                popup = (struct Popup){
                    .x = MAZE_OX + g->x - 6,
                    .y = MAZE_OY + g->y,
                    .value = pts,
                    .timer = 40,
                };
                game_state = GS_EAT_PAUSE;
                state_timer = 18;
                return;
            } else {
                /* Pac-Man caught! */
                game_state = GS_DYING;
                state_timer = 70;
                return;
            }
        }
    }
}

static void update_game(void) {
    if (popup.timer > 0) --popup.timer;

    if (game_state == GS_PAUSED || game_state == GS_GAME_OVER)
        return;

    if (game_state == GS_READY) {
        if (state_timer > 0) --state_timer;
        else game_state = GS_PLAYING;
        return;
    }

    if (game_state == GS_EAT_PAUSE) {
        if (state_timer > 0) --state_timer;
        else game_state = GS_PLAYING;
        return;
    }

    if (game_state == GS_DYING) {
        if (state_timer > 0) {
            --state_timer;
        } else {
            if (lives > 1) {
                --lives;
                reset_entities();
                game_state = GS_READY;
                state_timer = 80;
            } else {
                lives = 0;
                game_state = GS_GAME_OVER;
            }
        }
        return;
    }

    if (game_state == GS_LEVEL_CLEAR) {
        if (state_timer > 0) --state_timer;
        else load_level((uint8_t)(level + 1u));
        return;
    }

    /* GS_PLAYING */
    if (fruit_active) {
        if (fruit_timer > 0) --fruit_timer;
        else fruit_active = false;
    }

    if (fright_timer > 0) {
        --fright_timer;
        if (fright_timer == 0) {
            for (int i = 0; i < 4; ++i) {
                if (ghosts[i].mode == GM_FRIGHTENED)
                    ghosts[i].mode = GM_ACTIVE;
            }
        }
    } else {
        /* Authentic Scatter / Chase wave scheduler */
        if (wave_timer > 0) {
            --wave_timer;
        } else if (wave_index < 7) {
            ++wave_index;
            global_scatter = ((wave_index & 1u) == 0);
            wave_timer = WAVE_FRAMES[wave_index];
            for (int i = 0; i < 4; ++i) {
                if (ghosts[i].mode == GM_ACTIVE && ghosts[i].dir < 4)
                    ghosts[i].dir = DIR_OPP[ghosts[i].dir];
            }
        }
    }

    update_pacman();
    if (game_state != GS_PLAYING) return;
    check_collisions();
    if (game_state != GS_PLAYING) return;

    for (int i = 0; i < 4; ++i)
        update_ghost(&ghosts[i]);
    check_collisions();
}

/* ---------------- Full-Frame 320x200 Renderer ---------------- */
static void render_frame(void) {
    memset(fb, COL_BLACK, sizeof(fb));

    /* --- Top Arcade HUD (y = 2..13) --- */
    draw_text(6, 2, "1UP", COL_GOOGLE_R_BD);
    draw_number(30, 2, score, 6, COL_WHITE);

    draw_text(104, 2, "HIGH", COL_HUD_GRAY);
    draw_number(134, 2, high_score, 6, COL_WHITE);

    /* Colorful GOOGLE mini-logo badge */
    draw_char(206, 2, 'G', COL_GOOGLE_G_BD);
    draw_char(212, 2, 'O', COL_GOOGLE_R_BD);
    draw_char(218, 2, 'O', COL_GOOGLE_Y_BD);
    draw_char(224, 2, 'G', COL_GOOGLE_G_BD);
    draw_char(230, 2, 'L', COL_GOOGLE_L_BD);
    draw_char(236, 2, 'E', COL_GOOGLE_R_BD);

    draw_text(274, 2, "LV", COL_HUD_GRAY);
    draw_number(292, 2, level, 2, COL_READY_YEL);

    fill_rect(4, 12, 312, 1, COL_HUD_DIM);

    /* --- GOOGLE Maze --- */
    bool clear_flash = (game_state == GS_LEVEL_CLEAR) && (((state_timer >> 3) & 1u) != 0);
    draw_maze(clear_flash);

    /* --- Bonus Fruit in Maze --- */
    if (fruit_active && game_state != GS_LEVEL_CLEAR) {
        draw_fruit_sprite(MAZE_OX + FRUIT_TX * TILE_SZ + 4,
                          MAZE_OY + FRUIT_TY * TILE_SZ + 4,
                          (uint8_t)(level - 1u));
    }

    /* --- Entities --- */
    if (game_state != GS_LEVEL_CLEAR) {
        if (game_state == GS_DYING) {
            uint8_t step = (uint8_t)((70u - state_timer) / 5u);
            draw_pacman_death(MAZE_OX + pac.x + 4, MAZE_OY + pac.y + 4, step);
        } else {
            /* Smooth 4-stage mouth chomp cycle */
            static const uint8_t MOUTH_SEQ[4] = { 0, 1, 2, 1 };
            uint8_t mouth = (game_state == GS_READY) ? 0u :
                            (pac.moving ? MOUTH_SEQ[(pac.anim_tick >> 2) & 3u] : 1u);
            if (game_state != GS_EAT_PAUSE) {
                draw_pacman_sprite(MAZE_OX + pac.x + 4, MAZE_OY + pac.y + 4, pac.dir, mouth);
            }
            for (int i = 0; i < 4; ++i) {
                draw_ghost_sprite(MAZE_OX + ghosts[i].x + 4,
                                  MAZE_OY + ghosts[i].y + 4,
                                  &ghosts[i]);
            }
        }
    }

    /* --- Floating Score Popup (200 / 400 / 800 / 1600 / Fruit) --- */
    if (popup.timer > 0) {
        draw_number(popup.x, popup.y, popup.value, 3, COL_POPUP_CYAN);
    }

    /* --- Center Status Banners --- */
    if (game_state == GS_READY) {
        fill_rect(134, 86, 52, 11, COL_BLACK);
        draw_text(142, 88, "READY!", COL_READY_YEL);
    } else if (game_state == GS_PAUSED) {
        fill_rect(126, 84, 68, 15, COL_BLACK);
        fill_rect(126, 84, 68, 1, COL_READY_YEL);
        fill_rect(126, 98, 68, 1, COL_READY_YEL);
        draw_text(142, 88, "PAUSED", COL_READY_YEL);
    } else if (game_state == GS_GAME_OVER) {
        fill_rect(94, 78, 132, 30, COL_BLACK);
        fill_rect(94, 78, 132, 1, COL_GAMEOVER_RED);
        fill_rect(94, 107, 132, 1, COL_GAMEOVER_RED);
        draw_text(133, 83, "GAME OVER", COL_GAMEOVER_RED);
        draw_text(101, 95, "R:RETRY   Q:QUIT", COL_WHITE);
    }

    /* --- Bottom Status Bar (y = 186..199) --- */
    fill_rect(4, 186, 312, 1, COL_HUD_DIM);

    /* Lives icons (left) */
    for (uint8_t i = 0; i < lives && i < 5; ++i)
        draw_life_icon(14 + (int32_t)i * 12, 193);

    /* Controls hint (center) */
    draw_text(82, 190, "ARROWS/WASD  P:PAUSE  Q:EXIT", COL_HUD_GRAY);

    /* Level fruit icons (right) */
    uint8_t shown = level < 5 ? level : 5;
    for (uint8_t i = 0; i < shown; ++i)
        draw_fruit_sprite(306 - (int32_t)i * 12, 193, i);
}

/* ---------------- Input Handling ---------------- */
static bool process_input(void) {
    struct UserKeyEvent ev;
    while (user_syscall(SYS_READ_KEY, (uintptr_t)&ev, 0, 0) == 1) {
        char c = (char)ev.character;
        if (ev.key == USER_KEY_ESCAPE || c == 'q' || c == 'Q')
            return false;

        if (c == 'p' || c == 'P') {
            if (game_state == GS_PLAYING) game_state = GS_PAUSED;
            else if (game_state == GS_PAUSED) game_state = GS_PLAYING;
            continue;
        }

        if (game_state == GS_GAME_OVER &&
            (c == 'r' || c == 'R' || ev.key == USER_KEY_ENTER || ev.key == USER_KEY_SPACE)) {
            start_new_game();
            continue;
        }

        if (ev.key == USER_KEY_UP    || c == 'w' || c == 'W') pac.want_dir = DIR_UP;
        else if (ev.key == USER_KEY_LEFT  || c == 'a' || c == 'A') pac.want_dir = DIR_LEFT;
        else if (ev.key == USER_KEY_DOWN  || c == 's' || c == 'S') pac.want_dir = DIR_DOWN;
        else if (ev.key == USER_KEY_RIGHT || c == 'd' || c == 'D') pac.want_dir = DIR_RIGHT;
    }
    return true;
}

int main(void) {
    init_palette();
    if (user_syscall(SYS_GFX_ENTER, (uintptr_t)palette, 0, 0) != 0)
        return 1;

    struct CMOSTime now;
    if (user_syscall(SYS_GET_TIME, (uintptr_t)&now, 0, 0) == 0)
        rng_state ^= ((uint32_t)now.second << 16) | ((uint32_t)now.minute << 8) | now.hour;

    start_new_game();
    uint32_t last_tick = (uint32_t)user_syscall(SYS_GET_TICKS, 0, 0, 0);

    for (;;) {
        if (!process_input())
            break;

        uint32_t now_tick = (uint32_t)user_syscall(SYS_GET_TICKS, 0, 0, 0);
        if ((uint32_t)(now_tick - last_tick) >= 2u) {
            last_tick = now_tick;
            ++frame_count;
            update_game();
            render_frame();
            (void)user_syscall(SYS_GFX_BLIT, (uintptr_t)fb, 0, 0);
        } else {
            (void)user_syscall(SYS_YIELD, 0, 0, 0);
        }
    }

    (void)user_syscall(SYS_GFX_EXIT, 0, 0, 0);
    return 0;
}
