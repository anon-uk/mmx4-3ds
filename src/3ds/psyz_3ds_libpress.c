// PlayStation 1 MDEC (libpress) software decoder for Nintendo 3DS.
// Implements DecDCTReset, DecDCTvlc, DecDCTin, DecDCTout, DecDCTinCallback, DecDCToutCallback
// supporting MDEC v2/v3 bitstreams in both 16-bit RGB555 (mode=0) and 24-bit RGB888 (mode=1).
#include <libpress.h>
#include <psyz.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Standard PS1 MDEC zigzag scan order
static const uint8_t mdec_zigzag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63,
};

// Standard PS1 MDEC default luminance/chrominance quantization table
static const uint8_t mdec_iqtab[64] = {
     2, 16, 19, 22, 26, 27, 29, 34,
    16, 16, 22, 24, 27, 29, 34, 37,
    19, 22, 26, 27, 29, 34, 34, 38,
    22, 22, 26, 27, 29, 34, 37, 40,
    22, 26, 27, 29, 32, 35, 40, 48,
    26, 27, 29, 32, 35, 40, 48, 58,
    26, 27, 29, 34, 38, 46, 56, 69,
    27, 29, 35, 38, 46, 56, 69, 83,
};

// Standard PS1 MDEC 8x8 scaled IDCT matrix (14-bit fixed point)
static const int16_t mdec_scale[64] = {
     23170,  23170,  23170,  23170,  23170,  23170,  23170,  23170,
     32138,  27245,  18204,   6392,  -6392, -18204, -27245, -32138,
     30273,  12539, -12539, -30273, -30273, -12539,  12539,  30273,
     27245,  -6392, -32138, -18204,  18204,  32138,   6392, -27245,
     23170, -23170, -23170,  23170,  23170, -23170, -23170,  23170,
     18204, -32138,   6392,  27245, -27245,  -6392,  32138, -18204,
     12539, -30273,  30273, -12539, -12539,  30273, -30273,  12539,
      6392, -18204,  27245, -32138,  32138, -27245,  18204,  -6392,
};

// PS1 MDEC AC Huffman VLC table (MPEG-1 Table B.14, first-bit=1 is EOB)
typedef struct {
    uint16_t code;
    uint8_t bits;
    uint8_t run;
    int8_t level; // magnitude (sign bit follows)
} MdecVlcEntry;

