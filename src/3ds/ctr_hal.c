#include "ctr_hal.h"
#include "platform_3ds.h"

#include <3ds.h>
#include <string.h>

#define AUDIO_SAMPLE_RATE 44100.0f
#define AUDIO_CHANNELS 2
#define AUDIO_BUF_FRAMES 1024
#define AUDIO_NUM_BUFS 4
#define AUDIO_BUF_BYTES (AUDIO_BUF_FRAMES * AUDIO_CHANNELS * sizeof(int16_t))

static bool g_gfx_initialized = false;

// NDSP audio state
static bool g_audio_initialized = false;
static volatile bool g_audio_stop = false;
static CtrAudioFillFn g_audio_fill_cb = NULL;
static RecursiveLock g_audio_lock;
static Thread g_audio_thread = NULL;
static int16_t* g_audio_pcm = NULL;
static int16_t g_audio_mix_tmp[AUDIO_BUF_FRAMES * AUDIO_CHANNELS];
static ndspWaveBuf g_wave_bufs[AUDIO_NUM_BUFS];
static LightEvent g_audio_event;

// Cached touch state (updated on every hidScanInput)
static bool g_touch_held = false;
static bool g_touch_down_pending = false;
static uint16_t g_touch_x = 0;
static uint16_t g_touch_y = 0;

static void ndsp_callback(void* userdata) {
    (void)userdata;
    LightEvent_Signal(&g_audio_event);
}

static void audio_thread_main(void* arg) {
    (void)arg;
    while (!g_audio_stop) {
        bool queued_any = false;
        for (int i = 0; i < AUDIO_NUM_BUFS; i++) {
            if (g_wave_bufs[i].status == NDSP_WBUF_DONE ||
                g_wave_bufs[i].status == NDSP_WBUF_FREE) {
                int16_t* dst = g_audio_pcm + i * (AUDIO_BUF_FRAMES * AUDIO_CHANNELS);
                if (g_audio_fill_cb && !mmx4_3ds_audio_muted) {
                    g_audio_fill_cb(g_audio_mix_tmp, AUDIO_BUF_FRAMES);
                    memcpy(dst, g_audio_mix_tmp, AUDIO_BUF_BYTES);
                } else {
                    memset(dst, 0, AUDIO_BUF_BYTES);
                }
                DSP_FlushDataCache(dst, AUDIO_BUF_BYTES);
                g_wave_bufs[i].data_vaddr = dst;
                g_wave_bufs[i].nsamples = AUDIO_BUF_FRAMES;
                g_wave_bufs[i].looping = false;
                g_wave_bufs[i].status = NDSP_WBUF_FREE;
                ndspChnWaveBufAdd(0, &g_wave_bufs[i]);
                queued_any = true;
            }
        }
        if (!queued_any && !g_audio_stop) {
            LightEvent_WaitTimeout(&g_audio_event, 10000000LL);
        }
    }
}

void ctr_hal_init(void) {
    if (g_gfx_initialized) {
        return;
    }
    osSetSpeedupEnable(true);

    gfxInitDefault();
    gfxSetScreenFormat(GFX_TOP, GSP_RGB565_OES);
    gfxSetDoubleBuffering(GFX_TOP, true);
    gfxSet3D(false);

    // Graphical RGB565 bottom screen (single-buffered for crisp instant HUD updates).
    gfxSetScreenFormat(GFX_BOTTOM, GSP_RGB565_OES);
    gfxSetDoubleBuffering(GFX_BOTTOM, false);

    // Clear top & bottom framebuffers to black.
    for (int i = 0; i < 2; i++) {
        uint16_t* top = (uint16_t*)gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
        if (top) {
            memset(top, 0, 400 * 240 * sizeof(uint16_t));
        }
        gfxFlushBuffers();
        gfxSwapBuffers();
    }
    uint16_t* bot = (uint16_t*)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    if (bot) {
        memset(bot, 0, 320 * 240 * sizeof(uint16_t));
        gfxFlushBuffers();
    }
    g_gfx_initialized = true;
}

void ctr_hal_exit(void) {
    ctr_hal_audio_destroy();
    if (g_gfx_initialized) {
        gfxExit();
        g_gfx_initialized = false;
    }
}

bool ctr_hal_apt_main_loop(void) {
    return aptMainLoop();
}

uint64_t ctr_hal_get_time_ms(void) {
    return osGetTime();
}

uint16_t* ctr_hal_get_top_fb(void) {
    return (uint16_t*)gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
}

uint16_t* ctr_hal_get_bottom_fb(void) {
    return (uint16_t*)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
}

void ctr_hal_present_frame(void) {
    uint16_t* top = (uint16_t*)gfxGetFramebuffer(GFX_TOP, GFX_LEFT, NULL, NULL);
    if (top) {
        GSPGPU_FlushDataCache(top, 400 * 240 * sizeof(uint16_t));
    }
    gfxSwapBuffers();
}

