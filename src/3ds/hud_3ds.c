// Graphical Nintendo 3DS Bottom Touchscreen UI for Mega Man X4:
// - WEAPONS tab: live HP, Lives, Sub Tanks (tappable), and 3x3 instant-equip Weapon Grid
// - OPTIONS tab: live toggles for True Widescreen / 1:1 / Stretch, Audio, FPS, and Exit
#include "ctr_hal.h"
#include "platform_3ds.h"

#include <stdio.h>
#include <string.h>

#define BOT_W 320
#define BOT_H 240

#define RGB565(r, g, b) ((uint16_t)((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3)))

// Theme colors (Mega Man X4 HUD palette)
#define COL_BG         RGB565(10, 18, 40)
#define COL_PANEL      RGB565(18, 34, 72)
#define COL_PANEL_DIM  RGB565(14, 22, 44)
#define COL_BORDER     RGB565(45, 130, 215)
#define COL_ACTIVE_BDR RGB565(0, 235, 255)
#define COL_GOLD       RGB565(255, 210, 48)
#define COL_WHITE      RGB565(245, 250, 255)
#define COL_GRAY       RGB565(120, 140, 175)
#define COL_DIM_TEXT   RGB565(75, 90, 120)
#define COL_RED        RGB565(235, 65, 65)
#define COL_GREEN      RGB565(50, 220, 110)
#define COL_CYAN       RGB565(0, 215, 255)
#define COL_HP_FILL    RGB565(255, 215, 50)
#define COL_HP_LOW     RGB565(245, 60, 60)

typedef enum {
    HUD_TAB_WEAPONS = 0,
    HUD_TAB_OPTIONS = 1,
} HudTab;

static HudTab g_tab = HUD_TAB_WEAPONS;
static Mmx4HudSnapshot g_last_snap;
static int g_last_fps_x10 = -1;
static Mmx43dsDisplayMode g_last_mode = MMX4_3DS_DISPLAY_TRUE_WIDESCREEN;
static bool g_last_muted = false;
static bool g_last_show_fps = true;
static HudTab g_last_tab = HUD_TAB_WEAPONS;
static bool g_force_redraw = true;
static char g_disc_label[64] = "";
static char g_status_label[64] = "";

