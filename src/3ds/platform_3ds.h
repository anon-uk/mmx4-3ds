#ifndef MMX4_PLATFORM_3DS_H
#define MMX4_PLATFORM_3DS_H

#include <stdbool.h>
#include <stdint.h>

// Display scaling mode on the 400x240 top screen.
typedef enum {
    MMX4_3DS_DISPLAY_PIXEL_PERFECT = 0, // 320x240 centered (1:1 pixels, 40px borders)
    MMX4_3DS_DISPLAY_STRETCH_FULL = 1,  // 400x240 horizontal stretch
} Mmx43dsDisplayMode;

// Shared state between 3DS platform modules.
extern volatile bool mmx4_3ds_exit_requested;
extern volatile Mmx43dsDisplayMode mmx4_3ds_display_mode;
extern volatile bool mmx4_3ds_bottom_hud_visible;
extern volatile float mmx4_3ds_current_fps;
extern volatile bool mmx4_3ds_audio_active;

// Input helper used by src/pc/input.c on 3DS (returns PS1 PAD* bitmask).
uint16_t mmx4_3ds_read_buttons(void);

// Bottom-screen HUD refresh (full redraw vs fast in-place FPS line update).
void mmx4_3ds_hud_update(void);
void mmx4_3ds_hud_update_fps(void);

// Log a status line to the bottom-screen log buffer.
void mmx4_3ds_hud_set_disc(const char* path);
void mmx4_3ds_hud_set_status(const char* status);

// Queue a 3DS button glyph (0=Y,1=X,2=B,3=A,4=L,5=ZL,6=R,7=ZR) for the Key Config menu.
void mmx4_3ds_queue_button_glyph(int button_index, int x, int y, int locked);

// Clean shutdown invoked when exiting via HOME menu or SELECT+START.
void mmx4_3ds_shutdown(void);

#endif // MMX4_PLATFORM_3DS_H
