#include <psyz.h>
#include <libetc.h>
#include <libcd.h>
#include <psyz/disc.h>
#include <psyz/log.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <limits.h>
#include "internal.h"
#include "../../decomp/src/libspu/libspu_private.h"

#define SECTOR_SIZE PSYZ_DISC_SECTOR_SIZE

// https://www.problemkaputt.de/psx-spx.htm#cdromcontrollerioports
typedef struct {
    u_char cd_src_l_dst_l;  // volume for CD(L) -> SPU (L)
    u_char cd_src_l_dst_r;  // volume for CD(L) -> SPU (R)
    u_char cd_src_r_dst_l;  // volume for CD(R) -> SPU (L)
    u_char cd_src_r_dst_r;  // volume for CD(R) -> SPU (R)
    u_char adpcm_mute;      // 0=Normal, 1=Mute
    u_char is_stereo;       // 0=Mono, 1=Stereo
    u_char sample_rate;     // 0=37800Hz, 1=18900Hz
    u_char bits_per_sample; // 0=4bit, 1=8bit
    u_char emphasis;        // 0=Off, 1=Emphasis
} CdContext;

// The loaded disc image
static PsyzDisc* g_disc;

char* CD_comstr[] = {
    "CdlSync",    "CdlNop",
    "CdlSetloc",  "CdlPlay",
    "CdlForward", "CdlBackward",
    "CdlReadN",   "CdlStandby",
    "CdlStop",    "CdlPause",
    "CdlReset",   "CdlMute",
    "CdlDemute",  "CdlSetfilter",
    "CdlSetmode", "CdlGetparam",
    "CdlGetlocL", "CdlGetlocP",
    "?",          "CdlGetTN",
    "CdlGetTD",   "CdlSeekL",
    "CdlSeekP",   "?",
    "?",          "?",
    "?",          "CdlReadS",
    "?",          "?",
    "?",          "?",
};
char* CD_intstr[] = {
    "NoIntr",  "DataReady", "Complete", "Acknowledge",
    "DataEnd", "DiskError", "?",        "?",
};

CdlCB CD_cbsync = NULL;
CdlCB CD_cbready = NULL;
int CD_cbread = 0;
int CD_debug = 0;
int CD_status = 0;
int CD_status1 = 0;
int CD_nopen = 0;
CdlLOC CD_pos = {2, 0, 0, 0};
u_char CD_mode = 0;
u_char CD_com = 0;
int DS_active = 0;
static CdContext ctx;

int CD_cw(u8 com, u8* param, u_char* result, s32 arg3);
int CD_sync(int mode, u_char* result);

static void ADPMUTE(int mute) {
    // 0x1F801800 = 3
    ctx.adpcm_mute = mute != 0; // 0x1F801803 = mute & 1
}

static int enable_passthrough = 1;
static void CHNGATV() {
    // 0x1F801800 = 3
    // 0x1F801803 = 0x20

    // enabling passthrough avoid the transformation of the CD pulled samples
    // to be re-mixed with different volume values, leading an increase of
    // performance on weak/embedded targets.
    //
    // PS1 defaults CD_vol as 127,0,127,0 - if detected, enable passthrough.
    //
    // Volume mix algo on PsyZ is (sample * volume) / 128, meaning 128,0,128,0
    // would also return 1:1 samples - enable passthrough here too.
    //
    // volume at 127 and 128 would theoretically generate sound at different
    // levels of volume, but no normal human would ever notice such difference.
    enable_passthrough =
        (ctx.cd_src_l_dst_l == 127 || ctx.cd_src_l_dst_l == 128) &&
        (ctx.cd_src_r_dst_r == 127 || ctx.cd_src_r_dst_r == 128) &&
        ctx.cd_src_l_dst_r == 0 && ctx.cd_src_r_dst_l == 0;
}

static short clamp16(int v) {
    if (v < -32768)
        return -32768;
    if (v > 32767)
        return 32767;
    return (short)v;
}

// Number of bytes CD_cw writes for the short status-style responses.
#define CD_STATUS_RESULT_LEN 4

// Cached last-command response, exposed via CD_sync().
static u_char last_result[8];
static size_t last_result_len = 0;
static int last_intr = CdlComplete;

// `result` points at a caller-owned buffer sized for its own command, which is
// usually shorter than last_result, so only `len` bytes may be touched.
static void cache_last_result(const u_char* result, size_t len, int intr) {
    if (len > sizeof(last_result)) {
        len = sizeof(last_result);
    }
    memset(last_result, 0, sizeof(last_result));
    memcpy(last_result, result, len);
    last_result_len = len;
    last_intr = intr;
}

static int is_disk_loaded = 0;
static u_char data_sector[SECTOR_SIZE];
static int data_read_active = 0;
static int data_sector_valid = 0;
static int data_sector_number = 0;
static int data_getsector_count = 0;

// Absolute sector of the disc lead-out, used by CdlGetTD with param = 0x00.
static int lead_out_sector(void) { return Psyz_DiscLeadOut(g_disc); }

// 1 = disc lid is open, 0 = lid closed
static int shell_is_open = 0;
void Psyz_CdShellOpen(int is_open) {
    shell_is_open = is_open ? 1 : 0;
    if (shell_is_open) {
        CD_status |= CdlStatShellOpen;
        CD_status &= ~CdlStatStandby;
    } else {
        CD_status &= ~CdlStatShellOpen;
        CD_status |= CdlStatStandby;
    }
}