// Compact 5x7 uppercase ASCII font (chars 32..90: space through 'Z')
static const uint8_t font5x7[][5] = {
    {0x00,0x00,0x00,0x00,0x00}, // ' ' 32
    {0x00,0x00,0x5F,0x00,0x00}, // '!' 33
    {0x00,0x07,0x00,0x07,0x00}, // '"' 34
    {0x14,0x7F,0x14,0x7F,0x14}, // '#' 35
    {0x24,0x2A,0x7F,0x2A,0x12}, // '$' 36
    {0x23,0x13,0x08,0x64,0x62}, // '%' 37
    {0x36,0x49,0x55,0x22,0x50}, // '&' 38
    {0x00,0x05,0x03,0x00,0x00}, // ''' 39
    {0x00,0x1C,0x22,0x41,0x00}, // '(' 40
    {0x00,0x41,0x22,0x1C,0x00}, // ')' 41
    {0x14,0x08,0x3E,0x08,0x14}, // '*' 42
    {0x08,0x08,0x3E,0x08,0x08}, // '+' 43
    {0x00,0x50,0x30,0x00,0x00}, // ',' 44
    {0x08,0x08,0x08,0x08,0x08}, // '-' 45
    {0x00,0x60,0x60,0x00,0x00}, // '.' 46
    {0x20,0x10,0x08,0x04,0x02}, // '/' 47
    {0x3E,0x51,0x49,0x45,0x3E}, // '0' 48
    {0x00,0x42,0x7F,0x40,0x00}, // '1' 49
    {0x42,0x61,0x51,0x49,0x46}, // '2' 50
    {0x21,0x41,0x45,0x4B,0x31}, // '3' 51
    {0x18,0x14,0x12,0x7F,0x10}, // '4' 52
    {0x27,0x45,0x45,0x45,0x39}, // '5' 53
    {0x3C,0x4A,0x49,0x49,0x30}, // '6' 54
    {0x01,0x71,0x09,0x05,0x03}, // '7' 55
    {0x36,0x49,0x49,0x49,0x36}, // '8' 56
    {0x06,0x49,0x49,0x29,0x1E}, // '9' 57
    {0x00,0x36,0x36,0x00,0x00}, // ':' 58
    {0x00,0x56,0x36,0x00,0x00}, // ';' 59
    {0x08,0x14,0x22,0x41,0x00}, // '<' 60
    {0x14,0x14,0x14,0x14,0x14}, // '=' 61
    {0x00,0x41,0x22,0x14,0x08}, // '>' 62
    {0x02,0x01,0x51,0x09,0x06}, // '?' 63
    {0x32,0x49,0x79,0x41,0x3E}, // '@' 64
    {0x7E,0x11,0x11,0x11,0x7E}, // 'A' 65
    {0x7F,0x49,0x49,0x49,0x36}, // 'B' 66
    {0x3E,0x41,0x41,0x41,0x22}, // 'C' 67
    {0x7F,0x41,0x41,0x22,0x1C}, // 'D' 68
    {0x7F,0x49,0x49,0x49,0x41}, // 'E' 69
    {0x7F,0x09,0x09,0x09,0x01}, // 'F' 70
    {0x3E,0x41,0x49,0x49,0x7A}, // 'G' 71
    {0x7F,0x08,0x08,0x08,0x7F}, // 'H' 72
    {0x00,0x41,0x7F,0x41,0x00}, // 'I' 73
    {0x20,0x40,0x41,0x3F,0x01}, // 'J' 74
    {0x7F,0x08,0x14,0x22,0x41}, // 'K' 75
    {0x7F,0x40,0x40,0x40,0x40}, // 'L' 76
    {0x7F,0x02,0x0C,0x02,0x7F}, // 'M' 77
    {0x7F,0x04,0x08,0x10,0x7F}, // 'N' 78
    {0x3E,0x41,0x41,0x41,0x3E}, // 'O' 79
    {0x7F,0x09,0x09,0x09,0x06}, // 'P' 80
    {0x3E,0x41,0x51,0x21,0x5E}, // 'Q' 81
    {0x7F,0x09,0x19,0x29,0x46}, // 'R' 82
    {0x46,0x49,0x49,0x49,0x31}, // 'S' 83
    {0x01,0x01,0x7F,0x01,0x01}, // 'T' 84
    {0x3F,0x40,0x40,0x40,0x3F}, // 'U' 85
    {0x1F,0x20,0x40,0x20,0x1F}, // 'V' 86
    {0x3F,0x40,0x38,0x40,0x3F}, // 'W' 87
    {0x63,0x14,0x08,0x14,0x63}, // 'X' 88
    {0x07,0x08,0x70,0x08,0x07}, // 'Y' 89
    {0x61,0x51,0x49,0x45,0x43}, // 'Z' 90
};

static inline void bot_put_pixel(uint16_t* fb, int x, int y, uint16_t c) {
    if ((unsigned)x < BOT_W && (unsigned)y < BOT_H) {
        fb[x * BOT_H + (BOT_H - 1 - y)] = c;
    }
}

static void bot_fill_rect(uint16_t* fb, int x, int y, int w, int h, uint16_t c) {
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w > BOT_W ? BOT_W : x + w;
    int y1 = y + h > BOT_H ? BOT_H : y + h;
    for (int cx = x0; cx < x1; cx++) {
        uint16_t* col = fb + cx * BOT_H + (BOT_H - 1 - y0);
        for (int cy = y0; cy < y1; cy++) {
            *col-- = c;
        }
    }
}

static void bot_draw_box(uint16_t* fb, int x, int y, int w, int h, uint16_t fill, uint16_t border) {
    bot_fill_rect(fb, x + 1, y + 1, w - 2, h - 2, fill);
    bot_fill_rect(fb, x + 1, y, w - 2, 1, border);
    bot_fill_rect(fb, x + 1, y + h - 1, w - 2, 1, border);
    bot_fill_rect(fb, x, y + 1, 1, h - 2, border);
    bot_fill_rect(fb, x + w - 1, y + 1, 1, h - 2, border);
}

static void bot_draw_text(uint16_t* fb, int x, int y, const char* s, uint16_t color) {
    while (*s) {
        char ch = *s++;
        if (ch >= 'a' && ch <= 'z') {
            ch = (char)(ch - 'a' + 'A');
        }
        if (ch >= 32 && ch <= 90) {
            const uint8_t* cols = font5x7[ch - 32];
            for (int c = 0; c < 5; c++) {
                uint8_t bits = cols[c];
                for (int r = 0; r < 7; r++) {
                    if (bits & (1u << r)) {
                        bot_put_pixel(fb, x + c, y + r, color);
                    }
                }
            }
        }
        x += 6;
    }
}

