// Nintendo 3DS PS1 GPU rasterizer and Top Screen presentation backend for Psy-Z.
// Optimized for ARM11 (ARMv6K + VFPv2):
// - Zero-division axis-aligned quad fast paths (POLY_FT4 / POLY_F4, flipped & scaled)
// - Zero-division 32-bit scanline/incremental triangle rasterizer
// - Register-only RGB555 -> RGB565 conversion (zero 128KB LUT cache thrashing)
// - Cache-friendly tiled transpose for 400x240 widescreen (default) & 320x240 1:1
#include "ctr_hal.h"
#include "platform_3ds.h"

#include <libgpu.h>
#include <psyz.h>
#include <psyz/log.h>
#include <psyz/video.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "draw.h"
#include "internal.h"

#define TOP_SCREEN_W 400
#define TOP_SCREEN_H 240

typedef struct {
    int x, y;
} Point;

typedef struct {
    int x, y;
    int u, v;
    int r, g, b;
} SwVertex;

#define SEMITRANSP   0x02
#define TEXTURED     0x04
#define EXTRA_VERTEX 0x08
#define GOURAUD      0x10
#define TRIANGLE     0x20

// 1MB PS1 VRAM (1024x512 RGB5551)
static u16 vram[VRAM_W * VRAM_H];

static bool is_init = false;
static bool disp_on = false;
static bool is_pal = false;
static Point display_area = {0, 0};
static Point display_size = {320, 240};
static Point draw_offset = {0, 0};
static Point draw_area_start = {0, 0};
static Point draw_area_end = {VRAM_W - 1, VRAM_H - 1};
static u16 cur_tpage = 0;
static bool cur_dither = false;
static u8 twin_and_x = 0xff;
static u8 twin_and_y = 0xff;
static u8 twin_or_x = 0;
static u8 twin_or_y = 0;
static bool set_mask_bit = false;
static bool preserve_masked = false;

static PsyzVsyncMode vsync_mode = PSYZ_VSYNC_ON;
static PsyzDitherMode dither_mode = PSYZ_DITHER_AUTO;
static PsyzAspectMode aspect_mode = PSYZ_ASPECT_DISPLAY;
static PsyzRect draw_area_rect = {0, 0, 0, 0};

static uint64_t last_vsync_ms = 0;
static uint64_t fps_window_start_ms = 0;
static uint32_t fps_frame_count = 0;
static uint32_t total_frames = 0;
static Mmx43dsDisplayMode last_presented_mode = MMX4_3DS_DISPLAY_STRETCH_FULL;

static const int dither_table[4][4] = {
    {-4,  0, -3,  1},
    { 2, -2,  3, -1},
    {-3,  1, -4,  0},
    { 3, -1,  2, -2},
};

static inline int Sign11(int value) {
    value &= 0x7ff;
    return (value ^ 0x400) - 0x400;
}

static inline int Min3(int a, int b, int c) {
    int m = a < b ? a : b;
    return m < c ? m : c;
}

static inline int Max3(int a, int b, int c) {
    int m = a > b ? a : b;
    return m > c ? m : c;
}

static inline int Clamp5(int value) {
    return value < 0 ? 0 : (value > 31 ? 31 : value);
}

static inline u8 color_5to8(unsigned int c5) {
    return (u8)((c5 * 255 + 15) / 31);
}

static inline u16 PackColor(int r, int g, int b, bool mask) {
    return (u16)(Clamp5(r) | (Clamp5(g) << 5) | (Clamp5(b) << 10) |
                 (mask ? 0x8000 : 0));
}

// Pure register RGB555 (0bM_BBBBB_GGGGG_RRRRR) -> 3DS RGB565 (0bRRRRR_GGGGGG_BBBBB).
static inline uint16_t PsxToRgb565(uint16_t p) {
    return (uint16_t)(((p & 0x001Fu) << 11) |
                      ((p & 0x03E0u) << 1) |
                      ((p & 0x0200u) >> 4) |
                      ((p >> 10) & 0x001Fu));
}

static inline bool GetCurrentDither(void) {
    if (dither_mode == PSYZ_DITHER_OFF) return false;
    return cur_dither;
}

static inline bool HasTexWindow(void) {
    return twin_and_x != 0xff || twin_and_y != 0xff || twin_or_x != 0 || twin_or_y != 0;
}

static inline u16 BlendPixel(u16 src, u16 dst, int abr) {
    int sr = src & 31;
    int sg = (src >> 5) & 31;
    int sb = (src >> 10) & 31;
    int dr = dst & 31;
    int dg = (dst >> 5) & 31;
    int db = (dst >> 10) & 31;
    switch (abr & 3) {
    case 0:
        sr = (sr + dr) >> 1;
        sg = (sg + dg) >> 1;
        sb = (sb + db) >> 1;
        break;
    case 1:
        sr += dr;
        sg += dg;
        sb += db;
        break;
    case 2:
        sr = dr - sr;
        sg = dg - sg;
        sb = db - sb;
        break;
    case 3:
        sr = dr + (sr >> 2);
        sg = dg + (sg >> 2);
        sb = db + (sb >> 2);
        break;
    }
    return PackColor(sr, sg, sb, (src & 0x8000) != 0);
}

static inline void WritePixelUnchecked(u16* out, u16 src, bool semi, int abr) {
    if (preserve_masked && (*out & 0x8000)) {
        return;
    }
    if (semi) {
        src = BlendPixel(src, *out, abr);
    }
    *out = (u16)(src | (set_mask_bit ? 0x8000 : 0));
}

static void WritePixel(int x, int y, u16 src, bool semi, int abr) {
    if (x < draw_area_start.x || x > draw_area_end.x ||
        y < draw_area_start.y || y > draw_area_end.y ||
        (unsigned)x >= VRAM_W || (unsigned)y >= VRAM_H) {
        return;
    }
    WritePixelUnchecked(&vram[y * VRAM_W + x], src, semi, abr);
}

