// Nintendo 3DS entry point for Mega Man X4.
#include "ctr_hal.h"
#include "platform_3ds.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// Globals expected by src/pc/* and src/main/* (matching src/pc/main.c).
int mmx4_pc_sfx_group = -1;
unsigned int mmx4_pc_sfx_index = 0;
const char* mmx4_pc_sfx_raw = NULL;
unsigned int mmx4_pc_sfx_frames = 360;
const char* mmx4_pc_replay_path = NULL;
extern int mmx4_pc_canonical_load;
extern int mmx4_pc_saturn_heat;

// Psy-Z and game entry points (forward declared to avoid 3ds/psyz typedef clash).
extern int Psyz_CdSetDiskPath(const char* path);
extern int Psyz_AudioInit(void);
extern void Psyz_AudioDestroy(void);
extern void Psyz_SpuInit(void);
extern void func_80012024(void);

// Shared 3DS platform state.
volatile bool mmx4_3ds_exit_requested = false;
volatile Mmx43dsDisplayMode mmx4_3ds_display_mode = MMX4_3DS_DISPLAY_STRETCH_FULL;
volatile bool mmx4_3ds_bottom_hud_visible = true;
volatile float mmx4_3ds_current_fps = 0.0f;
volatile bool mmx4_3ds_audio_active = false;

static char g_disc_path[256] = "(none)";
static char g_status_msg[128] = "Starting...";

#ifdef VERSION_JP
#define MMX4_VER_STR "JP (SLPS_009.02)"
#define MMX4_VER_TAG "jp"
#elif defined(VERSION_EU)
#define MMX4_VER_STR "EU (SLES_011.76)"
#define MMX4_VER_TAG "eu"
#else
#define MMX4_VER_STR "US (SLUS_005.61)"
#define MMX4_VER_TAG "us"
#endif

void mmx4_3ds_hud_set_disc(const char* path) {
    if (path) {
        strncpy(g_disc_path, path, sizeof(g_disc_path) - 1);
        g_disc_path[sizeof(g_disc_path) - 1] = '\0';
    }
}

void mmx4_3ds_hud_set_status(const char* status) {
    if (status) {
        strncpy(g_status_msg, status, sizeof(g_status_msg) - 1);
        g_status_msg[sizeof(g_status_msg) - 1] = '\0';
    }
}

void mmx4_3ds_hud_update(void) {
    ctr_hal_console_clear();
    ctr_hal_console_printf("========================================\n");
    ctr_hal_console_printf("  Mega Man X4 - Nintendo 3DS Port\n");
    ctr_hal_console_printf("  Version: %s\n", MMX4_VER_STR);
    ctr_hal_console_printf("========================================\n\n");
    ctr_hal_console_printf("Status : %s\n", g_status_msg);
    ctr_hal_console_printf("Disc   : %s\n", g_disc_path);
    ctr_hal_console_printf("FPS    : %-6.1f\n", (double)mmx4_3ds_current_fps);
    ctr_hal_console_printf("Audio  : %s\n",
        mmx4_3ds_audio_active ? "NDSP 44.1kHz Stereo" : "Silent (no dspfirm.cdc)");
    ctr_hal_console_printf("Screen : %s\n\n",
        mmx4_3ds_display_mode == MMX4_3DS_DISPLAY_PIXEL_PERFECT
            ? "1:1 Pixel Perfect (320x240)"
            : "Widescreen Full (400x240)");
    ctr_hal_console_printf("Controls:\n");
    ctr_hal_console_printf("  D-Pad / C-Pad : Move\n");
    ctr_hal_console_printf("  B / Y         : Jump / Attack\n");
    ctr_hal_console_printf("  A / X         : Dash / Special\n");
    ctr_hal_console_printf("  L / R         : Weapon Switch\n");
    ctr_hal_console_printf("  Touch / SEL+R : Toggle Widescreen\n");
    ctr_hal_console_printf("  SELECT + START: Exit\n");
}