static void bot_draw_text_centered(uint16_t* fb, int x, int y, int w, const char* s, uint16_t color) {
    int tw = (int)strlen(s) * 6 - 1;
    bot_draw_text(fb, x + (w - tw) / 2, y, s, color);
}

static bool hit_rect(uint16_t tx, uint16_t ty, int x, int y, int w, int h) {
    return tx >= x && tx < x + w && ty >= y && ty < y + h;
}

static const char* const x_weapon_names[9] = {
    "X-BUSTER",
    "L. WEB",
    "F. TOWER",
    "S. BODY",
    "R. FIRE",
    "G. HUNTER",
    "A. LASER",
    "D. CYCLONE",
    "T. SLASHER",
};

static const char* const zero_tech_names[9] = {
    "Z-SABER",
    "RAIJINGEKI",
    "HYORETSU",
    "KUENBU",
    "RYUENJIN",
    "SHIPPUGA",
    "TENKUHA",
    "RAKUHOHA",
    "HUENKYAKU",
};

static const uint16_t weapon_accent[9] = {
    RGB565(40, 160, 255),  // X-Buster
    RGB565(60, 225, 130),  // Lightning Web
    RGB565(120, 225, 255), // Frost Tower
    RGB565(175, 110, 255), // Soul Body
    RGB565(255, 100, 50),  // Rising Fire
    RGB565(235, 175, 65),  // Ground Hunter
    RGB565(255, 85, 185),  // Aiming Laser
    RGB565(90, 235, 200),  // Double Cyclone
    RGB565(255, 220, 70),  // Twin Slasher
};