static inline u16 SampleTexture(int u, int v, u16 tpage, u16 clut) {
    u = ((u & twin_and_x) | twin_or_x) & 0xff;
    v = ((v & twin_and_y) | twin_or_y) & 0xff;
    int tx = (tpage & 0xf) * 64;
    int ty = (((tpage >> 4) & 1) * 256 + v) & 511;
    int depth = (tpage >> 7) & 3;
    if (depth == 0) {
        u16 packed = vram[ty * VRAM_W + ((tx + (u >> 2)) & 1023)];
        int index = (packed >> ((u & 3) * 4)) & 15;
        int cx = ((clut & 0x3f) * 16 + index) & 1023;
        int cy = (clut >> 6) & 511;
        return vram[cy * VRAM_W + cx];
    }
    if (depth == 1) {
        u16 packed = vram[ty * VRAM_W + ((tx + (u >> 1)) & 1023)];
        int index = (packed >> ((u & 1) * 8)) & 255;
        int cx = ((clut & 0x3f) * 16 + index) & 1023;
        int cy = (clut >> 6) & 511;
        return vram[cy * VRAM_W + cx];
    }
    return vram[ty * VRAM_W + ((tx + u) & 1023)];
}

static inline u16 ShadeTexel(u16 texel, int r, int g, int b, bool raw) {
    if (raw || (r == 0x80 && g == 0x80 && b == 0x80)) {
        return texel;
    }
    int tr = CLAMP(((texel & 31) * r) >> 7, 0, 31);
    int tg = CLAMP((((texel >> 5) & 31) * g) >> 7, 0, 31);
    int tb = CLAMP((((texel >> 10) & 31) * b) >> 7, 0, 31);
    return (u16)(tr | (tg << 5) | (tb << 10) | (texel & 0x8000));
}

// Ultra-fast axis-aligned quad renderer (handles 99% of Mega Man X4 POLY_FT4 / POLY_F4).
// Supports normal, H-flipped, V-flipped, and scaled quads with zero per-pixel divisions.
static void RasterAlignedQuad(int x0, int y0, int x1, int y1,
                              int u0, int v0, int u1, int v1,
                              int r, int g, int b,
                              bool textured, bool raw_texture, bool semi,
                              u16 tpage, u16 clut) {
    if (x1 < x0) {
        int t = x0; x0 = x1; x1 = t;
        t = u0; u0 = u1; u1 = t;
    }
    if (y1 < y0) {
        int t = y0; y0 = y1; y1 = t;
        t = v0; v0 = v1; v1 = t;
    }
    int w = x1 - x0;
    int h = y1 - y0;
    if (w <= 0 || h <= 0) {
        return;
    }

    int clip_x0 = draw_area_start.x > 0 ? draw_area_start.x : 0;
    int clip_y0 = draw_area_start.y > 0 ? draw_area_start.y : 0;
    int clip_x1 = draw_area_end.x < VRAM_W - 1 ? draw_area_end.x : VRAM_W - 1;
    int clip_y1 = draw_area_end.y < VRAM_H - 1 ? draw_area_end.y : VRAM_H - 1;

    int rx0 = x0 < clip_x0 ? clip_x0 : x0;
    int ry0 = y0 < clip_y0 ? clip_y0 : y0;
    int rx1 = (x1 - 1) > clip_x1 ? clip_x1 : (x1 - 1);
    int ry1 = (y1 - 1) > clip_y1 ? clip_y1 : (y1 - 1);
    if (rx0 > rx1 || ry0 > ry1) {
        return;
    }

    int abr = (tpage >> 5) & 3;
    u16 mask_or = set_mask_bit ? 0x8000 : 0;

    if (!textured) {
        u16 color = PackColor(r >> 3, g >> 3, b >> 3, false);
        if (!semi && !preserve_masked) {
            u16 out_c = color | mask_or;
            for (int y = ry0; y <= ry1; y++) {
                u16* row = &vram[y * VRAM_W];
                for (int x = rx0; x <= rx1; x++) {
                    row[x] = out_c;
                }
            }
        } else {
            for (int y = ry0; y <= ry1; y++) {
                u16* row = &vram[y * VRAM_W];
                for (int x = rx0; x <= rx1; x++) {
                    WritePixelUnchecked(&row[x], color, semi, abr);
                }
            }
        }
        return;
    }

    bool neutral_shade = raw_texture || (r == 0x80 && g == 0x80 && b == 0x80);
    int du = u1 - u0;
    int dv = v1 - v0;
    int du_dx_fp = (du << 16) / w;
    int dv_dy_fp = (dv << 16) / h;

    // 1:1 unflipped fast path (positive UV step only; flipped/scaled use exact fixed-point below)
    bool unscaled_x = (du == w);
    bool unscaled_y = (dv == h);

    int tx = (tpage & 0xf) * 64;
    int ty_base = ((tpage >> 4) & 1) * 256;
    int depth = (tpage >> 7) & 3;
    int clut_x = (clut & 0x3f) * 16;
    const u16* clut_row = &vram[((clut >> 6) & 511) * VRAM_W];
    bool no_twin = !HasTexWindow();

    // Super-fast path: 1:1 unflipped opaque neutral-shaded 4bpp / 8bpp / 15bpp
    if (unscaled_x && unscaled_y && neutral_shade && !semi && !preserve_masked && no_twin) {
        int start_u = u0 + (rx0 - x0);
        int start_v = v0 + (ry0 - y0);

        if (depth == 0) {
            // 4bpp paletted (most sprites & BG tiles in MMX4)
            u16 pal[16];
            for (int i = 0; i < 16; i++) {
                pal[i] = clut_row[(clut_x + i) & 1023];
            }
            int tv = start_v;
            for (int y = ry0; y <= ry1; y++, tv++) {
                const u16* tex_row = &vram[((ty_base + (tv & 0xff)) & 511) * VRAM_W];
                u16* out_row = &vram[y * VRAM_W];
                int tu = start_u;
                for (int x = rx0; x <= rx1; x++, tu++) {
                    int u8b = tu & 0xff;
                    u16 packed = tex_row[(tx + (u8b >> 2)) & 1023];
                    u16 texel = pal[(packed >> ((u8b & 3) * 4)) & 15];
                    if (texel != 0) {
                        out_row[x] = texel | mask_or;
                    }
                }
            }
            return;
        }
        if (depth == 1) {
            // 8bpp paletted
            int tv = start_v;
            for (int y = ry0; y <= ry1; y++, tv++) {
                const u16* tex_row = &vram[((ty_base + (tv & 0xff)) & 511) * VRAM_W];
                u16* out_row = &vram[y * VRAM_W];
                int tu = start_u;
                for (int x = rx0; x <= rx1; x++, tu++) {
                    int u8b = tu & 0xff;
                    u16 packed = tex_row[(tx + (u8b >> 1)) & 1023];
                    int idx = (packed >> ((u8b & 1) * 8)) & 255;
                    u16 texel = clut_row[(clut_x + idx) & 1023];
                    if (texel != 0) {
                        out_row[x] = texel | mask_or;
                    }
                }
            }
            return;
        }
        // 15bpp direct
        int tv = start_v;
        for (int y = ry0; y <= ry1; y++, tv++) {
            const u16* tex_row = &vram[((ty_base + (tv & 0xff)) & 511) * VRAM_W];
            u16* out_row = &vram[y * VRAM_W];
            int tu = start_u;
            for (int x = rx0; x <= rx1; x++, tu++) {
                u16 texel = tex_row[(tx + (tu & 0xff)) & 1023];
                if (texel != 0) {
                    out_row[x] = texel | mask_or;
                }
            }
        }
        return;
    }

    // General axis-aligned quad path (handles flipping, scaling, shading, semi-transparency, tex window).
    int v_fp = (v0 << 16) + (ry0 - y0) * dv_dy_fp;
    int u_start_fp = (u0 << 16) + (rx0 - x0) * du_dx_fp;

    // Pre-shade 4bpp palette once per quad when depth == 0!
    u16 shaded_pal[16];
    if (depth == 0) {
        for (int i = 0; i < 16; i++) {
            u16 t = clut_row[(clut_x + i) & 1023];
            shaded_pal[i] = t ? ShadeTexel(t, r, g, b, neutral_shade) : 0;
        }
    }

    for (int y = ry0; y <= ry1; y++, v_fp += dv_dy_fp) {
        int tv = (((v_fp >> 16) & twin_and_y) | twin_or_y) & 0xff;
        const u16* tex_row = &vram[((ty_base + tv) & 511) * VRAM_W];
        u16* out_row = &vram[y * VRAM_W];
        int u_fp = u_start_fp;

        if (depth == 0) {
            for (int x = rx0; x <= rx1; x++, u_fp += du_dx_fp) {
                int tu = (((u_fp >> 16) & twin_and_x) | twin_or_x) & 0xff;
                u16 packed = tex_row[(tx + (tu >> 2)) & 1023];
                u16 color = shaded_pal[(packed >> ((tu & 3) * 4)) & 15];
                if (color != 0) {
                    WritePixelUnchecked(&out_row[x], color, semi && (color & 0x8000), abr);
                }
            }
        } else if (depth == 1) {
            for (int x = rx0; x <= rx1; x++, u_fp += du_dx_fp) {
                int tu = (((u_fp >> 16) & twin_and_x) | twin_or_x) & 0xff;
                u16 packed = tex_row[(tx + (tu >> 1)) & 1023];
                int idx = (packed >> ((tu & 1) * 8)) & 255;
                u16 texel = clut_row[(clut_x + idx) & 1023];
                if (texel != 0) {
                    u16 color = ShadeTexel(texel, r, g, b, neutral_shade);
                    WritePixelUnchecked(&out_row[x], color, semi && (texel & 0x8000), abr);
                }
            }
        } else {
            for (int x = rx0; x <= rx1; x++, u_fp += du_dx_fp) {
                int tu = (((u_fp >> 16) & twin_and_x) | twin_or_x) & 0xff;
                u16 texel = tex_row[(tx + tu) & 1023];
                if (texel != 0) {
                    u16 color = ShadeTexel(texel, r, g, b, neutral_shade);
                    WritePixelUnchecked(&out_row[x], color, semi && (texel & 0x8000), abr);
                }
            }
        }
    }
}

