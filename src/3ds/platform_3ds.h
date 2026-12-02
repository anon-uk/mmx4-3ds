#ifndef MMX4_PLATFORM_3DS_H
#define MMX4_PLATFORM_3DS_H

#include <stdbool.h>
#include <stdint.h>

// Display scaling mode on the 400x240 top screen.
typedef enum {
    MMX4_3DS_DISPLAY_TRUE_WIDESCREEN = 0, // Native 400x240 true widescreen (1:1 pixels, +80px view)
    MMX4_3DS_DISPLAY_PIXEL_PERFECT   = 1, // Classic 320x240 centered (1:1 pixels, 40px borders)
    MMX4_3DS_DISPLAY_STRETCH_FULL    = 2, // Stretched 320x240 -> 400x240
} Mmx43dsDisplayMode;

// Shared state between 3DS platform modules.
extern volatile bool mmx4_3ds_exit_requested;
extern volatile Mmx43dsDisplayMode mmx4_3ds_display_mode;
extern volatile bool mmx4_3ds_audio_muted;
extern volatile bool mmx4_3ds_show_fps;
extern volatile float mmx4_3ds_current_fps;
extern volatile bool mmx4_3ds_audio_active;

// Helper queried by game code (e.g. BG renderer) to know if true 400px width is active.
int mmx4_3ds_is_true_widescreen(void);

// Input helper used by src/pc/input.c on 3DS (returns PS1 PAD* bitmask).
uint16_t mmx4_3ds_read_buttons(void);

// Bottom-screen graphical dual-screen UI (Weapons + Options).
void mmx4_3ds_hud_init(void);
void mmx4_3ds_hud_tick(void);
void mmx4_3ds_hud_set_disc(const char* path);
void mmx4_3ds_hud_set_status(const char* status);
void mmx4_3ds_hud_show_error(const char* title, const char* line1, const char* line2, const char* line3);

// Game-state bridge for bottom-screen Weapons & Sub Tanks UI.
typedef struct {
    int in_stage;
    int character;         // 0 = X, 1 = Zero
    int hp;
    int max_hp;
    int lives;
    int current_weapon;    // 0 = Buster/Saber, 1..8 = Special Weapons
    uint8_t unlocked_mask; // bit 0..7 -> weapons 1..8
    int weapon_energy[9];  // 0..48
    int has_tank[3];       // E-Tank 1, E-Tank 2, W-Tank
    int tank_energy[3];    // 0..32
    const uint8_t* title_frames; // SP_TITLE_FRAMES for authentic VRAM weapon icons
} Mmx4HudSnapshot;

void mmx4_3ds_bridge_snapshot(Mmx4HudSnapshot* out);
void mmx4_3ds_bridge_equip_weapon(int weapon_id);
void mmx4_3ds_bridge_use_tank(int tank_idx);

// Blit an authentic MMX4 pause/weapon menu sprite from PS1 VRAM (base 0x1D60) to bottom RGB565 FB.
int mmx4_3ds_blit_vram_sprite_to_bottom(
    const uint8_t* archive, int tile, int dst_x, int dst_y, uint8_t clut_byte, uint16_t* bot_fb);

// Queue a 3DS button glyph (0=Y,1=X,2=B,3=A,4=L,5=ZL,6=R,7=ZR) for the Key Config menu.
void mmx4_3ds_queue_button_glyph(int button_index, int x, int y, int locked);

// Clean shutdown invoked when exiting via HOME menu or SELECT+START.
void mmx4_3ds_shutdown(void);

#endif // MMX4_PLATFORM_3DS_H