static void draw_weapons_tab(uint16_t* fb, const Mmx4HudSnapshot* s) {
    // Status strip (y=32..56): HP bar, Lives, Sub Tanks
    bot_draw_box(fb, 4, 32, 312, 24, COL_PANEL, COL_BORDER);
    bot_draw_text(fb, 10, 41, s->character ? "ZERO" : "X", s->character ? COL_RED : COL_CYAN);

    // HP Bar
    int hp_x = 42, hp_y = 39, hp_w = 88, hp_h = 10;
    bot_draw_box(fb, hp_x, hp_y, hp_w, hp_h, COL_BG, COL_GRAY);
    if (s->in_stage && s->max_hp > 0) {
        int fill = (s->hp * (hp_w - 4)) / s->max_hp;
        if (fill < 0) fill = 0;
        if (fill > hp_w - 4) fill = hp_w - 4;
        uint16_t hcol = (s->hp * 3 < s->max_hp) ? COL_HP_LOW : COL_HP_FILL;
        if (fill > 0) {
            bot_fill_rect(fb, hp_x + 2, hp_y + 2, fill, hp_h - 4, hcol);
        }
    }

    char lives_buf[16];
    snprintf(lives_buf, sizeof(lives_buf), "1UP:%d", s->lives);
    bot_draw_text(fb, 136, 41, lives_buf, COL_WHITE);

    // 3 Sub-Tank touch buttons on right of status bar (x=186, 228, 270)
    static const char* const tank_lbl[3] = {"E1", "E2", "WT"};
    for (int t = 0; t < 3; t++) {
        int bx = 186 + t * 42;
        bool has = s->has_tank[t] != 0;
        uint16_t bdr = has ? (s->tank_energy[t] > 0 ? COL_GOLD : COL_BORDER) : COL_DIM_TEXT;
        bot_draw_box(fb, bx, 35, 38, 18, has ? COL_BG : COL_PANEL_DIM, bdr);
        bot_draw_text(fb, bx + 4, 38, tank_lbl[t], has ? COL_WHITE : COL_DIM_TEXT);
        if (has) {
            int tw = (s->tank_energy[t] * 30) / 32;
            if (tw > 30) tw = 30;
            bot_fill_rect(fb, bx + 4, 48, 30, 3, COL_PANEL_DIM);
            if (tw > 0) {
                bot_fill_rect(fb, bx + 4, 48, tw, 3, t == 2 ? COL_CYAN : COL_GREEN);
            }
        }
    }

    // 3x3 Touch Weapon Grid (y=62..234)
    const char* const* names = s->character ? zero_tech_names : x_weapon_names;
    for (int i = 0; i < 9; i++) {
        int col = i % 3;
        int row = i / 3;
        int bx = 4 + col * 105;
        int by = 62 + row * 57;
        int bw = 101;
        int bh = 53;

        bool unlocked = (i == 0) || (((s->unlocked_mask >> (i - 1)) & 1) != 0);
        bool equipped = s->in_stage && (!s->character ? (s->current_weapon == i) : (i == 0));

        uint16_t fill = equipped ? RGB565(24, 58, 118) : (unlocked ? COL_PANEL : COL_PANEL_DIM);
        uint16_t border = equipped ? COL_ACTIVE_BDR : (unlocked ? COL_BORDER : COL_DIM_TEXT);
        bot_draw_box(fb, bx, by, bw, bh, fill, border);
        if (equipped) {
            // Double glow border for active weapon
            bot_draw_box(fb, bx + 1, by + 1, bw - 2, bh - 2, fill, COL_GOLD);
        }

        // Top color accent bar
        uint16_t acc = unlocked ? weapon_accent[i] : COL_DIM_TEXT;
        bot_fill_rect(fb, bx + 4, by + 5, bw - 8, 4, acc);

        // Try blitting the authentic Mega Man X4 weapon icon sprite from PS1 VRAM!
        // D_800F1AD8 tile indices: 0x19 (X-Buster), 0x1B..0x22 (8 Maverick weapons)
        static const int vram_icon_tile[9] = {0x19, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F, 0x20, 0x21, 0x22};
        static const uint8_t vram_icon_clut[9] = {0x4C, 0x4E, 0x4F, 0x50, 0x51, 0x52, 0x53, 0x54, 0x55};
        static const uint8_t vram_icon_alt[9]  = {0x56, 0x58, 0x59, 0x5A, 0x5B, 0x5C, 0x5D, 0x5E, 0x5F};
        int drew_icon = 0;
        if (s->in_stage && unlocked && s->title_frames) {
            uint8_t clut_b = equipped ? vram_icon_alt[i] : vram_icon_clut[i];
            drew_icon = mmx4_3ds_blit_vram_sprite_to_bottom(
                s->title_frames, vram_icon_tile[i], bx + 18, by + 24, clut_b, fb);
        }

        // Weapon name (shifted right if authentic sprite icon was drawn on left)
        if (drew_icon > 0) {
            bot_draw_text(fb, bx + 32, by + 16, names[i], unlocked ? COL_WHITE : COL_DIM_TEXT);
        } else {
            bot_draw_text_centered(fb, bx, by + 16, bw, names[i], unlocked ? COL_WHITE : COL_DIM_TEXT);
        }

        // Energy bar or status text
        if (!unlocked) {
            bot_draw_text_centered(fb, bx, by + 34, bw, "LOCKED", COL_DIM_TEXT);
        } else if (i == 0 || s->character) {
            bot_draw_text_centered(fb, bx, by + 34, bw, equipped ? "EQUIPPED" : "READY",
                                   equipped ? COL_GOLD : COL_CYAN);
        } else {
            int bar_x = bx + (drew_icon > 0 ? 32 : 10);
            int bar_y = by + 35;
            int bar_w = bw - (drew_icon > 0 ? 38 : 20);
            int bar_h = 8;
            bot_draw_box(fb, bar_x, bar_y, bar_w, bar_h, COL_BG, COL_GRAY);
            int ew = (s->weapon_energy[i] * (bar_w - 4)) / 48;
            if (ew > bar_w - 4) ew = bar_w - 4;
            if (ew > 0) {
                bot_fill_rect(fb, bar_x + 2, bar_y + 2, ew, bar_h - 4, acc);
            }
        }
    }
}