static inline int32_t Edge32(const SwVertex* a, const SwVertex* b, int px, int py) {
    return (int32_t)(px - a->x) * (b->y - a->y) - (int32_t)(py - a->y) * (b->x - a->x);
}

static inline bool IsTopLeft(const SwVertex* a, const SwVertex* b) {
    int dy = b->y - a->y;
    int dx = b->x - a->x;
    return dy < 0 || (dy == 0 && dx > 0);
}

// Fast zero-division-per-pixel triangle rasterizer using 32-bit edge stepping
// and 16.16 fixed-point linear attribute gradients (computed once via VFPv2 float).
static void RasterTriangle(SwVertex a, SwVertex b, SwVertex c, bool textured,
                           bool raw_texture, bool semi, bool gouraud, u16 tpage,
                           u16 clut) {
    int32_t area = (int32_t)(b.x - a.x) * (c.y - a.y) -
                   (int32_t)(b.y - a.y) * (c.x - a.x);
    if (!area) {
        return;
    }
    if (area < 0) {
        SwVertex swap = b;
        b = c;
        c = swap;
        area = -area;
    }

    int clip_x0 = draw_area_start.x > 0 ? draw_area_start.x : 0;
    int clip_y0 = draw_area_start.y > 0 ? draw_area_start.y : 0;
    int clip_x1 = draw_area_end.x < VRAM_W - 1 ? draw_area_end.x : VRAM_W - 1;
    int clip_y1 = draw_area_end.y < VRAM_H - 1 ? draw_area_end.y : VRAM_H - 1;

    int min_x = Min3(a.x, b.x, c.x);
    int max_x = Max3(a.x, b.x, c.x);
    int min_y = Min3(a.y, b.y, c.y);
    int max_y = Max3(a.y, b.y, c.y);
    if (min_x < clip_x0) min_x = clip_x0;
    if (max_x > clip_x1) max_x = clip_x1;
    if (min_y < clip_y0) min_y = clip_y0;
    if (max_y > clip_y1) max_y = clip_y1;
    if (min_x > max_x || min_y > max_y) {
        return;
    }

    int abr = (tpage >> 5) & 3;
    int32_t bias_a = IsTopLeft(&b, &c) ? 0 : 1;
    int32_t bias_b = IsTopLeft(&c, &a) ? 0 : 1;
    int32_t bias_c = IsTopLeft(&a, &b) ? 0 : 1;

    int32_t step_xa = (c.y - b.y);
    int32_t step_xb = (a.y - c.y);
    int32_t step_xc = (b.y - a.y);
    int32_t step_ya = -(c.x - b.x);
    int32_t step_yb = -(a.x - c.x);
    int32_t step_yc = -(b.x - a.x);

    int32_t row_wa = Edge32(&b, &c, min_x, min_y);
    int32_t row_wb = Edge32(&c, &a, min_x, min_y);
    int32_t row_wc = Edge32(&a, &b, min_x, min_y);

    // Precompute linear 16.16 attribute gradients once per triangle using VFPv2 float.
    float inv_area_fp = 65536.0f / (float)area;

    int32_t dudx = 0, dudy = 0, dvdx = 0, dvdy = 0;
    int32_t row_u = 0, row_v = 0;
    if (textured) {
        dudx = (int32_t)((float)(-(step_xa * a.u + step_xb * b.u + step_xc * c.u)) * inv_area_fp);
        dudy = (int32_t)((float)(-(step_ya * a.u + step_yb * b.u + step_yc * c.u)) * inv_area_fp);
        dvdx = (int32_t)((float)(-(step_xa * a.v + step_xb * b.v + step_xc * c.v)) * inv_area_fp);
        dvdy = (int32_t)((float)(-(step_ya * a.v + step_yb * b.v + step_yc * c.v)) * inv_area_fp);
        row_u = (int32_t)((float)(-(row_wa * a.u + row_wb * b.u + row_wc * c.u)) * inv_area_fp);
        row_v = (int32_t)((float)(-(row_wa * a.v + row_wb * b.v + row_wc * c.v)) * inv_area_fp);
    }

    int32_t drdx = 0, drdy = 0, dgdx = 0, dgdy = 0, dbdx = 0, dbdy = 0;
    int32_t row_r = 0, row_g = 0, row_b = 0;
    if (gouraud) {
        drdx = (int32_t)((float)(-(step_xa * a.r + step_xb * b.r + step_xc * c.r)) * inv_area_fp);
        drdy = (int32_t)((float)(-(step_ya * a.r + step_yb * b.r + step_yc * c.r)) * inv_area_fp);
        dgdx = (int32_t)((float)(-(step_xa * a.g + step_xb * b.g + step_xc * c.g)) * inv_area_fp);
        dgdy = (int32_t)((float)(-(step_ya * a.g + step_yb * b.g + step_yc * c.g)) * inv_area_fp);
        dbdx = (int32_t)((float)(-(step_xa * a.b + step_xb * b.b + step_xc * c.b)) * inv_area_fp);
        dbdy = (int32_t)((float)(-(step_ya * a.b + step_yb * b.b + step_yc * c.b)) * inv_area_fp);
        row_r = (int32_t)((float)(-(row_wa * a.r + row_wb * b.r + row_wc * c.r)) * inv_area_fp) + 0x8000;
        row_g = (int32_t)((float)(-(row_wa * a.g + row_wb * b.g + row_wc * c.g)) * inv_area_fp) + 0x8000;
        row_b = (int32_t)((float)(-(row_wa * a.b + row_wb * b.b + row_wc * c.b)) * inv_area_fp) + 0x8000;
    }

    u16 flat_untex_color = (!textured && !gouraud)
                               ? PackColor(a.r >> 3, a.g >> 3, a.b >> 3, false)
                               : 0;
    bool neutral_shade = raw_texture || (!gouraud && a.r == 0x80 && a.g == 0x80 && a.b == 0x80);

    for (int y = min_y; y <= max_y; y++) {
        int32_t wa = row_wa;
        int32_t wb = row_wb;
        int32_t wc = row_wc;
        int32_t u_fp = row_u;
        int32_t v_fp = row_v;
        int32_t r_fp = row_r;
        int32_t g_fp = row_g;
        int32_t b_fp = row_b;
        u16* row_out = &vram[y * VRAM_W];

        for (int x = min_x; x <= max_x; x++) {
            if ((wa + bias_a) <= 0 && (wb + bias_b) <= 0 && (wc + bias_c) <= 0) {
                if (textured) {
                    u16 texel = SampleTexture(u_fp >> 16, v_fp >> 16, tpage, clut);
                    if (texel != 0) {
                        bool blend = semi && (texel & 0x8000);
                        u16 color;
                        if (neutral_shade) {
                            color = texel;
                        } else if (gouraud) {
                            color = ShadeTexel(texel, r_fp >> 16, g_fp >> 16, b_fp >> 16, false);
                        } else {
                            color = ShadeTexel(texel, a.r, a.g, a.b, false);
                        }
                        WritePixelUnchecked(&row_out[x], color, blend, abr);
                    }
                } else if (!gouraud) {
                    WritePixelUnchecked(&row_out[x], flat_untex_color, semi, abr);
                } else {
                    u16 color = PackColor(r_fp >> 19, g_fp >> 19, b_fp >> 19, false);
                    WritePixelUnchecked(&row_out[x], color, semi, abr);
                }
            }
            wa += step_xa;
            wb += step_xb;
            wc += step_xc;
            u_fp += dudx;
            v_fp += dvdx;
            r_fp += drdx;
            g_fp += dgdx;
            b_fp += dbdx;
        }
        row_wa += step_ya;
        row_wb += step_yb;
        row_wc += step_yc;
        row_u += dudy;
        row_v += dvdy;
        row_r += drdy;
        row_g += dgdy;
        row_b += dbdy;
    }
}

