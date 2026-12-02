// Nintendo 3DS PS1 GPU rasterizer and Top Screen presentation backend for Psy-Z.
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

// Precomputed 64K LUT: PS1 RGB5551 -> 3DS GSP_RGB565_OES (128KB)
static u16 rgb555_to_rgb565[65536];
static bool lut_initialized = false;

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
static Mmx43dsDisplayMode last_presented_mode = MMX4_3DS_DISPLAY_PIXEL_PERFECT;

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

static inline bool GetCurrentDither(void) {
    if (dither_mode == PSYZ_DITHER_OFF) return false;
    return cur_dither;
}

static void InitColorLut(void) {
    if (lut_initialized) {
        return;
    }
    for (unsigned int i = 0; i < 65536; i++) {
        unsigned int r5 = i & 0x1F;
        unsigned int g5 = (i >> 5) & 0x1F;
        unsigned int b5 = (i >> 10) & 0x1F;
        unsigned int g6 = (g5 << 1) | (g5 >> 4);
        rgb555_to_rgb565[i] = (u16)((r5 << 11) | (g6 << 5) | b5);
    }
    lut_initialized = true;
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
    *out = (u16)((src & 0x7fff) | ((src | (set_mask_bit ? 0x8000 : 0)) & 0x8000));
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

static inline u16 ShadeTexel(u16 texel, int r, int g, int b, bool raw, int x, int y,
                             bool do_dither) {
    if (raw) {
        return texel;
    }
    int tr = texel & 31;
    int tg = (texel >> 5) & 31;
    int tb = (texel >> 10) & 31;
    if (do_dither) {
        int d = dither_table[y & 3][x & 3];
        tr = Clamp5((CLAMP((tr * r) >> 4, 0, 255) + d) >> 3);
        tg = Clamp5((CLAMP((tg * g) >> 4, 0, 255) + d) >> 3);
        tb = Clamp5((CLAMP((tb * b) >> 4, 0, 255) + d) >> 3);
    } else {
        tr = CLAMP((tr * r) >> 7, 0, 31);
        tg = CLAMP((tg * g) >> 7, 0, 31);
        tb = CLAMP((tb * b) >> 7, 0, 31);
    }
    return PackColor(tr, tg, tb, (texel & 0x8000) != 0);
}

static inline int64_t Edge(const SwVertex* a, const SwVertex* b, int px2, int py2) {
    return (int64_t)(px2 - a->x * 2) * (b->y - a->y) -
           (int64_t)(py2 - a->y * 2) * (b->x - a->x);
}

static inline bool IsTopLeft(const SwVertex* a, const SwVertex* b) {
    int dy = b->y - a->y;
    int dx = b->x - a->x;
    return dy < 0 || (dy == 0 && dx > 0);
}

static void RasterTriangle(SwVertex a, SwVertex b, SwVertex c, bool textured,
                           bool raw_texture, bool semi, bool gouraud, u16 tpage,
                           u16 clut) {
    int64_t area = (int64_t)(b.x - a.x) * (c.y - a.y) -
                   (int64_t)(b.y - a.y) * (c.x - a.x);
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
    int64_t denom = area * 2;
    bool tl_bc = IsTopLeft(&b, &c);
    bool tl_ca = IsTopLeft(&c, &a);
    bool tl_ab = IsTopLeft(&a, &b);
    bool do_dither = GetCurrentDither();

    // Incremental edge steps (dEdge/dx = 2*(y1-y0), dEdge/dy = -2*(x1-x0))
    int64_t step_xa = (int64_t)2 * (c.y - b.y);
    int64_t step_xb = (int64_t)2 * (a.y - c.y);
    int64_t step_xc = (int64_t)2 * (b.y - a.y);
    int64_t step_ya = (int64_t)-2 * (c.x - b.x);
    int64_t step_yb = (int64_t)-2 * (a.x - c.x);
    int64_t step_yc = (int64_t)-2 * (b.x - a.x);

    int64_t row_wa = Edge(&b, &c, min_x * 2, min_y * 2);
    int64_t row_wb = Edge(&c, &a, min_x * 2, min_y * 2);
    int64_t row_wc = Edge(&a, &b, min_x * 2, min_y * 2);

    u16 flat_untex_color = 0;
    if (!textured && !gouraud) {
        flat_untex_color = PackColor(a.r >> 3, a.g >> 3, a.b >> 3, false);
    }

    for (int y = min_y; y <= max_y; y++) {
        int64_t wa = row_wa;
        int64_t wb = row_wb;
        int64_t wc = row_wc;
        u16* row_out = &vram[y * VRAM_W];

        for (int x = min_x; x <= max_x; x++) {
            if (!(wa > 0 || (wa == 0 && !tl_bc) ||
                  wb > 0 || (wb == 0 && !tl_ca) ||
                  wc > 0 || (wc == 0 && !tl_ab))) {
                int64_t pwa = -wa;
                int64_t pwb = -wb;
                int64_t pwc = -wc;

                u16 color;
                bool blend = semi;
                if (textured) {
                    int u = (int)((pwa * a.u + pwb * b.u + pwc * c.u) / denom);
                    int v = (int)((pwa * a.v + pwb * b.v + pwc * c.v) / denom);
                    u16 texel = SampleTexture(u, v, tpage, clut);
                    if (texel != 0) {
                        blend = semi && (texel & 0x8000);
                        int r = gouraud ? (int)((pwa * a.r + pwb * b.r + pwc * c.r) / denom) : a.r;
                        int g = gouraud ? (int)((pwa * a.g + pwb * b.g + pwc * c.g) / denom) : a.g;
                        int bl = gouraud ? (int)((pwa * a.b + pwb * b.b + pwc * c.b) / denom) : a.b;
                        color = ShadeTexel(texel, r, g, bl, raw_texture, x, y,
                                           do_dither && !raw_texture);
                        WritePixelUnchecked(&row_out[x], color, blend, abr);
                    }
                } else if (!gouraud) {
                    WritePixelUnchecked(&row_out[x], flat_untex_color, blend, abr);
                } else {
                    int r = (int)((pwa * a.r + pwb * b.r + pwc * c.r) / denom);
                    int g = (int)((pwa * a.g + pwb * b.g + pwc * c.g) / denom);
                    int bl = (int)((pwa * a.b + pwb * b.b + pwc * c.b) / denom);
                    int d = do_dither ? dither_table[y & 3][x & 3] : 0;
                    color = PackColor((r + d) >> 3, (g + d) >> 3, (bl + d) >> 3, false);
                    WritePixelUnchecked(&row_out[x], color, blend, abr);
                }
            }
            wa += step_xa;
            wb += step_xb;
            wc += step_xc;
        }
        row_wa += step_ya;
        row_wb += step_yb;
        row_wc += step_yc;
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
    if (!dx && !dy) {
        WritePixel(a.x, a.y, PackColor(a.r >> 3, a.g >> 3, a.b >> 3, false),
                   semi, (tpage >> 5) & 3);
        return;
    }
    int ox, oy, ex, ey;
    if (dx >= dy) {
        ox = 0; oy = 1;
        ex = b.x >= a.x ? 1 : -1; ey = 0;
    } else {
        ox = 1; oy = 0;
        ex = 0; ey = b.y >= a.y ? 1 : -1;
    }
    SwVertex q0 = a, q1 = b, q2 = b, q3 = a;
    q1.x += ex; q1.y += ey;
    q2.x += ex + ox; q2.y += ey + oy;
    q3.x += ox; q3.y += oy;
    RasterTriangle(q0, q1, q2, false, false, semi, true, tpage, 0);
    RasterTriangle(q0, q2, q3, false, false, semi, true, tpage, 0);
}

static void RasterSprite(const SwVertex* origin, int w, int h, int u, int v,
                         bool textured, bool raw_texture, bool semi, u16 clut) {
    if (w <= 0 || h <= 0) {
        return;
    }
    int clip_x0 = draw_area_start.x > 0 ? draw_area_start.x : 0;
    int clip_y0 = draw_area_start.y > 0 ? draw_area_start.y : 0;
    int clip_x1 = draw_area_end.x < VRAM_W - 1 ? draw_area_end.x : VRAM_W - 1;
    int clip_y1 = draw_area_end.y < VRAM_H - 1 ? draw_area_end.y : VRAM_H - 1;

    int x0 = origin->x;
    int y0 = origin->y;
    int x1 = x0 + w - 1;
    int y1 = y0 + h - 1;

    if (x1 < clip_x0 || x0 > clip_x1 || y1 < clip_y0 || y0 > clip_y1) {
        return;
    }

    int start_px = x0 < clip_x0 ? (clip_x0 - x0) : 0;
    int end_px   = x1 > clip_x1 ? (clip_x1 - x0 + 1) : w;
    int start_py = y0 < clip_y0 ? (clip_y0 - y0) : 0;
    int end_py   = y1 > clip_y1 ? (clip_y1 - y0 + 1) : h;

    int abr = (cur_tpage >> 5) & 3;
    u16 mask_or = set_mask_bit ? 0x8000 : 0;

    if (!textured) {
        u16 color = PackColor(origin->r >> 3, origin->g >> 3, origin->b >> 3, false);
        if (!semi && !preserve_masked) {
            u16 out_c = color | mask_or;
            for (int py = start_py; py < end_py; py++) {
                u16* row = &vram[(y0 + py) * VRAM_W + x0];
                for (int px = start_px; px < end_px; px++) {
                    row[px] = out_c;
                }
            }
        } else {
            for (int py = start_py; py < end_py; py++) {
                u16* row = &vram[(y0 + py) * VRAM_W + x0];
                for (int px = start_px; px < end_px; px++) {
                    WritePixelUnchecked(&row[px], color, semi, abr);
                }
            }
        }
        return;
    }

    // Fast path for Mega Man X4's most common primitive: opaque raw-texture sprites/tiles.
    if (raw_texture && !semi && !preserve_masked &&
        twin_and_x == 0xff && twin_and_y == 0xff && twin_or_x == 0 && twin_or_y == 0) {
        int tx = (cur_tpage & 0xf) * 64;
        int ty_base = ((cur_tpage >> 4) & 1) * 256;
        int depth = (cur_tpage >> 7) & 3;
        int clut_x = (clut & 0x3f) * 16;
        const u16* clut_row = &vram[((clut >> 6) & 511) * VRAM_W];

        if (depth == 0) {
            // 4bpp paletted
            for (int py = start_py; py < end_py; py++) {
                int tv = (v + py) & 0xff;
                const u16* tex_row = &vram[((ty_base + tv) & 511) * VRAM_W];
                u16* out_row = &vram[(y0 + py) * VRAM_W + x0];
                for (int px = start_px; px < end_px; px++) {
                    int tu = (u + px) & 0xff;
                    u16 packed = tex_row[(tx + (tu >> 2)) & 1023];
                    int index = (packed >> ((tu & 3) * 4)) & 15;
                    u16 texel = clut_row[(clut_x + index) & 1023];
                    if (texel != 0) {
                        out_row[px] = texel | mask_or;
                    }
                }
            }
            return;
        }
        if (depth == 1) {
            // 8bpp paletted
            for (int py = start_py; py < end_py; py++) {
                int tv = (v + py) & 0xff;
                const u16* tex_row = &vram[((ty_base + tv) & 511) * VRAM_W];
                u16* out_row = &vram[(y0 + py) * VRAM_W + x0];
                for (int px = start_px; px < end_px; px++) {
                    int tu = (u + px) & 0xff;
                    u16 packed = tex_row[(tx + (tu >> 1)) & 1023];
                    int index = (packed >> ((tu & 1) * 8)) & 255;
                    u16 texel = clut_row[(clut_x + index) & 1023];
                    if (texel != 0) {
                        out_row[px] = texel | mask_or;
                    }
                }
            }
            return;
        }
    }

    // General textured sprite path (handles shading, semi-transparency, texture window, mask).
    for (int py = start_py; py < end_py; py++) {
        int y = y0 + py;
        u16* out_row = &vram[y * VRAM_W + x0];
        for (int px = start_px; px < end_px; px++) {
            u16 texel = SampleTexture(u + px, v + py, cur_tpage, clut);
            if (texel == 0) {
                continue;
            }
            bool blend = semi && (texel & 0x8000);
            u16 color = ShadeTexel(texel, origin->r, origin->g, origin->b,
                                   raw_texture, x0 + px, y, false);
            WritePixelUnchecked(&out_row[px], color, blend, abr);
        }
    }
}

static void PresentTopScreen(void) {
    uint16_t* fb = ctr_hal_get_top_fb();
    if (!fb) {
        return;
    }

    if (!disp_on) {
        memset(fb, 0, TOP_SCREEN_W * TOP_SCREEN_H * sizeof(uint16_t));
        ctr_hal_present_frame();
        return;
    }

    int sx = display_area.x;
    int sy = display_area.y;
    int sw = display_size.x > 0 ? display_size.x : 320;
    int sh = display_size.y > 0 ? display_size.y : 240;

    Mmx43dsDisplayMode mode = mmx4_3ds_display_mode;
    if (mode != last_presented_mode) {
        memset(fb, 0, TOP_SCREEN_W * TOP_SCREEN_H * sizeof(uint16_t));
        last_presented_mode = mode;
    }

    if (mode == MMX4_3DS_DISPLAY_PIXEL_PERFECT && sw <= TOP_SCREEN_W && sh <= TOP_SCREEN_H) {
        int x_off = (TOP_SCREEN_W - sw) / 2;
        int y_off = (TOP_SCREEN_H - sh) / 2;

        // Clear left and right pillarbox columns when needed.
        if (x_off > 0) {
            memset(fb, 0, (size_t)x_off * TOP_SCREEN_H * sizeof(uint16_t));
            memset(fb + (x_off + sw) * TOP_SCREEN_H, 0,
                   (size_t)(TOP_SCREEN_W - (x_off + sw)) * TOP_SCREEN_H * sizeof(uint16_t));
        }

        // Write rotated 90 deg CCW column-major: pixel (dst_x, dst_y) -> fb[dst_x * 240 + (239 - dst_y)].
        for (int x = 0; x < sw; x++) {
            int vx = sx + x;
            uint16_t* col = fb + (x_off + x) * TOP_SCREEN_H + (TOP_SCREEN_H - 1 - y_off);
            if ((unsigned)vx < VRAM_W) {
                for (int y = 0; y < sh; y++) {
                    int vy = sy + y;
                    u16 p = ((unsigned)vy < VRAM_H) ? vram[vy * VRAM_W + vx] : 0;
                    *col-- = rgb555_to_rgb565[p];
                }
            } else {
                for (int y = 0; y < sh; y++) {
                    *col-- = 0;
                }
            }
        }
    } else {
        // Stretched / scaled to full 400x240 top screen.
        int x_map[TOP_SCREEN_W];
        int y_map[TOP_SCREEN_H];
        for (int x = 0; x < TOP_SCREEN_W; x++) {
            x_map[x] = sx + (x * sw) / TOP_SCREEN_W;
        }
        for (int y = 0; y < TOP_SCREEN_H; y++) {
            y_map[y] = sy + (y * sh) / TOP_SCREEN_H;
        }
        for (int x = 0; x < TOP_SCREEN_W; x++) {
            int vx = x_map[x];
            uint16_t* col = fb + x * TOP_SCREEN_H + (TOP_SCREEN_H - 1);
            if ((unsigned)vx < VRAM_W) {
                for (int y = 0; y < TOP_SCREEN_H; y++) {
                    int vy = y_map[y];
                    u16 p = ((unsigned)vy < VRAM_H) ? vram[vy * VRAM_W + vx] : 0;
                    *col-- = rgb555_to_rgb565[p];
                }
            } else {
                for (int y = 0; y < TOP_SCREEN_H; y++) {
                    *col-- = 0;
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
    InitColorLut();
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
        if (dt >= 500) {
            mmx4_3ds_current_fps = (float)fps_frame_count * 1000.0f / (float)dt;
            fps_frame_count = 0;
            fps_window_start_ms = now;
            mmx4_3ds_hud_update();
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
        for (int y = y0; y < y1; y++) {
            u16* row = &vram[y * VRAM_W];
            for (int x = x0; x < x1; x++) {
                row[x] = color;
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