static void close_track_file(void);

int Psyz_CdSetDiskPath(const char* diskPath) {
    Psyz_AudioLock();
    close_track_file();
    is_disk_loaded = 0;
    Psyz_DiscClose(g_disc);
    g_disc = NULL;
    Psyz_AudioUnlock();
    if (!diskPath) {
        DEBUGF("Disk path unset");
        return 0;
    }
    PsyzDisc* disc = Psyz_DiscOpen(diskPath);
    if (!disc) {
        ERRORF("cannot load disc image: %s", Psyz_DiscLastError());
        return -1;
    }
    Psyz_AudioLock();
    g_disc = disc;
    Psyz_AudioUnlock();
    is_disk_loaded = 1;
    DEBUGF("Disk path set: %s", diskPath);
    return 0;
}

static PsyzCdReadCB disk_read_cb = NULL;
void Psyz_CdSetReadCB(PsyzCdReadCB cb) { disk_read_cb = cb; }

static PsyzCdSectorCB sector_overlay = NULL;
void Psyz_CdSetSectorOverlay(PsyzCdSectorCB cb) {
    Psyz_AudioLock();
    sector_overlay = cb;
    Psyz_AudioUnlock();
}

// One raw sector from the overlay, else from the disc image.
static int read_any_sector(int sector, u_char* out) {
    if (sector_overlay && sector_overlay(sector, out) == 0) {
        return 0;
    }
    return Psyz_DiscReadSector(g_disc, sector, out);
}

#define N_CHANNELS 2
#define SAMPLE_SIZE sizeof(short)
#define BUFFER_SECTORS 8 // Read 8 sectors at a time
#define CD_BUF_FRAMES                                                          \
    (SECTOR_SIZE * BUFFER_SECTORS / (N_CHANNELS * SAMPLE_SIZE))
// Next sector of the CD-DA or XA stream, or -1 when no stream is open.
static int stream_sector = -1;

static void close_track_file(void) { stream_sector = -1; }

// Reads the next stream sector; returns 0 at the end of the disc.
static int read_stream_sector(u_char* out) {
    if (stream_sector < 0 || read_any_sector(stream_sector, out) != 0) {
        return 0;
    }
    stream_sector++;
    return 1;
}
static s16 cd_buf[CD_BUF_FRAMES * N_CHANNELS];
static size_t cd_buf_pos = 0;   // current read position (in frames)
static size_t cd_buf_count = 0; // number of valid frames in buffer
static int is_playing = 0; // pause or unpause seeking through the CD stream
static int is_muted = 0;   // return empty samples while CD keeps streaming

// CD audio pull callback — called by SPU when its internal ring buffer
// runs low. Fills `buf` with up to `max_frames` interleaved stereo frames.
// One mutex lock per batch rather than per frame.
static size_t cdda_pull_samples(short* buf, size_t max_frames) {
    size_t written = 0;
    int hit_eof = 0;
    Psyz_AudioLock();
    if (!is_playing || stream_sector < 0) {
        goto end;
    }
    while (written < max_frames) {
        // Refill file read buffer if consumed
        if (cd_buf_pos >= cd_buf_count) {
            size_t nRead = 0;
            while (nRead < sizeof(cd_buf) &&
                   read_stream_sector((u_char*)cd_buf + nRead)) {
                nRead += SECTOR_SIZE;
            }
            if (nRead > 0) {
                cd_buf_count = (int)(nRead / (N_CHANNELS * SAMPLE_SIZE));
                cd_buf_pos = 0;
            } else {
                DEBUGF("cd audio playback reached end of file");
                is_playing = 0;
                hit_eof = 1;
                break;
            }
        }
        // Copy as many frames as possible from file buffer to output
        const size_t avail = cd_buf_count - cd_buf_pos;
        const size_t want = max_frames - written;
        const size_t n = avail < want ? avail : want;
        if (is_muted) {
            memset(&buf[written * 2], 0, n * N_CHANNELS * SAMPLE_SIZE);
        } else {
            memcpy(&buf[written * 2], &cd_buf[cd_buf_pos * 2],
                   n * N_CHANNELS * SAMPLE_SIZE);
        }
        cd_buf_pos += n;
        written += n;
    }
end:
    Psyz_AudioUnlock();
    if (hit_eof && CD_cbready) {
        CD_cbready(CdlDataEnd, NULL);
    }
    return written;
}

#define XA_DECODED_MAX_FRAMES 4032            // 18 blocks * 4 sub * 28 samples
#define XA_STEP_Q16 ((37800u << 16) / 44100u) // 56173

static struct {
    short decoded[XA_DECODED_MAX_FRAMES * 2];
    int active;
    unsigned char filter_file;
    unsigned char filter_channel;
    int decoded_count;
    int decoded_pos;
    int hist_l_old, hist_l_older;
    int hist_r_old, hist_r_older;
    // Hermite ring: index [0]=oldest .. [3]=newest per channel
    short rh_l[4], rh_r[4];
    unsigned int phase; // 16.16 fractional position into the input stream
    int cur_abs_sector; // absolute last sector used, for CdlGetlocL
} xa;