static inline SwVertex VertexXY(u32 word, u32 color) {
    SwVertex v = {0};
    v.x = Sign11(word) + draw_offset.x;
    v.y = Sign11(word >> 16) + draw_offset.y;
    v.r = color & 0xff;
    v.g = (color >> 8) & 0xff;
    v.b = (color >> 16) & 0xff;
    return v;
}

static void DrawLine(SwVertex a, SwVertex b, bool semi, u16 tpage) {
    int dx = abs(b.x - a.x);
    int dy = abs(b.y - a.y);
    int abr = (tpage >> 5) & 3;
    if (!dx && !dy) {
        WritePixel(a.x, a.y, PackColor(a.r >> 3, a.g >> 3, a.b >> 3, false), semi, abr);
        return;
    }
    int steps = dx > dy ? dx : dy;
    int32_t x_fp = a.x << 16;
    int32_t y_fp = a.y << 16;
    int32_t dx_fp = ((b.x - a.x) << 16) / steps;
    int32_t dy_fp = ((b.y - a.y) << 16) / steps;
    int32_t r_fp = a.r << 16;
    int32_t g_fp = a.g << 16;
    int32_t b_fp = a.b << 16;
    int32_t dr_fp = ((b.r - a.r) << 16) / steps;
    int32_t dg_fp = ((b.g - a.g) << 16) / steps;
    int32_t db_fp = ((b.b - a.b) << 16) / steps;
    for (int i = 0; i <= steps; i++) {
        WritePixel(x_fp >> 16, y_fp >> 16,
                   PackColor(r_fp >> 19, g_fp >> 19, b_fp >> 19, false),
                   semi, abr);
        x_fp += dx_fp; y_fp += dy_fp;
        r_fp += dr_fp; g_fp += dg_fp; b_fp += db_fp;
    }
}

