#ifndef MMX4_CTR_HAL_H
#define MMX4_CTR_HAL_H

#include <stdbool.h>
#include <stdint.h>

// Normalized 3DS button bitmask (matches libctru KEY_* bits without needing <3ds.h>).
#define CTR_BTN_A       (1u << 0)
#define CTR_BTN_B       (1u << 1)
#define CTR_BTN_SELECT  (1u << 2)
#define CTR_BTN_START   (1u << 3)
#define CTR_BTN_DRIGHT  (1u << 4)
#define CTR_BTN_DLEFT   (1u << 5)
#define CTR_BTN_DUP     (1u << 6)
#define CTR_BTN_DDOWN   (1u << 7)
#define CTR_BTN_R       (1u << 8)
#define CTR_BTN_L       (1u << 9)
#define CTR_BTN_X       (1u << 10)
#define CTR_BTN_Y       (1u << 11)
#define CTR_BTN_ZL      (1u << 14)
#define CTR_BTN_ZR      (1u << 15)
#define CTR_BTN_TOUCH   (1u << 20)

// Lifecycle & timing
void ctr_hal_init(void);
void ctr_hal_exit(void);
bool ctr_hal_apt_main_loop(void);
uint64_t ctr_hal_get_time_ms(void);

// Top screen (400x240 RGB565) & Bottom screen (320x240 RGB565), rotated 90 deg CCW
uint16_t* ctr_hal_get_top_fb(void);
uint16_t* ctr_hal_get_bottom_fb(void);
void ctr_hal_present_frame(void);
void ctr_hal_present_bottom(void);
void ctr_hal_wait_vblank(void);

// Input & Touchscreen
void ctr_hal_hid_scan(uint32_t* held, uint32_t* down, int16_t* cpad_x, int16_t* cpad_y);
void ctr_hal_touch_state(bool* held, bool* just_pressed, uint16_t* tx, uint16_t* ty);

// Audio (NDSP 44100Hz 16-bit stereo)
typedef void (*CtrAudioFillFn)(int16_t* dst, int frames);
int ctr_hal_audio_init(CtrAudioFillFn fill_cb);
void ctr_hal_audio_destroy(void);
void ctr_hal_audio_lock(void);
void ctr_hal_audio_unlock(void);

#endif // MMX4_CTR_HAL_H