static void xa_reset_stream(void) {
    xa.decoded_count = 0;
    xa.decoded_pos = 0;
    xa.hist_l_old = xa.hist_l_older = 0;
    xa.hist_r_old = xa.hist_r_older = 0;
    memset(xa.rh_l, 0, sizeof(xa.rh_l));
    memset(xa.rh_r, 0, sizeof(xa.rh_r));
    xa.phase = 0;
}

static int xa_sector_matches(unsigned char file, unsigned char channel) {
    if (!(CD_mode & CdlModeSF)) {
        return 1;
    }
    return file == xa.filter_file && channel == xa.filter_channel;
}

static int s4(int n) { return (n & 0x8) ? (n - 0x10) : n; }

static const int xa_pos[4] = {0, 60, 115, 98};
static const int xa_neg[4] = {0, 0, -52, -55};
// Decode 28 samples for one (block, nibble) pair into `dst` (stride=2 stereo
// or stride=1 mono). Returns updated old/older via pointers.
static void xa_decode_28(const unsigned char* blk, int sub, int nibble,
                         short* dst, int stride, int* prev, int* prev2) {
    const unsigned char hdr = blk[4 + sub * 2 + nibble];
    const int shift_in = hdr & 0x0F;
    const int shift = (shift_in > 12) ? 9 : (12 - shift_in);
    const int filter = (hdr & 0x30) >> 4; // 0..3
    const int f0 = xa_pos[filter];
    const int f1 = xa_neg[filter];
    for (int j = 0; j < 28; j++) {
        const unsigned char byte = blk[16 + sub + j * 4];
        const int t = s4((byte >> (nibble * 4)) & 0x0F);
        const int s = (t << shift) + (((*prev) * f0 + (*prev2) * f1 + 32) / 64);
        dst[j * stride] = clamp16(s);
        *prev2 = *prev;
        *prev = s;
    }
}

// Decode a Form2 user-data area (0x914 = 2324 bytes) of 4-bit stereo XA.
// Writes interleaved L,R s16 frames into xa.decoded; returns frame count.
static int xa_decode_user_stereo_4bit(const unsigned char* user) {
    int frame = 0;
    for (int i = 0; i < 18; i++) {
        const unsigned char* block = user + i * 128;
        for (int sub = 0; sub < 4; sub++) {
            xa_decode_28(block, sub, 0, &xa.decoded[(frame) * 2 + 0], 2,
                         &xa.hist_l_old, &xa.hist_l_older);
            xa_decode_28(block, sub, 1, &xa.decoded[(frame) * 2 + 1], 2,
                         &xa.hist_r_old, &xa.hist_r_older);
            frame += 28;
        }
    }
    return frame;
}

// Decode a Form2 user-data area of 4-bit mono XA: both nibble passes write
// to the same mono buffer; we duplicate to L and R for output.
static int xa_decode_user_mono_4bit(const unsigned char* user) {
    short mono[XA_DECODED_MAX_FRAMES];
    int frame = 0;
    for (int i = 0; i < 18; i++) {
        const unsigned char* block = user + i * 128;
        for (int sub = 0; sub < 4; sub++) {
            xa_decode_28(block, sub, 0, &mono[frame], 1, &xa.hist_l_old,
                         &xa.hist_l_older);
            frame += 28;
            xa_decode_28(block, sub, 1, &mono[frame], 1, &xa.hist_l_old,
                         &xa.hist_l_older);
            frame += 28;
        }
    }
    for (int i = 0; i < frame; i++) {
        xa.decoded[i * 2 + 0] = mono[i];
        xa.decoded[i * 2 + 1] = mono[i];
    }
    return frame;
}

static int xa_read_and_decode_sector(void) {
    unsigned char sector[SECTOR_SIZE];
    while (1) {
        if (!read_stream_sector(sector)) {
            return 0; // end of disc or read error
        }
        xa.cur_abs_sector++;
        const unsigned char file = sector[0x10];
        const unsigned char channel = sector[0x11];
        const unsigned char submode = sector[0x12];
        const unsigned char ci = sector[0x13];
        if ((submode & 0x44) != 0x44) {
            continue; // data sector, skip from XA stream
        }
        if (!xa_sector_matches(file, channel)) {
            continue;
        }
        const unsigned char* user = &sector[0x18];
        int stereo = (ci & 0x03) == 1;
        int rate18900 = (ci & 0x04) != 0;
        int bits8 = (ci & 0x30) != 0;
        if (rate18900 || bits8) {
            LOG_ONCE(
                "XA: 18900Hz or 8-bit not supported, decoding as 4bit/37800");
        }
        if (stereo) {
            xa.decoded_count = xa_decode_user_stereo_4bit(user);
        } else {
            xa.decoded_count = xa_decode_user_mono_4bit(user);
        }
        xa.decoded_pos = 0;
        return 1;
    }
}

// Pull next 37800 Hz stereo input frame into the Hermite ring buffers.
// Returns 1 on success, 0 if stream ended.
static int xa_advance_input(void) {
    if (xa.decoded_pos >= xa.decoded_count) {
        if (!xa_read_and_decode_sector()) {
            return 0;
        }
    }
    short l = xa.decoded[xa.decoded_pos * 2 + 0];
    short r = xa.decoded[xa.decoded_pos * 2 + 1];
    xa.decoded_pos++;
    xa.rh_l[0] = xa.rh_l[1];
    xa.rh_l[1] = xa.rh_l[2];
    xa.rh_l[2] = xa.rh_l[3];
    xa.rh_l[3] = l;
    xa.rh_r[0] = xa.rh_r[1];
    xa.rh_r[1] = xa.rh_r[2];
    xa.rh_r[2] = xa.rh_r[3];
    xa.rh_r[3] = r;
    return 1;
}