static const MdecVlcEntry mdec_vlc_table[] = {
    // 2-bit
    {0x3, 2, 0, 1},     // 11s -> run=0, level=1 (10 = EOB handled separately)
    // 3-bit
    {0x3, 3, 1, 1},     // 011s
    // 4-bit
    {0x4, 4, 0, 2},     // 0100s
    {0x5, 4, 2, 1},     // 0101s
    // 5-bit
    {0x5, 5, 0, 3},     // 00101s
    {0x6, 5, 4, 1},     // 00110s
    {0x7, 5, 3, 1},     // 00111s
    // 6-bit (000001 = escape handled separately)
    {0x4, 6, 7, 1},
    {0x5, 6, 6, 1},
    {0x6, 6, 1, 2},
    {0x7, 6, 5, 1},
    // 7-bit
    {0x4, 7, 2, 2},
    {0x5, 7, 9, 1},
    {0x6, 7, 0, 4},
    {0x7, 7, 8, 1},
    // 8-bit
    {0x20, 8, 13, 1},
    {0x21, 8, 0, 6},
    {0x22, 8, 12, 1},
    {0x23, 8, 11, 1},
    {0x24, 8, 3, 2},
    {0x25, 8, 1, 3},
    {0x26, 8, 0, 5},
    {0x27, 8, 10, 1},
    // 10-bit
    {0x08, 10, 16, 1},
    {0x09, 10, 5, 2},
    {0x0A, 10, 0, 7},
    {0x0B, 10, 2, 3},
    {0x0C, 10, 1, 4},
    {0x0D, 10, 15, 1},
    {0x0E, 10, 14, 1},
    {0x0F, 10, 4, 2},
    // 12-bit
    {0x10, 12, 0, 11},
    {0x11, 12, 8, 2},
    {0x12, 12, 4, 3},
    {0x13, 12, 0, 10},
    {0x14, 12, 2, 4},
    {0x15, 12, 7, 2},
    {0x16, 12, 21, 1},
    {0x17, 12, 20, 1},
    {0x18, 12, 0, 9},
    {0x19, 12, 19, 1},
    {0x1A, 12, 18, 1},
    {0x1B, 12, 1, 5},
    {0x1C, 12, 3, 3},
    {0x1D, 12, 0, 8},
    {0x1E, 12, 6, 2},
    {0x1F, 12, 17, 1},
    // 13-bit
    {0x10, 13, 10, 2},
    {0x11, 13, 9, 2},
    {0x12, 13, 5, 3},
    {0x13, 13, 3, 4},
    {0x14, 13, 2, 5},
    {0x15, 13, 1, 7},
    {0x16, 13, 1, 6},
    {0x17, 13, 0, 15},
    {0x18, 13, 0, 14},
    {0x19, 13, 0, 13},
    {0x1A, 13, 0, 12},
    {0x1B, 13, 26, 1},
    {0x1C, 13, 25, 1},
    {0x1D, 13, 24, 1},
    {0x1E, 13, 23, 1},
    {0x1F, 13, 22, 1},
    // 14-bit
    {0x10, 14, 0, 31},
    {0x11, 14, 0, 30},
    {0x12, 14, 0, 29},
    {0x13, 14, 0, 28},
    {0x14, 14, 0, 27},
    {0x15, 14, 0, 26},
    {0x16, 14, 0, 25},
    {0x17, 14, 0, 24},
    {0x18, 14, 0, 23},
    {0x19, 14, 0, 22},
    {0x1A, 14, 0, 21},
    {0x1B, 14, 0, 20},
    {0x1C, 14, 0, 19},
    {0x1D, 14, 0, 18},
    {0x1E, 14, 0, 17},
    {0x1F, 14, 0, 16},
    // 15-bit
    {0x10, 15, 0, 40},
    {0x11, 15, 0, 39},
    {0x12, 15, 0, 38},
    {0x13, 15, 0, 37},
    {0x14, 15, 0, 36},
    {0x15, 15, 0, 35},
    {0x16, 15, 0, 34},
    {0x17, 15, 0, 33},
    {0x18, 15, 0, 32},
    {0x19, 15, 1, 14},
    {0x1A, 15, 1, 13},
    {0x1B, 15, 1, 12},
    {0x1C, 15, 1, 11},
    {0x1D, 15, 1, 10},
    {0x1E, 15, 1, 9},
    {0x1F, 15, 1, 8},
    // 16-bit
    {0x10, 16, 1, 18},
    {0x11, 16, 1, 17},
    {0x12, 16, 1, 16},
    {0x13, 16, 1, 15},
    {0x14, 16, 6, 3},
    {0x15, 16, 16, 2},
    {0x16, 16, 15, 2},
    {0x17, 16, 14, 2},
    {0x18, 16, 13, 2},
    {0x19, 16, 12, 2},
    {0x1A, 16, 11, 2},
    {0x1B, 16, 31, 1},
    {0x1C, 16, 30, 1},
    {0x1D, 16, 29, 1},
    {0x1E, 16, 28, 1},
    {0x1F, 16, 27, 1},
};

typedef struct {
    const uint16_t* ptr;
    const uint16_t* end;
    uint32_t bitbuf;
    int bits_left;
} BitReader;

static inline void br_init(BitReader* br, const uint16_t* data, size_t halfwords) {
    br->ptr = data;
    br->end = data + halfwords;
    br->bitbuf = 0;
    br->bits_left = 0;
}