void mmx4_3ds_hud_update_fps(void) {
    // Update only the FPS number in-place (row 8, col 10) without clearing the console.
    ctr_hal_console_printf("\x1b[8;10H%-6.1f", (double)mmx4_3ds_current_fps);
}

void mmx4_3ds_shutdown(void) {
    Psyz_AudioDestroy();
    ctr_hal_exit();
}

static bool file_exists(const char* path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static void ensure_dir(const char* path) {
    struct stat st;
    if (stat(path, &st) != 0) {
        mkdir(path, 0755);
    }
}

static const char* find_disc_image(void) {
    static const char* const candidates[] = {
        "sdmc:/3ds/mmx4/mmx4." MMX4_VER_TAG ".cue",
        "sdmc:/3ds/mmx4/mmx4.cue",
        "sdmc:/3ds/mmx4/disks/mmx4." MMX4_VER_TAG ".cue",
        "sdmc:/3ds/mmx4/disks/mmx4.cue",
        "mmx4." MMX4_VER_TAG ".cue",
        "mmx4.cue",
        "disks/mmx4." MMX4_VER_TAG ".cue",
        "disks/mmx4.cue",
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        if (file_exists(candidates[i])) {
            return candidates[i];
        }
    }
    return NULL;
}

static void wait_for_exit_on_error(const char* title, const char* detail) {
    ctr_hal_console_clear();
    ctr_hal_console_printf("========================================\n");
    ctr_hal_console_printf("  Mega Man X4 - Nintendo 3DS Port\n");
    ctr_hal_console_printf("========================================\n\n");
    ctr_hal_console_printf("ERROR: %s\n\n", title);
    ctr_hal_console_printf("%s\n\n", detail);
    ctr_hal_console_printf("Place your PlayStation disc image (.cue\n");
    ctr_hal_console_printf("and .bin) on the SD card at:\n\n");
    ctr_hal_console_printf("  sdmc:/3ds/mmx4/mmx4.%s.cue\n", MMX4_VER_TAG);
    ctr_hal_console_printf("  (or sdmc:/3ds/mmx4/mmx4.cue)\n\n");
    ctr_hal_console_printf("Press START or B to exit.\n");

    while (ctr_hal_apt_main_loop()) {
        uint32_t down = 0;
        ctr_hal_hid_scan(NULL, &down, NULL, NULL);
        if (down & (CTR_BTN_START | CTR_BTN_B)) {
            break;
        }
        ctr_hal_present_frame();
        ctr_hal_wait_vblank();
    }
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

    ctr_hal_init();

    // Prepare SD card data & save directories.
    ensure_dir("sdmc:/3ds");
    ensure_dir("sdmc:/3ds/mmx4");
    ensure_dir("sdmc:/3ds/mmx4/memcards");
    // Use sdmc:/3ds/mmx4 as working directory so memcard.c auto-creates cards there.
    chdir("sdmc:/3ds/mmx4");

    mmx4_pc_canonical_load = 0;
    mmx4_pc_saturn_heat = 0;

    mmx4_3ds_hud_set_status("Searching for disc image...");
    mmx4_3ds_hud_update();

    const char* disc = find_disc_image();
    if (!disc) {
        wait_for_exit_on_error(
            "Disc image not found!",
            "This port does not include game assets.");
        mmx4_3ds_shutdown();
        return 1;
    }

    mmx4_3ds_hud_set_disc(disc);
    mmx4_3ds_hud_set_status("Loading disc image...");
    mmx4_3ds_hud_update();

    if (Psyz_CdSetDiskPath(disc) != 0) {
        wait_for_exit_on_error(
            "Failed to open disc image!",
            "Check that both .cue and .bin files\nare present and valid.");
        mmx4_3ds_shutdown();
        return 1;
    }

    Psyz_SpuInit();
    Psyz_AudioInit();

    mmx4_3ds_hud_set_status("Running");
    mmx4_3ds_hud_update();

    func_80012024();

    mmx4_3ds_shutdown();
    return 0;
}