// 4-point Hermite (Catmull-Rom-like) at fractional position frac in [0,1).
// frac is given as Q1.16 (only low 16 bits used).
// TODO !!! slown down considerably on hardware without float processing unit
static short hermite4(
    short ym1, short y0, short y1, short y2, unsigned int frac_q16) {
    // Use floating math here for correctness; this is run-once per output
    // sample and is still very cheap. Embedded targets get clean output.
    float x = (float)(frac_q16 & 0xFFFF) / 65536.0f;
    float c0 = (float)y0;
    float c1 = 0.5f * (float)(y1 - ym1);
    float c2 =
        (float)ym1 - 2.5f * (float)y0 + 2.0f * (float)y1 - 0.5f * (float)y2;
    float c3 = 0.5f * (float)(y2 - ym1) + 1.5f * (float)(y0 - y1);
    float v = ((c3 * x + c2) * x + c1) * x + c0;
    int iv = (int)(v + (v >= 0 ? 0.5f : -0.5f));
    return clamp16(iv);
}

static size_t xa_pull_samples(short* buf, size_t max_frames) {
    size_t written = 0;
    int hit_eof = 0;
    Psyz_AudioLock();
    if (!is_playing || stream_sector < 0 || !xa.active) {
        goto end;
    }
    // Prime Hermite ring on first call so we have y0..y2 valid.
    while (xa.rh_l[3] == 0 && xa.rh_l[2] == 0 && xa.rh_l[1] == 0 &&
           xa.decoded_pos == 0 && xa.decoded_count == 0) {
        if (!xa_advance_input()) {
            hit_eof = 1;
            goto end;
        }
        if (xa.decoded_count > 0)
            break;
    }
    while (written < max_frames) {
        // Advance input as many times as needed to get phase < 1.0.
        while (xa.phase >= 0x10000) {
            if (!xa_advance_input()) {
                hit_eof = 1;
                goto end;
            }
            xa.phase -= 0x10000;
        }
        if (is_muted) {
            buf[written * 2 + 0] = 0;
            buf[written * 2 + 1] = 0;
        } else {
            buf[written * 2 + 0] = hermite4(
                xa.rh_l[0], xa.rh_l[1], xa.rh_l[2], xa.rh_l[3], xa.phase);
            buf[written * 2 + 1] = hermite4(
                xa.rh_r[0], xa.rh_r[1], xa.rh_r[2], xa.rh_r[3], xa.phase);
        }
        xa.phase += XA_STEP_Q16;
        written++;
    }
end:
    if (hit_eof) {
        is_playing = 0;
        xa.active = 0;
    }
    Psyz_AudioUnlock();
    if (hit_eof && CD_cbready) {
        CD_cbready(CdlDataEnd, NULL);
    }
    return written;
}

static PsyzCdAudioOverrideCB audio_override_cb = NULL;
void Psyz_CdSetAudioOverride(PsyzCdAudioOverrideCB cb) {
    Psyz_AudioLock();
    audio_override_cb = cb;
    Psyz_AudioUnlock();
}

size_t Psyz_CdPullSamples(short* out, size_t num_frames) {
    size_t read_frames;
    long override_frames;
    if (CD_mode & CdlModeDA) {
        read_frames = cdda_pull_samples(out, num_frames);
    } else if (CD_mode & CdlModeRT) {
        read_frames = xa_pull_samples(out, num_frames);
    } else {
        read_frames = 0;
    }
    if (audio_override_cb) {
        override_frames = audio_override_cb(out, num_frames);
        if (override_frames >= 0) {
            read_frames = (size_t)override_frames;
        }
    }
    if (!enable_passthrough) {
        for (size_t i = 0; i < read_frames; i++) {
            int l = out[i * 2 + 0];
            int r = out[i * 2 + 1];
            int l_out = (l * ctx.cd_src_l_dst_l + r * ctx.cd_src_r_dst_l) >> 7;
            int r_out = (l * ctx.cd_src_l_dst_r + r * ctx.cd_src_r_dst_r) >> 7;
            out[i * 2 + 0] = clamp16(l_out);
            out[i * 2 + 1] = clamp16(r_out);
        }
    }
    return read_frames;
}

// Start the CD-DA/XA stream at the absolute sector encoded in CD_pos.
// Returns 0 on success, -1 on failure.
static int open_track_at_cd_pos(void) {
    int sector = CdPosToInt(&CD_pos);
    u_char probe[SECTOR_SIZE];
    if (!Psyz_DiscFindTrack(g_disc, sector) &&
        !(sector_overlay && sector_overlay(sector, probe) == 0)) {
        WARNF("no track found for sector %d", sector);
        return -1;
    }
    stream_sector = sector;
    DEBUGF("stream opened at sector %d", sector);
    return 0;
}

static int read_raw_sector(int sector, u_char* out) {
    Psyz_AudioLock();
    int result = read_any_sector(sector, out);
    Psyz_AudioUnlock();
    return result;
}

