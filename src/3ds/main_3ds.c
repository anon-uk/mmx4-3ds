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
volatile Mmx43dsDisplayMode mmx4_3ds_display_mode = MMX4_3DS_DISPLAY_TRUE_WIDESCREEN;
volatile bool mmx4_3ds_audio_muted = false;
volatile bool mmx4_3ds_show_fps = true;
volatile float mmx4_3ds_current_fps = 0.0f;
volatile bool mmx4_3ds_audio_active = false;

#ifdef VERSION_JP
#define MMX4_VER_TAG "jp"
#elif defined(VERSION_EU)
#define MMX4_VER_TAG "eu"
#else
#define MMX4_VER_TAG "us"
#endif

int mmx4_3ds_is_true_widescreen(void) {
    return mmx4_3ds_display_mode == MMX4_3DS_DISPLAY_TRUE_WIDESCREEN ? 1 : 0;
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

static void wait_for_exit_on_error(const char* title, const char* l1, const char* l2, const char* l3) {
    mmx4_3ds_hud_show_error(title, l1, l2, l3);
    while (ctr_hal_apt_main_loop()) {
        uint32_t down = 0;
        ctr_hal_hid_scan(NULL, &down, NULL, NULL);
        if (down & (CTR_BTN_START | CTR_BTN_B)) {
            break;
        }
        ctr_hal_wait_vblank();
    }
}

int main(int argc, char** argv) {
    (void)argc;
    (void)argv;

    ctr_hal_init();

    ensure_dir("sdmc:/3ds");
    ensure_dir("sdmc:/3ds/mmx4");
    ensure_dir("sdmc:/3ds/mmx4/memcards");
    chdir("sdmc:/3ds/mmx4");

    mmx4_pc_canonical_load = 0;
    mmx4_pc_saturn_heat = 0;

    mmx4_3ds_hud_init();

    const char* disc = find_disc_image();
    if (!disc) {
        wait_for_exit_on_error(
            "DISC IMAGE NOT FOUND",
            "PLACE YOUR PS1 .CUE AND .BIN AT:",
            "SD:/3DS/MMX4/MMX4." MMX4_VER_TAG ".CUE",
            "(OR SD:/3DS/MMX4/MMX4.CUE)");
        mmx4_3ds_shutdown();
        return 1;
    }

    mmx4_3ds_hud_set_disc(disc);
    if (Psyz_CdSetDiskPath(disc) != 0) {
        wait_for_exit_on_error(
            "FAILED TO OPEN DISC IMAGE",
            "CHECK THAT BOTH .CUE AND .BIN",
            "ARE IN SD:/3DS/MMX4/",
            "AND MATCH THE .CUE FILENAME");
        mmx4_3ds_shutdown();
        return 1;
    }

    Psyz_SpuInit();
    Psyz_AudioInit();
    mmx4_3ds_hud_init();

    func_80012024();

    mmx4_3ds_shutdown();
    return 0;
}