void ctr_hal_present_bottom(void) {
    uint16_t* bot = (uint16_t*)gfxGetFramebuffer(GFX_BOTTOM, GFX_LEFT, NULL, NULL);
    if (bot) {
        GSPGPU_FlushDataCache(bot, 320 * 240 * sizeof(uint16_t));
    }
}

void ctr_hal_wait_vblank(void) {
    gspWaitForVBlank();
}

void ctr_hal_hid_scan(uint32_t* held, uint32_t* down, int16_t* cpad_x, int16_t* cpad_y) {
    hidScanInput();
    uint32_t kheld = hidKeysHeld();
    uint32_t kdown = hidKeysDown();

    if (kheld & KEY_TOUCH) {
        touchPosition tp;
        hidTouchRead(&tp);
        g_touch_held = true;
        g_touch_x = tp.px;
        g_touch_y = tp.py;
        if (kdown & KEY_TOUCH) {
            g_touch_down_pending = true;
        }
    } else {
        g_touch_held = false;
    }

    if (held) {
        *held = kheld;
    }
    if (down) {
        *down = kdown;
    }
    if (cpad_x || cpad_y) {
        circlePosition pos;
        hidCircleRead(&pos);
        if (cpad_x) {
            *cpad_x = pos.dx;
        }
        if (cpad_y) {
            *cpad_y = pos.dy;
        }
    }
}

void ctr_hal_touch_state(bool* held, bool* just_pressed, uint16_t* tx, uint16_t* ty) {
    if (held) {
        *held = g_touch_held;
    }
    if (just_pressed) {
        *just_pressed = g_touch_down_pending;
        g_touch_down_pending = false;
    }
    if (tx) {
        *tx = g_touch_x;
    }
    if (ty) {
        *ty = g_touch_y;
    }
}

int ctr_hal_audio_init(CtrAudioFillFn fill_cb) {
    if (g_audio_initialized) {
        return 0;
    }
    RecursiveLock_Init(&g_audio_lock);
    LightEvent_Init(&g_audio_event, RESET_ONESHOT);

    if (R_FAILED(ndspInit())) {
        mmx4_3ds_audio_active = false;
        return -1;
    }

    g_audio_pcm = (int16_t*)linearAlloc(AUDIO_NUM_BUFS * AUDIO_BUF_BYTES);
    if (!g_audio_pcm) {
        ndspExit();
        mmx4_3ds_audio_active = false;
        return -1;
    }
    memset(g_audio_pcm, 0, AUDIO_NUM_BUFS * AUDIO_BUF_BYTES);
    memset(g_wave_bufs, 0, sizeof(g_wave_bufs));
    for (int i = 0; i < AUDIO_NUM_BUFS; i++) {
        g_wave_bufs[i].status = NDSP_WBUF_FREE;
    }

    ndspSetOutputMode(NDSP_OUTPUT_STEREO);
    ndspChnReset(0);
    ndspChnSetInterp(0, NDSP_INTERP_LINEAR);
    ndspChnSetRate(0, AUDIO_SAMPLE_RATE);
    ndspChnSetFormat(0, NDSP_FORMAT_STEREO_PCM16);
    float mix[12] = {1.0f, 1.0f};
    ndspChnSetMix(0, mix);
    ndspSetCallback(ndsp_callback, NULL);

    g_audio_fill_cb = fill_cb;
    g_audio_stop = false;

    int32_t prio = 0x30;
    svcGetThreadPriority(&prio, CUR_THREAD_HANDLE);
    int32_t audio_prio = prio > 0x18 ? prio - 2 : 0x18;

    g_audio_thread = threadCreate(audio_thread_main, NULL, 32 * 1024, audio_prio, 2, false);
    if (!g_audio_thread) {
        g_audio_thread = threadCreate(audio_thread_main, NULL, 32 * 1024, audio_prio, -2, false);
    }
    if (!g_audio_thread) {
        linearFree(g_audio_pcm);
        g_audio_pcm = NULL;
        ndspExit();
        mmx4_3ds_audio_active = false;
        return -1;
    }

    g_audio_initialized = true;
    mmx4_3ds_audio_active = true;
    return 0;
}

void ctr_hal_audio_destroy(void) {
    if (!g_audio_initialized) {
        return;
    }
    g_audio_stop = true;
    LightEvent_Signal(&g_audio_event);
    if (g_audio_thread) {
        threadJoin(g_audio_thread, UINT64_MAX);
        threadFree(g_audio_thread);
        g_audio_thread = NULL;
    }
    ndspChnReset(0);
    ndspExit();
    if (g_audio_pcm) {
        linearFree(g_audio_pcm);
        g_audio_pcm = NULL;
    }
    g_audio_initialized = false;
    mmx4_3ds_audio_active = false;
}

void ctr_hal_audio_lock(void) {
    if (g_audio_initialized) {
        RecursiveLock_Lock(&g_audio_lock);
    }
}

void ctr_hal_audio_unlock(void) {
    if (g_audio_initialized) {
        RecursiveLock_Unlock(&g_audio_lock);
    }
}