static int need_cdda_rewind = 1;
// play on CDDA mode only (not XA)
static void psyz_play() {
    if (!(CD_mode & CdlModeDA)) {
        WARNF("CdlModeDA not active, audio will not be played");
        return;
    }
    if (is_playing) {
        DEBUGF("audio already playing");
        return;
    }
    data_read_active = 0;
    data_sector_valid = 0;
    if (!need_cdda_rewind) {
        Psyz_AudioLock();
        is_playing = 1;
        Psyz_AudioUnlock();
        return;
    }
    if (open_track_at_cd_pos() != 0) {
        return;
    }
    Psyz_AudioLock();
    cd_buf_pos = 0;
    cd_buf_count = 0;
    need_cdda_rewind = 0;
    is_playing = 1;
    Psyz_AudioUnlock();
}

// Begin XA streaming at CD_pos (CdlReadN / CdlReadS).
static void psyz_xa_read(void) {
    if (!(CD_mode & CdlModeRT)) {
        LOG_ONCE("CdlReadN/ReadS without CdlModeRT not implemented");
        return;
    }
    data_read_active = 0;
    data_sector_valid = 0;
    if (open_track_at_cd_pos()) {
        return;
    }
    Psyz_AudioLock();
    xa_reset_stream();
    xa.cur_abs_sector = CdPosToInt(&CD_pos) - 1;
    xa.active = 1;
    is_playing = 1;
    Psyz_AudioUnlock();
}

static int g_str_active = 0;
static int g_str_sector = -1;
static int g_str_pace_cnt = 0;

static void psyz_stop() {
    need_cdda_rewind = 1;
    Psyz_AudioLock();
    is_playing = 0;
    xa.active = 0;
    g_str_active = 0;
    data_read_active = 0;
    data_sector_valid = 0;
    close_track_file();
    cd_buf_pos = 0;
    cd_buf_count = 0;
    Psyz_AudioUnlock();
}

static void psyz_pause() {
    Psyz_AudioLock();
    is_playing = 0;
    xa.active = 0;
    g_str_active = 0;
    data_read_active = 0;
    data_sector_valid = 0;
    Psyz_AudioUnlock();
}

static void psyz_mute() {
    Psyz_AudioLock();
    is_muted = 1;
    Psyz_AudioUnlock();
}

static void psyz_demute() {
    Psyz_AudioLock();
    is_muted = 0;
    Psyz_AudioUnlock();
}

static void callback(void) { NOT_IMPLEMENTED; }

int CD_init(void) {
    u_char nop_result[8];
    CD_com = 0;
    CD_mode = 0;
    CD_cbready = 0;
    CD_cbsync = 0;
    CD_status1 = 0;
    CD_status = 0;
    ResetCallback();
    InterruptCallback(2, &callback);
    CD_cw(CdlNop, 0, nop_result, 0);
    if (CD_status & CdlStatShellOpen) {
        CD_cw(CdlNop, 0, nop_result, 0);
    }
    if (CD_cw(CdlReset, 0, 0, 0)) {
        return -1;
    }
    if (CD_cw(CdlDemute, 0, 0, 0)) {
        return -1;
    }
    if (CD_sync(0, 0) != 2) {
        return -1;
    }
    return 0;
}

void CD_initintr(void) { NOT_IMPLEMENTED; }
void CD_flush(void) { NOT_IMPLEMENTED; }

int CD_vol(CdlATV* vol) {
    // 0x1F801800 = 2
    ctx.cd_src_l_dst_l = vol->val0; // 0x1F801802
    ctx.cd_src_l_dst_r = vol->val1; // 0x1F801803

    // 0x1F801800 = 3
    ctx.cd_src_r_dst_r = vol->val2; // 0x1F801801
    ctx.cd_src_r_dst_l = vol->val3; // 0x1F801802
    CHNGATV();                      // 0x1F801803 = 0x20
    return 0;
}

int CD_getsector(void* madr, int size) {
    size_t bytes = (size_t)size * 4;
    if (!data_sector_valid || !madr)
        return -1;
    size_t offset = data_getsector_count++ == 0 ? 12u : 24u;
    if (offset + bytes > sizeof(data_sector))
        return -1;
    memcpy(madr, data_sector + offset, bytes);
    if (offset == 24u) {
        data_sector_valid = 0;
        data_sector_number++;
        data_getsector_count = 0;
    }
    return 0;
}
int CD_getsector2(void) { NOT_IMPLEMENTED; }
void CD_datasync(int mode) { NOT_IMPLEMENTED; }

int CD_initvol(void) {
    CdlATV vol = {128, 0, 128, 0};
    if (SPUR(main_volx.left) == 0 && SPUR(main_volx.right) == 0) {
        SPUW(main_vol.left, 0x3FFF);
        SPUW(main_vol.right, 0x3FFF);
    }
    SPUW(cd_vol.left, 0x3FFF);
    SPUW(cd_vol.right, 0x3FFF);
    SPUW(spucnt, SPU_CTRL_MASK_SPU_ENABLE | SPU_CTRL_MASK_MUTE_SPU |
                     SPU_CTRL_MASK_CD_AUDIO_ENABLE);
    CD_vol(&vol);
    return 0;
}