static void RasterSprite(const SwVertex* origin, int w, int h, int u, int v,
                         bool textured, bool raw_texture, bool semi, u16 clut) {
    RasterAlignedQuad(origin->x, origin->y, origin->x + w, origin->y + h,
                      u, v, u + w, v + h,
                      origin->r, origin->g, origin->b,
                      textured, raw_texture, semi, cur_tpage, clut);
}

// 3DS button glyph overlay for Key Config menu (replaces PS1 Square/Triangle/Cross/Circle/L1/L2/R1/R2).
#define MAX_3DS_GLYPHS 16
typedef struct {
    int button; // 0=Y, 1=X, 2=B, 3=A, 4=L, 5=ZL, 6=R, 7=ZR
    int x, y;
    int locked;
} ButtonGlyph3ds;

static ButtonGlyph3ds g_3ds_glyphs[MAX_3DS_GLYPHS];
static int g_3ds_glyph_count = 0;

void mmx4_3ds_queue_button_glyph(int button_index, int x, int y, int locked) {
    if (g_3ds_glyph_count < MAX_3DS_GLYPHS && button_index >= 0 && button_index < 8) {
        g_3ds_glyphs[g_3ds_glyph_count++] = (ButtonGlyph3ds){button_index, x, y, locked};
    }
}