static void draw_options_tab(uint16_t* fb) {
    bot_draw_text(fb, 12, 38, "SCREEN MODE (TOP 400X240):", COL_CYAN);

    static const char* const mode_labels[3] = {"TRUE WIDE", "1:1 (4:3)", "STRETCH"};
    for (int m = 0; m < 3; m++) {
        int bx = 8 + m * 103;
        bool active = ((int)mmx4_3ds_display_mode == m);
        bot_draw_box(fb, bx, 52, 98, 34,
                     active ? RGB565(24, 64, 124) : COL_PANEL,
                     active ? COL_ACTIVE_BDR : COL_BORDER);
        bot_draw_text_centered(fb, bx, 66, 98, mode_labels[m], active ? COL_GOLD : COL_WHITE);
    }

    // Audio toggle
    bot_draw_text(fb, 12, 98, "AUDIO:", COL_CYAN);
    bool audio_on = mmx4_3ds_audio_active && !mmx4_3ds_audio_muted;
    bot_draw_box(fb, 8, 112, 148, 32,
                 audio_on ? RGB565(20, 68, 52) : COL_PANEL,
                 audio_on ? COL_GREEN : COL_BORDER);
    bot_draw_text_centered(fb, 8, 125, 148,
                           !mmx4_3ds_audio_active ? "NO DSPFIRM.CDC"
                                                  : (mmx4_3ds_audio_muted ? "AUDIO: MUTED" : "AUDIO: ON"),
                           audio_on ? COL_WHITE : COL_GRAY);

    // FPS toggle
    bot_draw_text(fb, 168, 98, "FPS DISPLAY:", COL_CYAN);
    bot_draw_box(fb, 164, 112, 148, 32,
                 mmx4_3ds_show_fps ? RGB565(24, 64, 124) : COL_PANEL,
                 mmx4_3ds_show_fps ? COL_ACTIVE_BDR : COL_BORDER);
    bot_draw_text_centered(fb, 164, 125, 148,
                           mmx4_3ds_show_fps ? "FPS: SHOWN" : "FPS: HIDDEN",
                           COL_WHITE);

    // Controls summary box
    bot_draw_box(fb, 8, 152, 304, 42, COL_PANEL_DIM, COL_BORDER);
    bot_draw_text(fb, 14, 159, "B:JUMP  Y:SHOOT  A:DASH  X:SPEC", COL_WHITE);
    bot_draw_text(fb, 14, 173, "L/R:WEAPON  SEL+R:SCREEN  SEL+ST:EXIT", COL_GRAY);

    // Exit button
    bot_draw_box(fb, 60, 202, 200, 30, RGB565(90, 22, 28), COL_RED);
    bot_draw_text_centered(fb, 60, 214, 200, "EXIT TO HOME MENU", COL_WHITE);
}

static void redraw_hud(const Mmx4HudSnapshot* s, bool flush_now) {
    uint16_t* fb = ctr_hal_get_bottom_fb();
    if (!fb) {
        return;
    }
    bot_fill_rect(fb, 0, 0, BOT_W, BOT_H, COL_BG);

    // Top tab bar (y=0..28)
    bool w_act = (g_tab == HUD_TAB_WEAPONS);
    bot_draw_box(fb, 4, 3, 104, 24, w_act ? RGB565(26, 62, 122) : COL_PANEL_DIM,
                 w_act ? COL_ACTIVE_BDR : COL_BORDER);
    bot_draw_text_centered(fb, 4, 12, 104, "WEAPONS", w_act ? COL_GOLD : COL_GRAY);

    bool o_act = (g_tab == HUD_TAB_OPTIONS);
    bot_draw_box(fb, 112, 3, 104, 24, o_act ? RGB565(26, 62, 122) : COL_PANEL_DIM,
                 o_act ? COL_ACTIVE_BDR : COL_BORDER);
    bot_draw_text_centered(fb, 112, 12, 104, "OPTIONS", o_act ? COL_GOLD : COL_GRAY);

    if (mmx4_3ds_show_fps) {
        char fps_buf[16];
        snprintf(fps_buf, sizeof(fps_buf), "FPS:%4.1f", (double)mmx4_3ds_current_fps);
        bot_draw_text(fb, 226, 12, fps_buf, COL_CYAN);
    } else {
        bot_draw_text(fb, 238, 12, "MMX4 3DS", COL_GRAY);
    }

    if (g_tab == HUD_TAB_WEAPONS) {
        draw_weapons_tab(fb, s);
    } else {
        draw_options_tab(fb);
    }

    if (flush_now) {
        ctr_hal_present_bottom();
    }
}

void mmx4_3ds_hud_init(void) {
    memset(&g_last_snap, 0, sizeof(g_last_snap));
    g_force_redraw = true;
    redraw_hud(&g_last_snap, true);
}

void mmx4_3ds_hud_set_disc(const char* path) {
    if (path) {
        strncpy(g_disc_label, path, sizeof(g_disc_label) - 1);
        g_disc_label[sizeof(g_disc_label) - 1] = '\0';
    }
}

void mmx4_3ds_hud_set_status(const char* status) {
    if (status) {
        strncpy(g_status_label, status, sizeof(g_status_label) - 1);
        g_status_label[sizeof(g_status_label) - 1] = '\0';
    }
}