int CD_sync(int mode, u_char* result) {
    if (result) {
        // Hand back only what the last command produced; the caller sized its
        // buffer for that command, not for last_result.
        memcpy(result, last_result, last_result_len);
    }
    return last_intr;
}
int CD_ready(int mode, u_char* result) {
    (void)mode;
    if (!data_read_active)
        return CdlNoIntr;
    if (!data_sector_valid) {
        if (disk_read_cb) {
            struct PsyzCdRead read = {
                (unsigned int)data_sector_number, SECTOR_SIZE, data_sector};
            if (disk_read_cb(&read) < 0)
                return CdlDiskError;
        } else if (read_raw_sector(data_sector_number, data_sector) < 0) {
            return CdlDiskError;
        }
        data_sector_valid = 1;
        data_getsector_count = 0;
    }
    if (result) {
        result[0] = (u_char)CD_status;
    }
    return CdlDataReady;
}
int CD_cw(u_char com, u_char* param, u_char* result, s32 arg3) {
    int total;
    int t;
    int abs_sector;

    CD_sync(0, 0);
    switch (com) {
    case CdlNop:
        if (shell_is_open) {
            if (result) {
                result[0] = (u_char)(CD_status | CdlStatError);
                result[1] = 0x80;
                result[2] = 0x00;
                result[3] = 0x00;
                cache_last_result(result, CD_STATUS_RESULT_LEN, CdlDiskError);
            }
            return -1;
        }
        if (result) {
            result[0] = (u_char)CD_status;
            result[1] = 0x00;
            result[2] = 0x00;
            result[3] = 0x00;
            cache_last_result(result, CD_STATUS_RESULT_LEN, CdlComplete);
        }
        break;
    case CdlSetloc:
        if (!param) {
            ERRORF("%s got NULL param", CD_comstr[com]);
            return -2;
        }
        CD_pos = *(CdlLOC*)param;
        last_intr = CdlComplete;
        break;
    case CdlPlay:
        psyz_play();
        last_intr = CdlComplete;
        break;
    case CdlReadN:
    case CdlReadS:
        if (CD_mode & CdlModeRT) {
            psyz_xa_read();
        } else {
            Psyz_AudioLock();
            is_playing = 0;
            xa.active = 0;
            need_cdda_rewind = 1;
            Psyz_AudioUnlock();
            data_sector_number = CdPosToInt(&CD_pos);
            data_sector_valid = 0;
            data_getsector_count = 0;
            data_read_active = 1;
            CD_status |= CdlStatRead;
        }
        last_intr = CdlComplete;
        break;
    case CdlSetfilter:
        if (!param) {
            ERRORF("%s got NULL param", CD_comstr[com]);
            return -2;
        }
        xa.filter_file = param[0];
        xa.filter_channel = param[1];
        last_intr = CdlComplete;
        break;
    case CdlStop:
        psyz_stop();
        last_intr = CdlComplete;
        break;
    case CdlPause:
        psyz_pause();
        last_intr = CdlComplete;
        break;
    case CdlReset:
        psyz_stop();
        last_intr = CdlComplete;
        break;
    case CdlMute:
        psyz_mute();
        last_intr = CdlComplete;
        break;
    case CdlDemute:
        psyz_demute();
        last_intr = CdlComplete;
        break;
    case CdlSetmode:
        if (!param) {
            ERRORF("%s got NULL param", CD_comstr[com]);
            return -2;
        }
        if (*param & CdlModeDA) {
            Psyz_AudioInit();
        }
        if (*param & CdlModeRT) {
            Psyz_AudioInit();
        }
        if (*param & CdlModeAP) {
            LOG_ONCE("%s does not support CdlModeAP", CD_comstr[com]);
        }
        if (*param & CdlModeRept) {
            LOG_ONCE("%s does not support CdlModeRept", CD_comstr[com]);
        }
        if (*param & CdlModeSize0) {
            LOG_ONCE("%s does not support CdlModeSize0", CD_comstr[com]);
        }
        if (*param & CdlModeSize1) {
            LOG_ONCE("%s does not support CdlModeSize1", CD_comstr[com]);
        }
        if (*param & CdlModeSpeed) {
            LOG_ONCE("%s does not support CdlModeSpeed", CD_comstr[com]);
        }
        if (*param & CdlModeStream2) {
            LOG_ONCE("%s does not support CdlModeStream2", CD_comstr[com]);
        }
        if (*param & CdlModeStream) {
            LOG_ONCE("%s does not support CdlModeStream", CD_comstr[com]);
        }
        CD_mode = *param;
        last_intr = CdlComplete;
        break;
    case CdlGetlocL: {
        if (!result) {
            ERRORF("%s got NULL result", CD_comstr[com]);
            return -2;
        }
        // always return XA sector if XA playback is active
        int cur = xa.active ? xa.cur_abs_sector : CdPosToInt(&CD_pos);
        if (cur < 0) {
            cur = 0;
        }
        CdlLOC loc;
        CdIntToPos(cur, &loc);
        result[0] = loc.minute;
        result[1] = loc.second;
        result[2] = loc.sector;
        result[3] = 0x01;
        result[4] = xa.filter_file;
        result[5] = xa.filter_channel;
        result[6] = 0x00;
        result[7] = 0x00;
        u_char status_result[8] = {(u_char)CD_status, 0, 0, 0, 0, 0, 0, 0};
        cache_last_result(status_result, sizeof(status_result), CdlComplete);
        break;
    }
    case CdlGetlocP: {
        int cur;
        if (g_str_active && g_str_sector >= 0) {
            cur = g_str_sector;
        } else if (xa.active) {
            cur = xa.cur_abs_sector;
        } else {
            cur = CdPosToInt(&CD_pos);
        }
        if (cur < 0) {
            cur = 0;
        }
        CdlLOC loc;
        CdIntToPos(cur, &loc);
        if (result) {
            result[0] = 1;
            result[1] = 1;
            result[2] = loc.minute;
            result[3] = loc.second;
            result[4] = loc.sector;
            result[5] = loc.minute;
            result[6] = loc.second;
            result[7] = loc.sector;
            cache_last_result(result, 8, CdlComplete);
        }
        break;
    }
    case CdlSeekL:
    case CdlSeekP: {
        if (param) {
            CD_pos = *(CdlLOC*)param;
        }
        u_char st[CD_STATUS_RESULT_LEN] = {(u_char)CD_status, 0, 0, 0};
        if (result) {
            result[0] = (u_char)CD_status;
        }
        cache_last_result(st, CD_STATUS_RESULT_LEN, CdlComplete);
        break;
    }
    case CdlGetTN:
        if (!result) {
            ERRORF("%s got NULL result", CD_comstr[com]);
            return -2;
        }
        if (shell_is_open || !is_disk_loaded ||
            Psyz_DiscTrackCount(g_disc) == 0) {
            result[0] = (u_char)(CD_status | CdlStatError);
            result[1] = 0x80; // error-response sentinel
            result[2] = 0x00;
            result[3] = 0x00;
            cache_last_result(result, CD_STATUS_RESULT_LEN, CdlDiskError);
            return -1;
        }
        result[0] = (u_char)CD_status;
        result[1] = itob(Psyz_DiscGetTrack(g_disc, 0)->number);
        result[2] = itob(
            Psyz_DiscGetTrack(g_disc, Psyz_DiscTrackCount(g_disc) - 1)->number);
        result[3] = 0x00;
        cache_last_result(result, CD_STATUS_RESULT_LEN, CdlComplete);
        break;
    case CdlGetTD:
        if (!param || !result) {
            ERRORF("%s got NULL param/result", CD_comstr[com]);
            return -2;
        }
        if (shell_is_open || !is_disk_loaded ||
            Psyz_DiscTrackCount(g_disc) == 0) {
            result[0] = (u_char)(CD_status | CdlStatError);
            result[1] = 0x80;
            result[2] = 0x00;
            result[3] = 0x00;
            cache_last_result(result, CD_STATUS_RESULT_LEN, CdlDiskError);
            return -1;
        }
        t = btoi(param[0]);
        const PsyzDiscTrack* track = NULL;
        for (int i = 0; t != 0 && i < Psyz_DiscTrackCount(g_disc); i++) {
            if (Psyz_DiscGetTrack(g_disc, i)->number == t) {
                track = Psyz_DiscGetTrack(g_disc, i);
            }
        }
        if (t == 0) {
            abs_sector = lead_out_sector();
        } else if (!track) {
            result[0] = (u_char)(CD_status | CdlStatError);
            result[1] = 0x80;
            result[2] = 0x00;
            result[3] = 0x00;
            cache_last_result(result, CD_STATUS_RESULT_LEN, CdlDiskError);
            return -1;
        } else {
            abs_sector = track->start;
        }
        // The +150 lead-in pregap is part of the controller-reported MSF.
        total = abs_sector + 150;
        result[0] = (u_char)CD_status;
        result[1] = itob(total / 75 / 60);
        result[2] = itob(total / 75 % 60);
        result[3] = 0x00;
        cache_last_result(result, CD_STATUS_RESULT_LEN, CdlComplete);
        break;
    default:
        if (com >= LEN(CD_comstr)) {
            ERRORF("com %X invalid", com);
            return -1;
        }
        LOG_ONCE("com %s not implemented", CD_comstr[com]);
    }
    return 0;
}