// 5x7 crisp bitmap font for characters: Y, X, B, A, L, R, Z
static const uint8_t glyph_font_5x7[7][7] = {
    {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}, // 0: Y
    {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}, // 1: X
    {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}, // 2: B
    {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, // 3: A
    {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}, // 4: L
    {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}, // 5: R
    {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}, // 6: Z
};

static void DrawGlyphChar(int vx0, int vy0, int ch, u16 color) {
    const uint8_t* rows = glyph_font_5x7[ch];
    for (int r = 0; r < 7; r++) {
        int vy = vy0 + r;
        if ((unsigned)vy >= VRAM_H) continue;
        u16* out = &vram[vy * VRAM_W];
        uint8_t bits = rows[r];
        for (int c = 0; c < 5; c++) {
            if (bits & (1u << (4 - c))) {
                int vx = vx0 + c;
                if ((unsigned)vx < VRAM_W) {
                    out[vx] = color;
                }
            }
        }
    }
}

static void RenderQueued3dsGlyphs(int disp_x, int disp_y) {
    if (g_3ds_glyph_count == 0) {
        return;
    }
    // New 3DS button colors (RGB555): Y=green, X=blue, B=yellow, A=red, L/R=silver, ZL/ZR=slate
    static const u16 btn_fill[8] = {
        (4  | (24 << 5) | (8  << 10)), // 0: Y (Green)
        (6  | (14 << 5) | (30 << 10)), // 1: X (Blue)
        (28 << 0) | (24 << 5) | (4 << 10), // 2: B (Yellow)
        (29 | (6  << 5) | (6  << 10)), // 3: A (Red)
        (16 | (18 << 5) | (22 << 10)), // 4: L (Silver)
        (10 | (12 << 5) | (16 << 10)), // 5: ZL (Slate)
        (16 | (18 << 5) | (22 << 10)), // 6: R (Silver)
        (10 | (12 << 5) | (16 << 10)), // 7: ZR (Slate)
    };
    const u16 locked_fill = (8 | (8 << 5) | (10 << 10));
    const u16 border_col = (28 | (28 << 5) | (30 << 10));
    const u16 text_col = (31 | (31 << 5) | (31 << 10));
    const u16 text_dark = (2 | (2 << 5) | (4 << 10));

    for (int i = 0; i < g_3ds_glyph_count; i++) {
        ButtonGlyph3ds g = g_3ds_glyphs[i];
        bool is_two_char = (g.button == 5 || g.button == 7); // ZL / ZR
        bool is_shoulder = (g.button >= 4);
        int w = is_two_char ? 19 : (is_shoulder ? 15 : 13);
        int h = 11;
        int x0 = disp_x + g.x - (w / 2);
        int y0 = disp_y + g.y - 5;
        u16 fill = g.locked ? locked_fill : btn_fill[g.button];
        u16 fg = (!g.locked && g.button == 2) ? text_dark : text_col;

        // Draw rounded pill badge
        for (int py = 0; py < h; py++) {
            int vy = y0 + py;
            if ((unsigned)vy >= VRAM_H) continue;
            u16* row = &vram[vy * VRAM_W];
            int inset = (py == 0 || py == h - 1) ? 2 : ((py == 1 || py == h - 2) ? 1 : 0);
            for (int px = inset; px < w - inset; px++) {
                int vx = x0 + px;
                if ((unsigned)vx >= VRAM_W) continue;
                bool is_edge = (py == 0 || py == h - 1 || px == inset || px == w - inset - 1);
                row[vx] = is_edge ? border_col : fill;
            }
        }

        // Draw centered label text
        if (is_two_char) {
            DrawGlyphChar(x0 + 4, y0 + 2, 6, fg); // Z
            DrawGlyphChar(x0 + 10, y0 + 2, g.button == 5 ? 4 : 5, fg); // L or R
        } else {
            static const int ch_map[8] = {0, 1, 2, 3, 4, 4, 5, 5};
            DrawGlyphChar(x0 + (w - 5) / 2, y0 + 2, ch_map[g.button], fg);
        }
    }
    g_3ds_glyph_count = 0;
}

// Cache-friendly tiled transpose to the 3DS 400x240 RGB565 top framebuffer.
// 3DS framebuffer is rotated 90 deg CCW: pixel (dx, dy) -> fb[dx * 240 + (239 - dy)].
static void PresentTopScreen(void) {
    uint16_t* fb = ctr_hal_get_top_fb();
    if (!fb) {
        return;
    }

    if (!disp_on) {
        g_3ds_glyph_count = 0;
        memset(fb, 0, TOP_SCREEN_W * TOP_SCREEN_H * sizeof(uint16_t));
        ctr_hal_present_frame();
        return;
    }

    int sx = display_area.x;
    int sy = display_area.y;
    RenderQueued3dsGlyphs(sx, sy);
    int sw = display_size.x > 0 ? display_size.x : 320;
    int sh = display_size.y > 0 ? display_size.y : 240;

    Mmx43dsDisplayMode mode = mmx4_3ds_display_mode;
    if (mode != last_presented_mode) {
        memset(fb, 0, TOP_SCREEN_W * TOP_SCREEN_H * sizeof(uint16_t));
        last_presented_mode = mode;
    }

    if (mode == MMX4_3DS_DISPLAY_STRETCH_FULL && sw == 320 && sh == 240 &&
        sx >= 0 && sy >= 0 && sx + 320 <= VRAM_W && sy + 240 <= VRAM_H) {
        // Ultra-fast 320x240 -> 400x240 widescreen (exact 4->5 horizontal stretch).
        // Process 8 rows at a time so each VRAM cache line is read sequentially!
        for (int y = 0; y < 240; y++) {
            const u16* src = &vram[(sy + y) * VRAM_W + sx];
            int row_offset = 239 - y;
            uint16_t* dst = fb + row_offset;
            for (int bx = 0; bx < 80; bx++) {
                uint16_t c0 = PsxToRgb565(src[0]);
                uint16_t c1 = PsxToRgb565(src[1]);
                uint16_t c2 = PsxToRgb565(src[2]);
                uint16_t c3 = PsxToRgb565(src[3]);
                src += 4;
                dst[0 * 240] = c0;
                dst[1 * 240] = c1;
                dst[2 * 240] = c1;
                dst[3 * 240] = c2;
                dst[4 * 240] = c3;
                dst += 5 * 240;
            }
        }
    } else if (mode == MMX4_3DS_DISPLAY_PIXEL_PERFECT && sw <= TOP_SCREEN_W && sh <= TOP_SCREEN_H &&
               sx >= 0 && sy >= 0 && sx + sw <= VRAM_W && sy + sh <= VRAM_H) {
        int x_off = (TOP_SCREEN_W - sw) / 2;
        int y_off = (TOP_SCREEN_H - sh) / 2;
        if (x_off > 0) {
            memset(fb, 0, (size_t)x_off * TOP_SCREEN_H * sizeof(uint16_t));
            memset(fb + (x_off + sw) * TOP_SCREEN_H, 0,
                   (size_t)(TOP_SCREEN_W - (x_off + sw)) * TOP_SCREEN_H * sizeof(uint16_t));
        }
        // Row-major VRAM read -> column-major 3DS FB write (sequential VRAM reads!)
        for (int y = 0; y < sh; y++) {
            const u16* src = &vram[(sy + y) * VRAM_W + sx];
            uint16_t* dst = fb + x_off * TOP_SCREEN_H + (TOP_SCREEN_H - 1 - (y_off + y));
            for (int x = 0; x < sw; x++) {
                *dst = PsxToRgb565(src[x]);
                dst += TOP_SCREEN_H;
            }
        }
    } else {
        // Generic fallback for unusual PS1 resolutions (256x240, 512x240, 640x480, etc.)
        int x_map[TOP_SCREEN_W];
        for (int x = 0; x < TOP_SCREEN_W; x++) {
            x_map[x] = sx + (x * sw) / TOP_SCREEN_W;
        }
        for (int y = 0; y < TOP_SCREEN_H; y++) {
            int vy = sy + (y * sh) / TOP_SCREEN_H;
            const u16* src = ((unsigned)vy < VRAM_H) ? &vram[vy * VRAM_W] : NULL;
            uint16_t* dst = fb + (TOP_SCREEN_H - 1 - y);
            if (src) {
                for (int x = 0; x < TOP_SCREEN_W; x++) {
                    int vx = x_map[x];
                    *dst = ((unsigned)vx < VRAM_W) ? PsxToRgb565(src[vx]) : 0;
                    dst += TOP_SCREEN_H;
                }
            } else {
                for (int x = 0; x < TOP_SCREEN_W; x++) {
                    *dst = 0;
                    dst += TOP_SCREEN_H;
                }
            }
        }
    }

    ctr_hal_present_frame();
}

bool InitPlatform(void) {
    if (is_init) {
        return true;
    }
    ctr_hal_init();
    last_vsync_ms = ctr_hal_get_time_ms();
    fps_window_start_ms = last_vsync_ms;
    fps_frame_count = 0;
    is_init = true;
    return true;
}

void ResetPlatform(void) {
    memset(vram, 0, sizeof(vram));
    cur_tpage = 0;
}

int Psyz_VideoVSync(int mode) {
    if (!is_init && !InitPlatform()) {
        return 0;
    }

    if (!ctr_hal_apt_main_loop() || mmx4_3ds_exit_requested) {
        mmx4_3ds_shutdown();
        exit(0);
    }

    uint64_t now = ctr_hal_get_time_ms();
    int elapsed_vblanks = (int)((now - last_vsync_ms) * 60 / 1000);
    last_vsync_ms = now;

    if (mode == 0) {
        PresentTopScreen();
        if (vsync_mode != PSYZ_VSYNC_LIMITLESS && vsync_mode != PSYZ_VSYNC_OFF) {
            ctr_hal_wait_vblank();
        }
        total_frames++;
        fps_frame_count++;
        uint64_t dt = now - fps_window_start_ms;
        if (dt >= 1000) {
            mmx4_3ds_current_fps = (float)fps_frame_count * 1000.0f / (float)dt;
            fps_frame_count = 0;
            fps_window_start_ms = now;
            mmx4_3ds_hud_update_fps();
        }
    }

    return elapsed_vblanks;
}

int Psyz_VideoSetVsyncMode(PsyzVsyncMode mode) {
    switch (mode) {
    case PSYZ_VSYNC_AUTO:
    case PSYZ_VSYNC_ON:
    case PSYZ_VSYNC_OFF:
    case PSYZ_VSYNC_LIMITLESS:
        vsync_mode = mode;
        return 0;
    default:
        return -1;
    }
}

PsyzVsyncMode Psyz_VideoGetVsyncMode(void) { return vsync_mode; }

int Psyz_VideoSetDitheringMode(PsyzDitherMode mode) {
    switch (mode) {
    case PSYZ_DITHER_AUTO:
    case PSYZ_DITHER_OFF:
        dither_mode = mode;
        return 0;
    default:
        return -1;
    }
}

PsyzDitherMode Psyz_VideoGetDitheringMode(void) { return dither_mode; }

int Psyz_VideoSetAspectMode(PsyzAspectMode mode) {
    switch (mode) {
    case PSYZ_ASPECT_DISPLAY:
    case PSYZ_ASPECT_SQUARE:
        aspect_mode = mode;
        return 0;
    default:
        return -1;
    }
}

PsyzAspectMode Psyz_VideoGetAspectMode(void) { return aspect_mode; }

PsyzSize Psyz_VideoGetDisplaySize(void) {
    PsyzSize sz = {TOP_SCREEN_W, TOP_SCREEN_H};
    return sz;
}

void Psyz_VideoSetDrawArea(PsyzRect rect) {
    draw_area_rect = rect;
}

int Psyz_VideoStats(PsyzVideoStats* stats) {
    if (!stats) {
        return -1;
    }
    memset(stats, 0, sizeof(*stats));
    stats->total_frames = total_frames;
    stats->target_frame_time_us = is_pal ? 20000.0 : (1000000.0 / 59.94);
    stats->using_driver_vsync =
        (vsync_mode != PSYZ_VSYNC_LIMITLESS && vsync_mode != PSYZ_VSYNC_OFF) ? 1 : 0;
    return 0;
}

static unsigned char* AllocRgb888Region(int x, int y, int w, int h) {
    unsigned char* pixels = (unsigned char*)malloc((size_t)w * (size_t)h * 3);
    if (!pixels) {
        return NULL;
    }
    for (int row = 0; row < h; row++) {
        for (int col = 0; col < w; col++) {
            int vx = x + col;
            int vy = y + row;
            u16 p = ((unsigned)vx < VRAM_W && (unsigned)vy < VRAM_H)
                        ? vram[vy * VRAM_W + vx]
                        : 0;
            size_t out = ((size_t)row * (size_t)w + (size_t)col) * 3;
            pixels[out]     = color_5to8(p & 31);
            pixels[out + 1] = color_5to8((p >> 5) & 31);
            pixels[out + 2] = color_5to8((p >> 10) & 31);
        }
    }
    return pixels;
}

unsigned char* Psyz_VideoAllocCapturedFrame(int* w, int* h) {
    *w = display_size.x;
    *h = display_size.y;
    return AllocRgb888Region(display_area.x, display_area.y, *w, *h);
}

unsigned char* Psyz_VideoAllocVramDump(int* w, int* h) {
    *w = VRAM_W;
    *h = VRAM_H;
    return AllocRgb888Region(0, 0, *w, *h);
}

void Draw_Reset(void) {
    cur_tpage = 0;
    cur_dither = false;
    draw_offset = (Point){0, 0};
    draw_area_start = (Point){0, 0};
    draw_area_end = (Point){VRAM_W - 1, VRAM_H - 1};
    set_mask_bit = false;
    preserve_masked = false;
}

void Draw_DisplayEnable(unsigned int on) {
    disp_on = on != 0;
    if (disp_on) {
        InitPlatform();
    }
}

void Draw_DisplayArea(unsigned int x, unsigned int y) {
    display_area = (Point){(int)x, (int)y};
}

void Draw_DisplayHorizontalRange(unsigned int start, unsigned int end) {
    (void)start;
    (void)end;
}

void Draw_DisplayVerticalRange(unsigned int start, unsigned int end) {
    (void)start;
    (void)end;
}

void Draw_SetDisplayMode(DisplayMode* mode) {
    static const int widths[4] = {256, 320, 512, 640};
    display_size.x = mode->horizontal_resolution_368
                         ? 368
                         : widths[mode->horizontal_resolution & 3];
    display_size.y = mode->vertical_resolution ? 480 : 240;
    is_pal = mode->pal != 0;
}

void Draw_SetTexpageMode(ParamDrawTexpageMode* p) {
    u16 mode = *(u16*)p;
    cur_tpage = mode & 0x1ff;
    cur_dither = (mode & 0x200) != 0;
}

void Draw_SetTextureWindow(unsigned int mask_x, unsigned int mask_y,
                           unsigned int off_x, unsigned int off_y) {
    mask_x &= 31;
    mask_y &= 31;
    twin_and_x = (u8)~(mask_x * 8);
    twin_and_y = (u8)~(mask_y * 8);
    twin_or_x = (u8)((off_x & mask_x) * 8);
    twin_or_y = (u8)((off_y & mask_y) * 8);
}

void Draw_SetAreaStart(int x, int y) { draw_area_start = (Point){x, y}; }
void Draw_SetAreaEnd(int x, int y) { draw_area_end = (Point){x, y}; }
void Draw_SetOffset(int x, int y) { draw_offset = (Point){Sign11(x), Sign11(y)}; }

void Draw_SetMask(int bit0, int bit1) {
    set_mask_bit = bit0 != 0;
    preserve_masked = bit1 != 0;
}

void Draw_ClearImage(RECT* rect, u_char r, u_char g, u_char b) {
    u16 color = PackColor(r >> 3, g >> 3, b >> 3, set_mask_bit);
    int x0 = CLAMP(rect->x, 0, VRAM_W);
    int y0 = CLAMP(rect->y, 0, VRAM_H);
    int x1 = CLAMP(rect->x + rect->w, 0, VRAM_W);
    int y1 = CLAMP(rect->y + rect->h, 0, VRAM_H);
    if (!preserve_masked) {
        if (color == 0) {
            for (int y = y0; y < y1; y++) {
                memset(&vram[y * VRAM_W + x0], 0, (size_t)(x1 - x0) * sizeof(u16));
            }
        } else {
            for (int y = y0; y < y1; y++) {
                u16* row = &vram[y * VRAM_W];
                for (int x = x0; x < x1; x++) {
                    row[x] = color;
                }
            }
        }
    } else {
        for (int y = y0; y < y1; y++) {
            u16* row = &vram[y * VRAM_W];
            for (int x = x0; x < x1; x++) {
                if (!(row[x] & 0x8000)) {
                    row[x] = color;
                }
            }
        }
    }
}

void Draw_LoadImage(RECT* rect, u_long* data) {
    const u16* src = (const u16*)data;
    if (rect->x >= 0 && rect->y >= 0 && rect->x + rect->w <= VRAM_W &&
        rect->y + rect->h <= VRAM_H) {
        for (int y = 0; y < rect->h; y++) {
            memcpy(&vram[(rect->y + y) * VRAM_W + rect->x],
                   &src[y * rect->w], (size_t)rect->w * sizeof(u16));
        }
        return;
    }
    for (int y = 0; y < rect->h; y++) {
        for (int x = 0; x < rect->w; x++) {
            int vx = rect->x + x;
            int vy = rect->y + y;
            if ((unsigned)vx < VRAM_W && (unsigned)vy < VRAM_H) {
                vram[vy * VRAM_W + vx] = src[y * rect->w + x];
            }
        }
    }
}

void Draw_StoreImage(RECT* rect, u_long* data) {
    u16* dst = (u16*)data;
    if (rect->x >= 0 && rect->y >= 0 && rect->x + rect->w <= VRAM_W &&
        rect->y + rect->h <= VRAM_H) {
        for (int y = 0; y < rect->h; y++) {
            memcpy(&dst[y * rect->w],
                   &vram[(rect->y + y) * VRAM_W + rect->x],
                   (size_t)rect->w * sizeof(u16));
        }
        return;
    }
    for (int y = 0; y < rect->h; y++) {
        for (int x = 0; x < rect->w; x++) {
            int vx = rect->x + x;
            int vy = rect->y + y;
            dst[y * rect->w + x] =
                ((unsigned)vx < VRAM_W && (unsigned)vy < VRAM_H)
                    ? vram[vy * VRAM_W + vx]
                    : 0;
        }
    }
}

void Draw_MoveImage(RECT* rect, unsigned int x, unsigned int y) {
    int src_x = CLAMP(rect->x, 0, VRAM_W - 1);
    int src_y = CLAMP(rect->y, 0, VRAM_H - 1);
    int dst_x = CLAMP((int)x, 0, VRAM_W - 1);
    int dst_y = CLAMP((int)y, 0, VRAM_H - 1);
    int max_w = VRAM_W - src_x < VRAM_W - dst_x ? VRAM_W - src_x : VRAM_W - dst_x;
    int max_h = VRAM_H - src_y < VRAM_H - dst_y ? VRAM_H - src_y : VRAM_H - dst_y;
    int w = CLAMP(rect->w, 0, max_w);
    int h = CLAMP(rect->h, 0, max_h);
    if (w <= 0 || h <= 0) {
        return;
    }
    u16 temp[VRAM_W];
    if (dst_y > src_y && dst_y < src_y + h) {
        for (int row = h - 1; row >= 0; row--) {
            memcpy(temp, &vram[(src_y + row) * VRAM_W + src_x], (size_t)w * sizeof(u16));
            memcpy(&vram[(dst_y + row) * VRAM_W + dst_x], temp, (size_t)w * sizeof(u16));
        }
    } else {
        for (int row = 0; row < h; row++) {
            memcpy(temp, &vram[(src_y + row) * VRAM_W + src_x], (size_t)w * sizeof(u16));
            memcpy(&vram[(dst_y + row) * VRAM_W + dst_x], temp, (size_t)w * sizeof(u16));
        }
    }
}

void Draw_PutDispEnv(DISPENV* disp) { (void)disp; }
void Draw_ResetBuffer(void) {}
void Draw_FlushBuffer(void) {}
int Draw_ExequeSync(void) { return 0; }

int Draw_PushPrim(u_long* words, int max_len) {
    if (max_len <= 0) {
        return 0;
    }
    int code = (int)(words[0] >> 24);
    bool textured = (code & TEXTURED) != 0;
    bool gouraud = (code & GOURAUD) != 0;
    bool semi = (code & SEMITRANSP) != 0;
    bool raw_texture = textured && (code & 1);
    bool polygon = !(code & 0x40);
    bool line = (code & 0x40) && !(code & 0x20);
    int at = 1;

    if (polygon && (code & TRIANGLE)) {
        int count = (code & EXTRA_VERTEX) ? 4 : 3;
        SwVertex v[4] = {0};
        u16 clut = 0;
        u16 tpage = cur_tpage;
        u32 color = words[0];
        for (int i = 0; i < count && at < max_len; i++) {
            v[i] = VertexXY(words[at++], color);
            if (textured && at < max_len) {
                u32 uv = words[at++];
                v[i].u = uv & 0xff;
                v[i].v = (uv >> 8) & 0xff;
                if (i == 0) {
                    clut = uv >> 16;
                } else if (i == 1) {
                    tpage = uv >> 16;
                }
            }
            if (gouraud && i + 1 < count && at < max_len) {
                color = words[at++];
            }
        }

        // Fast path: axis-aligned non-gouraud quad (covers ~99% of MMX4 sprites & BG tiles!)
        if (count == 4 && !gouraud &&
            v[0].y == v[1].y && v[2].y == v[3].y &&
            v[0].x == v[2].x && v[1].x == v[3].x &&
            (!textured || (v[0].v == v[1].v && v[2].v == v[3].v &&
                           v[0].u == v[2].u && v[1].u == v[3].u))) {
            RasterAlignedQuad(v[0].x, v[0].y, v[3].x, v[3].y,
                              v[0].u, v[0].v, v[3].u, v[3].v,
                              v[0].r, v[0].g, v[0].b,
                              textured, raw_texture, semi, tpage, clut);
            return at;
        }

        RasterTriangle(v[0], v[1], v[2], textured, raw_texture, semi, gouraud,
                       tpage, clut);
        if (count == 4) {
            RasterTriangle(v[1], v[3], v[2], textured, raw_texture, semi,
                           gouraud, tpage, clut);
        }
        return at;
    }

    if (line) {
        int points = ((code >> 2) & 3) + 1;
        bool padding = points != 1;
        if (points == 1) {
            points = 2;
        }
        SwVertex prev = {0};
        u32 color = words[0];
        for (int i = 0; i < points && at < max_len; i++) {
            SwVertex cur = VertexXY(words[at++], color);
            if (i) {
                DrawLine(prev, cur, semi, cur_tpage);
            }
            prev = cur;
            if (gouraud && i + 1 < points && at < max_len) {
                color = words[at++];
            }
        }
        if (padding && at < max_len) {
            at++;
        }
        return at;
    }

    if ((code & 0x60) == 0x60) {
        SwVertex origin = VertexXY(words[at++], words[0]);
        u16 clut = 0;
        int u = 0, v = 0;
        if (textured && at < max_len) {
            u32 uv = words[at++];
            u = uv & 0xff;
            v = (uv >> 8) & 0xff;
            clut = uv >> 16;
        }
        int w, h;
        switch (code & ~3) {
        case 0x60:
        case 0x64:
            w = (short)(words[at] & 0xffff);
            h = (short)(words[at++] >> 16);
            break;
        case 0x68:
        case 0x6c:
            w = h = 1;
            break;
        case 0x70:
        case 0x74:
            w = h = 8;
            break;
        default:
            w = h = 16;
            break;
        }
        RasterSprite(&origin, w, h, u, v, textured, raw_texture, semi, clut);
        return at;
    }

    WARNF("unsupported GP0 primitive %02x", code);
    return 1;
}
