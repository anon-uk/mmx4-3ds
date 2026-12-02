// Psy-Z audio backend for Nintendo 3DS using NDSP via ctr_hal.
#include "ctr_hal.h"
#include "platform_3ds.h"

#include <psyz.h>
#include <psyz/log.h>
#include <string.h>

static volatile int g_is_paused = 0;
static int g_is_init = 0;

static void fill_audio_samples(int16_t* dst, int frames) {
    Psyz_AudioLock();
    if (g_is_paused) {
        memset(dst, 0, (size_t)frames * 2 * sizeof(int16_t));
    } else {
        Psyz_SpuPullSamples(dst, frames);
    }
    Psyz_AudioUnlock();
}

int Psyz_AudioInit(void) {
    if (g_is_init) {
        return 0;
    }
    Psyz_SpuInit();
    g_is_paused = 0;
    if (ctr_hal_audio_init(fill_audio_samples) != 0) {
        WARNF("3DS NDSP unavailable (missing dspfirm.cdc); continuing silently");
    }
    g_is_init = 1;
    return 0;
}

void Psyz_AudioDestroy(void) {
    if (!g_is_init) {
        return;
    }
    ctr_hal_audio_destroy();
    g_is_init = 0;
}

void Psyz_AudioLock(void) {
    ctr_hal_audio_lock();
}

void Psyz_AudioUnlock(void) {
    ctr_hal_audio_unlock();
}

void Psyz_AudioPause(void) {
    g_is_paused = 1;
}

void Psyz_AudioUnpause(void) {
    g_is_paused = 0;
}

int Psyz_AudioIsPaused(void) {
    return g_is_paused;
}