int CdInit(void) {
    NOT_IMPLEMENTED;
    CdReset(1);
    return CD_init();
}

int CdReading() {
    NOT_IMPLEMENTED;
    return 0;
}

void ExecCd() { NOT_IMPLEMENTED; }

int CdRead(int sectors, u_long* buf, int mode) {
    NOT_IMPLEMENTED;
    return 0;
}

// PlayStation .STR FMV streaming state (separate sector cursor from XA audio)
extern s32 StCdIntrFlag;

static u_long* g_str_ring = NULL;
static u_long g_str_ring_size = 0;
static u_long g_str_end_frame = 0x0FFFFFFF;
static void (*g_str_func1)(void) = NULL;
static void (*g_str_func2)(void) = NULL;

// Double-buffered assembled MDEC frame buffer (up to 128KB per frame)
#define STR_MAX_FRAME_BYTES (128 * 1024)
static unsigned char g_str_frame_buf[2][STR_MAX_FRAME_BYTES];
static int g_str_frame_idx = 0;
static StHEADER g_str_header;

void StCdInterrupt(void) {
    StCdIntrFlag = 0;
}

int CdRead2(long mode) {
    int start = CdPosToInt(&CD_pos);
    CD_mode = (u_char)(mode & 0xFF);
    g_str_sector = start;
    g_str_active = 1;
    g_str_pace_cnt = 0;

    // Also start XA audio streaming on the same start sector if CdlModeRT is set.
    if ((mode & CdlModeRT) != 0) {
        Psyz_AudioInit();
        Psyz_AudioLock();
        stream_sector = start;
        xa.cur_abs_sector = start - 1;
        xa_reset_stream();
        xa.active = 1;
        is_playing = 1;
        Psyz_AudioUnlock();
    }
    return 1;
}