void mmx4_3ds_hud_show_error(const char* title, const char* line1, const char* line2, const char* line3) {
    uint16_t* fb = ctr_hal_get_bottom_fb();
    if (!fb) {
        return;
    }
    bot_fill_rect(fb, 0, 0, BOT_W, BOT_H, COL_BG);
    bot_draw_box(fb, 8, 8, 304, 224, COL_PANEL, COL_RED);
    bot_draw_text_centered(fb, 8, 22, 304, "MEGA MAN X4 - 3DS PORT", COL_CYAN);
    bot_draw_text_centered(fb, 8, 48, 304, title ? title : "ERROR", COL_RED);
    if (line1) bot_draw_text_centered(fb, 8, 84, 304, line1, COL_WHITE);
    if (line2) bot_draw_text_centered(fb, 8, 102, 304, line2, COL_GOLD);
    if (line3) bot_draw_text_centered(fb, 8, 120, 304, line3, COL_GRAY);
    bot_draw_text_centered(fb, 8, 196, 304, "PRESS START OR B TO EXIT", COL_WHITE);
    ctr_hal_present_bottom();
}

void mmx4_3ds_hud_tick(void) {
    bool just_pressed = false;
    uint16_t tx = 0, ty = 0;
    ctr_hal_touch_state(NULL, &just_pressed, &tx, &ty);

    if (just_pressed) {
        // Tab bar hits
        if (hit_rect(tx, ty, 4, 3, 104, 24)) {
            g_tab = HUD_TAB_WEAPONS;
            g_force_redraw = true;
        } else if (hit_rect(tx, ty, 112, 3, 104, 24)) {
            g_tab = HUD_TAB_OPTIONS;
            g_force_redraw = true;
        } else if (g_tab == HUD_TAB_WEAPONS) {
            // Sub Tank hits
            for (int t = 0; t < 3; t++) {
                if (hit_rect(tx, ty, 186 + t * 42, 35, 38, 18)) {
                    mmx4_3ds_bridge_use_tank(t);
                    g_force_redraw = true;
                }
            }
            // 3x3 Weapon Grid hits
            for (int i = 0; i < 9; i++) {
                int bx = 4 + (i % 3) * 105;
                int by = 62 + (i / 3) * 57;
                if (hit_rect(tx, ty, bx, by, 101, 53)) {
                    mmx4_3ds_bridge_equip_weapon(i);
                    g_force_redraw = true;
                }
            }
        } else {
            // Options tab hits
            for (int m = 0; m < 3; m++) {
                if (hit_rect(tx, ty, 8 + m * 103, 52, 98, 34)) {
                    mmx4_3ds_display_mode = (Mmx43dsDisplayMode)m;
                    g_force_redraw = true;
                }
            }
            if (hit_rect(tx, ty, 8, 112, 148, 32)) {
                mmx4_3ds_audio_muted = !mmx4_3ds_audio_muted;
                g_force_redraw = true;
            }
            if (hit_rect(tx, ty, 164, 112, 148, 32)) {
                mmx4_3ds_show_fps = !mmx4_3ds_show_fps;
                g_force_redraw = true;
            }
            if (hit_rect(tx, ty, 60, 202, 200, 30)) {
                mmx4_3ds_exit_requested = true;
            }
        }
    }

    Mmx4HudSnapshot snap;
    mmx4_3ds_bridge_snapshot(&snap);
    int fps_x10 = (int)(mmx4_3ds_current_fps * 10.0f);

    bool full_changed = g_force_redraw ||
                        g_tab != g_last_tab ||
                        mmx4_3ds_display_mode != g_last_mode ||
                        mmx4_3ds_audio_muted != g_last_muted ||
                        mmx4_3ds_show_fps != g_last_show_fps ||
                        memcmp(&snap, &g_last_snap, sizeof(snap)) != 0;

    if (full_changed) {
        g_last_snap = snap;
        g_last_fps_x10 = fps_x10;
        g_last_mode = mmx4_3ds_display_mode;
        g_last_muted = mmx4_3ds_audio_muted;
        g_last_show_fps = mmx4_3ds_show_fps;
        g_last_tab = g_tab;
        g_force_redraw = false;
        redraw_hud(&snap, true);
    } else if (mmx4_3ds_show_fps && fps_x10 != g_last_fps_x10) {
        g_last_fps_x10 = fps_x10;
        uint16_t* fb = ctr_hal_get_bottom_fb();
        if (fb) {
            bot_fill_rect(fb, 224, 9, 92, 12, COL_BG);
            char fps_buf[16];
            snprintf(fps_buf, sizeof(fps_buf), "FPS:%4.1f", (double)mmx4_3ds_current_fps);
            bot_draw_text(fb, 226, 12, fps_buf, COL_CYAN);
            ctr_hal_present_bottom();
        }
    }
}