static inline void br_refill(BitReader* br) {
    while (br->bits_left <= 16 && br->ptr < br->end) {
        br->bitbuf |= ((uint32_t)(*br->ptr++)) << (16 - br->bits_left);
        br->bits_left += 16;
    }
}

static inline uint32_t br_peek(BitReader* br, int n) {
    if (br->bits_left < n) {
        br_refill(br);
    }
    return br->bitbuf >> (32 - n);
}

static inline void br_skip(BitReader* br, int n) {
    br->bitbuf <<= n;
    br->bits_left -= n;
}

static inline uint32_t br_read(BitReader* br, int n) {
    uint32_t v = br_peek(br, n);
    br_skip(br, n);
    return v;
}

static int16_t sign_extend10(int v) {
    v &= 0x3FF;
    return (int16_t)((v ^ 0x200) - 0x200);
}

size_t mmx4_3ds_last_str_bytes = 0;
int mmx4_3ds_last_str_blocks = 0;

// Decodes PS1 MDEC v2/v3 VLC bitstream into RLE halfword stream for DecDCTin.
// Output format:
//   out[0] = (total_rle_words << 16) | q_scale
//   followed by 16-bit RLE tokens per block:
//     first token of block = (q_scale << 10) | (dc & 0x3FF)
//     subsequent tokens    = (run << 10) | (ac & 0x3FF)
//     end of block         = 0xFE00
int DecDCTvlc(u_long* bs, u_long* buf) {
    if (!bs || !buf) {
        return 0;
    }
    const uint16_t* src = (const uint16_t*)bs;
    uint16_t rle_words = src[0];
    uint16_t magic = src[1];
    uint16_t q_scale = src[2];
    uint16_t version = src[3];
    (void)rle_words;

    // Header check (magic 0x3800 is standard PS1 MDEC v2/v3)
    if (magic != 0x3800) {
        buf[0] = 0;
        return 0;
    }

    size_t in_halfwords = (mmx4_3ds_last_str_bytes > 8) ? ((mmx4_3ds_last_str_bytes - 8) >> 1) : 32768;
    int max_blocks = (mmx4_3ds_last_str_blocks > 0 && mmx4_3ds_last_str_blocks <= 2400)
                         ? mmx4_3ds_last_str_blocks
                         : 1800;

    BitReader br;
    br_init(&br, src + 4, in_halfwords);

    uint16_t* out = (uint16_t*)(buf + 1);
    // Capcom logo uses 0xB000 bytes (22528 halfwords) per VLC buffer; general FMVs use 0xE000.
    uint16_t* out_limit = out + 22500;
    int prev_dc[3] = {0, 0, 0}; // Cr, Cb, Y for v3 differential DC

    int block_idx = 0;
    while (block_idx < max_blocks && out + 66 < out_limit) {
        br_refill(&br);
        if (br.bits_left < 10) {
            break;
        }

        // Decode DC coefficient
        int16_t dc;
        if (version == 3) {
            int comp = (block_idx % 6);
            int dc_slot = comp == 0 ? 0 : (comp == 1 ? 1 : 2);
            int size = 0;
            uint32_t p = br_peek(&br, 9);
            if (dc_slot == 2) { // Y
                if ((p >> 6) == 4) { size = 0; br_skip(&br, 3); }
                else if ((p >> 7) == 0) { size = 1; br_skip(&br, 2); }
                else if ((p >> 7) == 1) { size = 2; br_skip(&br, 2); }
                else if ((p >> 6) == 5) { size = 3; br_skip(&br, 3); }
                else if ((p >> 6) == 6) { size = 4; br_skip(&br, 3); }
                else if ((p >> 5) == 14) { size = 5; br_skip(&br, 4); }
                else if ((p >> 4) == 30) { size = 6; br_skip(&br, 5); }
                else if ((p >> 3) == 62) { size = 7; br_skip(&br, 6); }
                else if ((p >> 2) == 126) { size = 8; br_skip(&br, 7); }
                else { size = 9; br_skip(&br, 8); }
            } else { // Cr/Cb
                if ((p >> 7) == 0) { size = 0; br_skip(&br, 2); }
                else if ((p >> 7) == 1) { size = 1; br_skip(&br, 2); }
                else if ((p >> 7) == 2) { size = 2; br_skip(&br, 2); }
                else if ((p >> 6) == 6) { size = 3; br_skip(&br, 3); }
                else if ((p >> 5) == 14) { size = 4; br_skip(&br, 4); }
                else if ((p >> 4) == 30) { size = 5; br_skip(&br, 5); }
                else if ((p >> 3) == 62) { size = 6; br_skip(&br, 6); }
                else if ((p >> 2) == 126) { size = 7; br_skip(&br, 7); }
                else if ((p >> 1) == 254) { size = 8; br_skip(&br, 8); }
                else { size = 9; br_skip(&br, 9); }
            }
            int diff = 0;
            if (size > 0) {
                int val = (int)br_read(&br, size);
                if ((val & (1 << (size - 1))) == 0) {
                    val -= (1 << size) - 1;
                }
                diff = val;
            }
            prev_dc[dc_slot] += diff;
            dc = (int16_t)prev_dc[dc_slot];
        } else {
            // Version 2: raw 10-bit signed DC
            dc = sign_extend10((int)br_read(&br, 10));
        }

        *out++ = (uint16_t)(((q_scale & 0x3F) << 10) | (dc & 0x3FF));

        // Decode AC coefficients until EOB (bits '10')
        int k = 1;
        while (k < 64 && out < out_limit) {
            uint32_t bits16 = br_peek(&br, 16);
            if ((bits16 >> 14) == 2) { // '10' = EOB
                br_skip(&br, 2);
                break;
            }
            if ((bits16 >> 10) == 1) { // '000001' = escape (6-bit run + 10-bit signed level)
                br_skip(&br, 6);
                uint32_t run = br_read(&br, 6);
                int16_t lev = sign_extend10((int)br_read(&br, 10));
                *out++ = (uint16_t)(((run & 0x3F) << 10) | (lev & 0x3FF));
                k += (int)run + 1;
                continue;
            }
            bool matched = false;
            for (size_t i = 0; i < sizeof(mdec_vlc_table) / sizeof(mdec_vlc_table[0]); i++) {
                const MdecVlcEntry* e = &mdec_vlc_table[i];
                if ((bits16 >> (16 - e->bits)) == e->code) {
                    br_skip(&br, e->bits);
                    uint32_t sign = br_read(&br, 1);
                    int16_t lev = sign ? (int16_t)(-e->level) : (int16_t)(e->level);
                    *out++ = (uint16_t)(((e->run & 0x3F) << 10) | (lev & 0x3FF));
                    k += (int)e->run + 1;
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                br_skip(&br, 1);
                break;
            }
        }
        *out++ = 0xFE00; // EOB marker
        block_idx++;
    }

    size_t count_halfwords = (size_t)(out - (uint16_t*)(buf + 1));
    buf[0] = (u_long)count_halfwords;
    return 0;
}

static inline int clamp8(int v) {
    return v < 0 ? 0 : (v > 255 ? 255 : v);
}

static void idct_8x8(const int16_t* src, int16_t* dst, int has_ac) {
    if (!has_ac) {
        // DC-only fast path: mdec_scale[0] = 23170 = sqrt(1/8) * 65536, so
        // 2D DC output = src[0] * (1/8) = (src[0] + 4) >> 3.
        int32_t val = (src[0] + 4) >> 3;
        if (val < -128) val = -128;
        if (val > 127) val = 127;
        int16_t v16 = (int16_t)val;
        for (int i = 0; i < 64; i++) {
            dst[i] = v16;
        }
        return;
    }

    int32_t tmp[64];
    // Horizontal pass: mdec_scale is Q16; shift by 13 to keep 3 fractional bits.
    for (int y = 0; y < 8; y++) {
        const int16_t* srow = &src[y * 8];
        int32_t* trow = &tmp[y * 8];
        if ((srow[0] | srow[1] | srow[2] | srow[3] | srow[4] | srow[5] | srow[6] | srow[7]) == 0) {
            trow[0] = trow[1] = trow[2] = trow[3] = 0;
            trow[4] = trow[5] = trow[6] = trow[7] = 0;
            continue;
        }
        for (int x = 0; x < 8; x++) {
            int32_t sum = 0;
            for (int u = 0; u < 8; u++) {
                int16_t c = srow[u];
                if (c) {
                    sum += (int32_t)c * mdec_scale[u * 8 + x];
                }
            }
            trow[x] = sum >> 13;
        }
    }
    // Vertical pass: shift by 19 (13 + 19 = 32 = Q16 * Q16) with rounding.
    for (int x = 0; x < 8; x++) {
        for (int y = 0; y < 8; y++) {
            int32_t sum = 0;
            for (int v = 0; v < 8; v++) {
                int32_t t = tmp[v * 8 + x];
                if (t) {
                    sum += t * mdec_scale[v * 8 + y];
                }
            }
            int32_t val = (sum + (1 << 18)) >> 19;
            if (val < -128) val = -128;
            if (val > 127) val = 127;
            dst[y * 8 + x] = (int16_t)val;
        }
    }
}

static const uint16_t* decode_block(const uint16_t* p, const uint16_t* end, int16_t out[64]) {
    int16_t blk[64];
    memset(blk, 0, sizeof(blk));
    if (p >= end) {
        memset(out, 0, 64 * sizeof(int16_t));
        return p;
    }
    uint16_t first = *p++;
    int q = (first >> 10) & 0x3F;
    int16_t dc = sign_extend10(first & 0x3FF);
    blk[0] = (int16_t)(dc * (q == 0 ? 2 : mdec_iqtab[0]));

    int k = 0;
    int has_ac = 0;
    while (p < end) {
        uint16_t n = *p++;
        if (n == 0xFE00) {
            break;
        }
        k += ((n >> 10) & 0x3F) + 1;
        if (k < 64) {
            int16_t val = sign_extend10(n & 0x3FF);
            int zz = (q == 0) ? k : mdec_zigzag[k];
            int32_t deq;
            if (q == 0) {
                deq = (int32_t)val * 2;
            } else {
                deq = ((int32_t)val * mdec_iqtab[zz] * q + 4) >> 3;
            }
            if (deq < -1024) deq = -1024;
            if (deq > 1023) deq = 1023;
            if (deq != 0) {
                blk[zz] = (int16_t)deq;
                has_ac = 1;
            }
        }
    }
    idct_8x8(blk, out, has_ac);
    return p;
}

// Decoded output byte stream (macroblock columns stored sequentially)
#define MDEC_MAX_OUT_BYTES (320 * 240 * 3)
static uint8_t g_mdec_out[MDEC_MAX_OUT_BYTES];
static size_t g_mdec_out_len = 0;
static size_t g_mdec_out_pos = 0;
static DecDCCb g_out_cb = NULL;
static DecDCCb g_in_cb = NULL;
static int g_in_out_loop = 0;

void DecDCTReset(int mode) {
    (void)mode;
    g_mdec_out_len = 0;
    g_mdec_out_pos = 0;
}

DecDCCb DecDCTinCallback(DecDCCb func) {
    DecDCCb prev = g_in_cb;
    g_in_cb = func;
    return prev;
}

DecDCCb DecDCToutCallback(DecDCCb func) {
    DecDCCb prev = g_out_cb;
    g_out_cb = func;
    return prev;
}

void DecDCTin(u_long* buf, int mode) {
    if (!buf) {
        return;
    }
    size_t n_halfwords = (size_t)buf[0];
    const uint16_t* p = (const uint16_t*)(buf + 1);
    const uint16_t* end = p + n_halfwords;

    g_mdec_out_len = 0;
    g_mdec_out_pos = 0;

    int rgb24 = (mode & 1) != 0;
    size_t mb_bytes = rgb24 ? (16 * 16 * 3) : (16 * 16 * 2);

    while (p < end && g_mdec_out_len + mb_bytes <= MDEC_MAX_OUT_BYTES) {
        int16_t cr[64], cb[64], y0[64], y1[64], y2[64], y3[64];
        p = decode_block(p, end, cr);
        p = decode_block(p, end, cb);
        p = decode_block(p, end, y0);
        p = decode_block(p, end, y1);
        p = decode_block(p, end, y2);
        p = decode_block(p, end, y3);

        uint8_t* dst = g_mdec_out + g_mdec_out_len;
        for (int py = 0; py < 16; py++) {
            for (int px = 0; px < 16; px++) {
                int c_idx = (py >> 1) * 8 + (px >> 1);
                int r_cr = cr[c_idx];
                int b_cb = cb[c_idx];
                int y_idx = (py & 7) * 8 + (px & 7);
                int yv;
                if (py < 8) {
                    yv = (px < 8) ? y0[y_idx] : y1[y_idx];
                } else {
                    yv = (px < 8) ? y2[y_idx] : y3[y_idx];
                }
                int r = clamp8(yv + 128 + ((r_cr * 359) >> 8));
                int g = clamp8(yv + 128 - ((b_cb * 88 + r_cr * 183) >> 8));
                int b = clamp8(yv + 128 + ((b_cb * 454) >> 8));

                if (rgb24) {
                    size_t off = (size_t)(py * 16 + px) * 3;
                    dst[off + 0] = (uint8_t)r;
                    dst[off + 1] = (uint8_t)g;
                    dst[off + 2] = (uint8_t)b;
                } else {
                    uint16_t px15 = (uint16_t)((r >> 3) | ((g >> 3) << 5) | ((b >> 3) << 10));
                    ((uint16_t*)dst)[py * 16 + px] = px15;
                }
            }
        }
        g_mdec_out_len += mb_bytes;
    }

    if (g_in_cb) {
        g_in_cb();
    }
}

static u_long* g_pending_out_buf = NULL;
static int g_pending_out_size = 0;

void DecDCTout(u_long* buf, int size) {
    if (!buf || size <= 0) {
        return;
    }
    // If called re-entrantly from inside g_out_cb, record the next slice and return
    // so the outer loop handles it iteratively without deep recursion.
    if (g_in_out_loop) {
        g_pending_out_buf = buf;
        g_pending_out_size = size;
        return;
    }

    g_in_out_loop = 1;
    u_long* cur_buf = buf;
    int cur_size = size;

    while (cur_buf && cur_size > 0) {
        size_t bytes = (size_t)cur_size * 4;
        if (g_mdec_out_pos + bytes <= g_mdec_out_len) {
            memcpy(cur_buf, g_mdec_out + g_mdec_out_pos, bytes);
            g_mdec_out_pos += bytes;
        } else if (g_mdec_out_pos < g_mdec_out_len) {
            size_t avail = g_mdec_out_len - g_mdec_out_pos;
            memcpy(cur_buf, g_mdec_out + g_mdec_out_pos, avail);
            memset((uint8_t*)cur_buf + avail, 0, bytes - avail);
            g_mdec_out_pos = g_mdec_out_len;
        } else {
            memset(cur_buf, 0, bytes);
        }

        g_pending_out_buf = NULL;
        g_pending_out_size = 0;
        if (g_out_cb) {
            g_out_cb();
        }
        cur_buf = g_pending_out_buf;
        cur_size = g_pending_out_size;
    }
    g_in_out_loop = 0;
}