int CdReadSync(int mode, u_char* result) {
    (void)mode;
    if (result) {
        result[0] = (u_char)CD_status;
    }
    return 0;
}

void StSetRing(u_long* ring_addr, u_long ring_size) {
    g_str_ring = ring_addr;
    g_str_ring_size = ring_size;
}

void StUnSetRing(void) {
    g_str_ring = NULL;
    g_str_ring_size = 0;
    g_str_active = 0;
    g_str_sector = -1;
}

void StSetStream(u_long mode, u_long start_frame, u_long end_frame,
                 void (*func1)(), void (*func2)()) {
    (void)mode;
    (void)start_frame;
    g_str_end_frame = end_frame;
    g_str_func1 = func1;
    g_str_func2 = func2;
}

u_long StGetNext(u_long** addr, u_long** header) {
    if (!g_str_active || g_str_sector < 0) {
        return 1;
    }

    // Pace video frames to match XA audio (150 sectors/sec = 15 fps) when audio is active,
    // or fixed 15 fps (every 4th VSync) for silent FMVs.
    if (g_str_pace_cnt > 0) {
        if (xa.active) {
            if (g_str_sector > xa.cur_abs_sector + 12) {
                return 1;
            }
        } else {
            if ((g_str_pace_cnt & 3) != 0) {
                g_str_pace_cnt++;
                return 1;
            }
        }
    }

    unsigned char sector[SECTOR_SIZE];
    unsigned char* dst = g_str_frame_buf[g_str_frame_idx];
    u_long cur_frame = 0xFFFFFFFFu;
    int got_chunks = 0;
    int expected_chunks = 0;
    int scanned = 0;

    while (scanned < 512) {
        if (read_raw_sector(g_str_sector, sector) != 0) {
            g_str_active = 0;
            return 1;
        }
        g_str_sector++;
        scanned++;

        // Skip XA audio sectors (handled concurrently by the audio thread)
        unsigned char submode = sector[0x12];
        if ((submode & 0x44) == 0x44) {
            continue;
        }

        // Check standard PS1 .STR video chunk header at user data offset 0x18
        const unsigned char* hdr = &sector[0x18];
        uint16_t id = (uint16_t)(hdr[0] | (hdr[1] << 8));
        uint16_t type = (uint16_t)(hdr[2] | (hdr[3] << 8));
        if (id != 0x0160 || type != 0x8001) {
            continue;
        }

        uint16_t sec_count = (uint16_t)(hdr[4] | (hdr[5] << 8));
        uint16_t n_sectors = (uint16_t)(hdr[6] | (hdr[7] << 8));
        uint32_t frame_count = (uint32_t)hdr[8] | ((uint32_t)hdr[9] << 8) |
                               ((uint32_t)hdr[10] << 16) | ((uint32_t)hdr[11] << 24);
        uint32_t frame_size = (uint32_t)hdr[12] | ((uint32_t)hdr[13] << 8) |
                              ((uint32_t)hdr[14] << 16) | ((uint32_t)hdr[15] << 24);
        uint16_t width = (uint16_t)(hdr[16] | (hdr[17] << 8));
        uint16_t height = (uint16_t)(hdr[18] | (hdr[19] << 8));

        if (n_sectors == 0 || n_sectors > 64 || sec_count >= n_sectors) {
            continue;
        }

        if (cur_frame != frame_count) {
            cur_frame = frame_count;
            got_chunks = 0;
            expected_chunks = n_sectors;
            memset(&g_str_header, 0, sizeof(g_str_header));
            g_str_header.id = id;
            g_str_header.type = type;
            g_str_header.secCount = sec_count;
            g_str_header.nSectors = n_sectors;
            g_str_header.frameCount = frame_count;
            g_str_header.frameSize = frame_size;
            g_str_header.width = width;
            g_str_header.height = height;
        }

        size_t off = (size_t)sec_count * 2016;
        if (off + 2016 <= STR_MAX_FRAME_BYTES - 4) {
            memcpy(dst + off, &sector[0x38], 2016);
        }
        got_chunks++;

        if (got_chunks >= expected_chunks) {
            extern size_t mmx4_3ds_last_str_bytes;
            extern int mmx4_3ds_last_str_blocks;
            size_t total_bytes = (size_t)expected_chunks * 2016;
            if (total_bytes > STR_MAX_FRAME_BYTES) {
                total_bytes = STR_MAX_FRAME_BYTES;
            }
            mmx4_3ds_last_str_bytes = total_bytes;
            int mb_w = (g_str_header.width + 15) >> 4;
            int mb_h = (g_str_header.height + 15) >> 4;
            mmx4_3ds_last_str_blocks = mb_w * mb_h * 6;
            if (g_str_func1) {
                g_str_func1();
            }
            if (addr) *addr = (u_long*)dst;
            if (header) *header = (u_long*)&g_str_header;
            g_str_frame_idx ^= 1;
            g_str_pace_cnt++;
            return 0;
        }
    }

    return 1;
}

u_long StFreeRing(u_long* base) {
    (void)base;
    return 0;
}
