// Nintendo 3DS input backend for Psy-Z and MMX4.
#include "ctr_hal.h"
#include "platform_3ds.h"

#include <libetc.h>
#include <psyz.h>
#include <psyz/log.h>
#include <string.h>

#define CPAD_DEADZONE 40

static uint32_t g_last_held = 0;
static int16_t g_last_cpad_x = 0;
static int16_t g_last_cpad_y = 0;

void MyPadInit(int mode) {
    (void)mode;
}

static uint16_t map_ctr_to_psx(uint32_t keys, int16_t cx, int16_t cy) {
    uint16_t pressed = 0;

    // Face buttons (3DS layout -> PlayStation layout):
    //   B -> Cross (Jump)
    //   Y -> Square (Buster / Saber)
    //   A -> Circle (Dash)
    //   X -> Triangle (Special / Giga Attack)
    if (keys & CTR_BTN_X)      pressed |= PADRup;
    if (keys & CTR_BTN_B)      pressed |= PADRdown;
    if (keys & CTR_BTN_Y)      pressed |= PADRleft;
    if (keys & CTR_BTN_A)      pressed |= PADRright;

    // D-Pad + Circle Pad -> PS1 D-Pad
    if ((keys & CTR_BTN_DUP)    || cy >  CPAD_DEADZONE) pressed |= PADLup;
    if ((keys & CTR_BTN_DDOWN)  || cy < -CPAD_DEADZONE) pressed |= PADLdown;
    if ((keys & CTR_BTN_DLEFT)  || cx < -CPAD_DEADZONE) pressed |= PADLleft;
    if ((keys & CTR_BTN_DRIGHT) || cx >  CPAD_DEADZONE) pressed |= PADLright;

    // Shoulder buttons
    if (keys & CTR_BTN_L)      pressed |= PADL1;
    if (keys & CTR_BTN_R)      pressed |= PADR1;
    if (keys & CTR_BTN_ZL)     pressed |= PADL2;
    if (keys & CTR_BTN_ZR)     pressed |= PADR2;

    // Start / Select
    if (keys & CTR_BTN_START)  pressed |= PADstart;
    if (keys & CTR_BTN_SELECT) pressed |= PADselect;

    return pressed;
}

static void handle_hotkeys(uint32_t held, uint32_t down) {
    if ((down & CTR_BTN_TOUCH) || ((held & CTR_BTN_SELECT) && (down & CTR_BTN_R))) {
        mmx4_3ds_display_mode =
            (mmx4_3ds_display_mode == MMX4_3DS_DISPLAY_PIXEL_PERFECT)
                ? MMX4_3DS_DISPLAY_STRETCH_FULL
                : MMX4_3DS_DISPLAY_PIXEL_PERFECT;
        mmx4_3ds_hud_update();
    }
    if ((held & CTR_BTN_SELECT) && (down & CTR_BTN_START)) {
        mmx4_3ds_exit_requested = true;
    }
}

uint16_t mmx4_3ds_read_buttons(void) {
    uint32_t held = 0;
    uint32_t down = 0;
    int16_t cx = 0;
    int16_t cy = 0;
    ctr_hal_hid_scan(&held, &down, &cx, &cy);
    g_last_held = held;
    g_last_cpad_x = cx;
    g_last_cpad_y = cy;
    handle_hotkeys(held, down);
    return map_ctr_to_psx(held, cx, cy);
}

static unsigned char cpad_to_byte(int16_t val, int invert) {
    int scaled = invert ? -val : val;
    // Circle Pad range is roughly [-156, +156] -> [0, 255], center 0x80.
    int out = 128 + (scaled * 127) / 156;
    if (out < 0) out = 0;
    if (out > 255) out = 255;
    return (unsigned char)out;
}

void Psyz_PadsPoll(void) {
    char frame[PSYZ_PAD_BUF_LEN];
    uint32_t held = 0;
    uint32_t down = 0;
    int16_t cx = 0;
    int16_t cy = 0;

    ctr_hal_hid_scan(&held, &down, &cx, &cy);
    g_last_held = held;
    g_last_cpad_x = cx;
    g_last_cpad_y = cy;
    handle_hotkeys(held, down);

    uint16_t pressed = map_ctr_to_psx(held, cx, cy);
    PsyzControllerKind kind = Psyz_PadsSetKind(0, 0, PSYZ_CTRL_QUERY_KIND);
    memset(frame, 0, sizeof(frame));
    frame[0] = 0x00;
    frame[1] = (char)kind;

    switch (kind) {
    case PSYZ_CTRL_ANALOG_PAD:
    case PSYZ_CTRL_ANALOG_STICK:
        frame[2] = (char)(~(pressed >> 8) & 0xFF);
        frame[3] = (char)(~pressed & 0xFF);
        frame[4] = (char)0x80;
        frame[5] = (char)0x80;
        frame[6] = (char)cpad_to_byte(cx, 0);
        frame[7] = (char)cpad_to_byte(cy, 1);
        break;
    case PSYZ_CTRL_DIGITAL_PAD:
        frame[2] = (char)(~(pressed >> 8) & 0xFF);
        frame[3] = (char)(~pressed & 0xFF);
        break;
    case PSYZ_CTRL_DISCONNECTED:
        memset(frame, 0xFF, sizeof(frame));
        break;
    default:
        frame[1] = (char)PSYZ_CTRL_DIGITAL_PAD;
        frame[2] = (char)(~(pressed >> 8) & 0xFF);
        frame[3] = (char)(~pressed & 0xFF);
        break;
    }
    Psyz_PadsSet(0, frame, sizeof(frame));

    memset(frame, 0xFF, sizeof(frame));
    Psyz_PadsSet(1, frame, sizeof(frame));
}
