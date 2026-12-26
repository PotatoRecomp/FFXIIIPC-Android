/* Portable XAudio2 2.7 COM HLE + software mixer for ff13-recomp.
 *
 * Verified CLSIDs observed live on ffxiiiimg.exe in M3 boot #3:
 *   - {5A508685-A254-4FBA-9B82-9A24B00306AF} -> CLSID_XAudio2 (2.7) via CoGetClassObject & CoCreateInstance
 *   - {6A93130E-1D53-41D1-A9CF-E758800BB179} -> CLSID_AudioReverb (XAudio2_7.dll) via CoCreateInstance
 *
 * Interfaces, structures and callback order follow the XAudio2 2.7 headers of the DirectX SDK (June 2010).
 * On Windows x64 host: outputs stereo 16-bit PCM via WinMM waveOut (with graceful silent
 * timer fallback if no audio device is available). Ready for AAudio/SDL2 swap in M4.
 */
#include "rt.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

#ifdef _WIN32
#include <mmsystem.h>
#include <process.h>
#elif defined(FF13_USE_SDL2)
#include <SDL2/SDL.h>
#include <pthread.h>
#include <sys/resource.h>
#include <time.h>
#endif

#define PASS_FRAMES_MS 10
#define MAX_PASS_FRAMES 4800
#define MAX_VOICES     512
#define MAX_QUEUE      64   /* XAUDIO2_MAX_QUEUED_BUFFERS */
#define MAX_CH         8    /* 7.1 */
#define MAX_SENDS      8
#define MAX_EVENTS     4096
#define MAX_COM_SLOTS  2048

/* ---- Observed XAudio2 2.7 CLSIDs ---- */
static const uint8_t k_clsid_xaudio2_27[16] = {
    0x85, 0x86, 0x50, 0x5A, 0x54, 0xA2, 0xBA, 0x4F,
    0x9B, 0x82, 0x9A, 0x24, 0xB0, 0x03, 0x06, 0xAF
};
static const uint8_t k_clsid_xaudio2_27_dbg[16] = {
    0x35, 0xEA, 0x05, 0xDB, 0x29, 0x03, 0x4B, 0x4D,
    0xA5, 0x3A, 0x6D, 0xEA, 0xD0, 0x3D, 0x38, 0x52
};
static const uint8_t k_clsid_audio_reverb[16] = {
    0x0E, 0x13, 0x93, 0x6A, 0x53, 0x1D, 0xD1, 0x41,
    0xA9, 0xCF, 0xE7, 0x58, 0x80, 0x0B, 0xB1, 0x79
};
static const uint8_t k_clsid_audio_volmeter[16] = {
    0x5F, 0x10, 0xC1, 0xCA, 0x9B, 0x61, 0x04, 0x4D,
    0x83, 0x1A, 0x44, 0xE1, 0xCB, 0xF1, 0x2D, 0x57
};

static int guid_match(uint32_t va, const uint8_t ref[16]) {
    if (!rt_mem_is_valid_ptr(va, 16u)) return 0;
    return memcmp(MEM + va, ref, 16u) == 0;
}

/* ---- Lightweight COM helper (guest layout: [0]=vtbl, [4]=refcount, [8]=slot) ---- */
static void *g_xa_slots[MAX_COM_SLOTS];
static uint32_t g_vt_xa = 0, g_vt_cf = 0, g_vt_src = 0, g_vt_sub = 0, g_vt_mst = 0, g_vt_fx = 0;

static uint32_t xa_com_make_vtbl(const char *name, const ShimFn *fns, uint32_t count) {
    uint32_t vt = gmisc_alloc(count * 4u, 16u);
    for (uint32_t i = 0; i < count; ++i) {
        M32(vt + i * 4u) = rt_thunk(fns[i], name);
    }
    return vt;
}

static uint32_t xa_com_new(uint32_t vtbl, void *host) {
    uint32_t slot = 0;
    for (uint32_t i = 1u; i < MAX_COM_SLOTS; ++i) {
        if (!g_xa_slots[i]) {
            slot = i;
            g_xa_slots[i] = host ? host : (void *)(uintptr_t)1u;
            break;
        }
    }
    uint32_t g = gmalloc(16u);
    if (!g) return 0u;
    M32(g + 0u) = vtbl;
    M32(g + 4u) = 1u;
    M32(g + 8u) = slot;
    M32(g + 12u) = 0x58413237u; /* 'XA27' */
    return g;
}

static void *xa_com_host(uint32_t g) {
    if (!rt_mem_is_valid_ptr(g, 16u)) return NULL;
    uint32_t slot = M32(g + 8u);
    if (slot == 0u || slot >= MAX_COM_SLOTS) return NULL;
    void *p = g_xa_slots[slot];
    return p == (void *)(uintptr_t)1u ? NULL : p;
}

static uint32_t xa_com_addref(uint32_t g) {
    if (!rt_mem_is_valid_ptr(g, 16u)) return 0u;
    uint32_t r = M32(g + 4u) + 1u;
    M32(g + 4u) = r;
    return r;
}

static int xa_com_release(uint32_t g, uint32_t *out_left) {
    if (!rt_mem_is_valid_ptr(g, 16u)) {
        if (out_left) *out_left = 0u;
        return 0;
    }
    uint32_t r = M32(g + 4u);
    if (r > 0u) r--;
    M32(g + 4u) = r;
    if (out_left) *out_left = r;
    if (r == 0u) {
        uint32_t slot = M32(g + 8u);
        if (slot < MAX_COM_SLOTS) g_xa_slots[slot] = NULL;
        M32(g) = 0xDEAD0002u;
        gfree(g);
        return 1;
    }
    return 0;
}

/* ---- Voices & Mixer State ---- */
enum { V_SOURCE, V_SUBMIX, V_MASTER };
enum {  /* sample formats; the log prints the number */
    FMT_PCM16, FMT_PCM8, FMT_F32, FMT_PCM24, FMT_PCM32, FMT_ADPCM,
    FMT_NONE,  /* not supported, plays as silence */
};

/* XAUDIO2_BUFFER as the game fills it in. Positions and lengths count sample frames. */
typedef struct {
    uint32_t Flags, AudioBytes, pAudioData;
    uint32_t PlayBegin, PlayLength;
    uint32_t LoopBegin, LoopLength, LoopCount;
    uint32_t pContext;
} GuestBuffer;
#define END_OF_STREAM 0x40u  /* XAUDIO2_END_OF_STREAM */
#define LOOP_FOREVER  255u   /* XAUDIO2_LOOP_INFINITE */

typedef struct {
    GuestBuffer desc;
    int16_t *decoded;    /* PCM of an ADPCM buffer, else NULL: samples are read from guest memory */
    uint32_t frames;     /* in the whole buffer */
    uint32_t pos, end;   /* next frame, and where the current run (whole buffer or loop) stops */
    uint32_t loops_left;
    int started;         /* OnBufferStart was reported */
} SourceBuffer;

typedef struct Voice Voice;
struct Voice {
    int kind;
    int dead;                   /* destroyed by the game, freed at the end of a pass */
    uint32_t guest;             /* its COM object */
    uint32_t flags, callback;   /* creation parameters */
    int in_ch, rate;

    /* Source voices: format, submitted buffers, resampler */
    int fmt, bpf;                       /* bpf: bytes per frame */
    int block_align, spb, ncoef;        /* ADPCM: bytes and frames per block, predictor pairs */
    uint8_t adpcm_coef[64];
    SourceBuffer queue[MAX_QUEUE];      /* ring of `queued` buffers from `first` on; the first one plays */
    int first, queued;
    int running;
    uint64_t played;                    /* frames since creation */
    float ratio, max_ratio;
    float prev[MAX_CH], cur[MAX_CH];    /* the output lies between these frames, */
    double frac;                        /* this far from prev */
    int primed;                         /* prev and cur are loaded */

    /* Output */
    float volume, chvol[MAX_CH];
    Voice *send[MAX_SENDS];
    int nsends;                         /* 0: goes to the mastering voice */
    float matrix[MAX_SENDS][MAX_CH * MAX_CH];
    int matrix_set[MAX_SENDS];          /* else the default matrix applies */

    /* Submix and mastering voices: what arrived in this pass */
    int stage;
    float *acc;
    int has_audio;

    /* Reverb effect: only its share of the unprocessed sound is played, the room itself is not computed */
    int reverb_off;
    float reverb_wet;           /* WetDryMix, 0..100 */
};

static SourceBuffer *queued_buffer(Voice *v, int k) { return &v->queue[(v->first + k) % MAX_QUEUE]; }

static rt_mutex_t g_xa_lock;
static int g_xa_lock_ready = 0;
static Voice *g_voices[MAX_VOICES];
static Voice *g_master = NULL;
static float  g_user_master_vol = 1.0f;
static volatile int g_audio_paused = 0;
static volatile int g_audio_perf_mode = 0; /* 0=Normal 48kHz, 1=Low-CPU, 2=Silent drain */

void rt_xaudio2_set_master_volume(float vol) {
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 2.0f) vol = 2.0f;
    g_user_master_vol = vol;
}

void rt_xaudio2_set_perf_mode(int mode) {
    if (mode < 0) mode = 0;
    if (mode > 2) mode = 2;
    __atomic_store_n(&g_audio_perf_mode, mode, __ATOMIC_RELEASE);
}

/* Only sets the flag; the mixer thread pauses the device. Never touch the SDL device here: while the app is
 * in the background SDL keeps the device lock until the surface is back, and Android recreates the surface
 * only after the UI thread returns from onResume(), so waiting for that lock froze the game on a black screen. */
void rt_xaudio2_set_paused(int paused) {
    __atomic_store_n(&g_audio_paused, paused ? 1 : 0, __ATOMIC_RELEASE);
}
static uint32_t g_engine_cb[16];
static int g_nengine_cb = 0;
static int g_rate = 48000;
static volatile int g_running = 0;
static int g_thread_started = 0;

static void ensure_xa_lock(void) {
    if (!g_xa_lock_ready) {
        rt_mutex_init(&g_xa_lock);
        g_xa_lock_ready = 1;
    }
}

/* ---- MS-ADPCM decoder ----
 *
 * A block opens with, for each channel in turn: predictor index (1 byte), delta, newest sample, second newest sample
 * (2 bytes each). The two samples are output first, oldest first. Then every nibble is one sample, high nibble first,
 * channels interleaved. */
typedef struct {
    int c1, c2;    /* predictor, in 1/256 */
    int delta;
    int s1, s2;    /* the two newest samples */
} AdpcmChannel;

static int16_t adpcm_decode(AdpcmChannel *a, unsigned nibble) {
    static const uint16_t scale[16] = {  /* how delta adapts, in 1/256; larger errors make it grow */
        230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230
    };
    const int error = (int)(nibble ^ 8u) - 8;  /* 4-bit two's complement */
    const int v = ((a->s1 * a->c1 + a->s2 * a->c2) >> 8) + error * a->delta;
    a->s2 = a->s1;
    a->s1 = v > INT16_MAX ? INT16_MAX : v < INT16_MIN ? INT16_MIN : v;
    a->delta = a->delta * scale[nibble] >> 8;
    if (a->delta < 16) a->delta = 16;
    return (int16_t)a->s1;
}

static int adpcm_s16(const uint8_t *p) { return (int16_t)(p[0] | p[1] << 8); }

static void adpcm_block_raw(int in_ch, int spb, int ncoef, const int16_t *coef, const uint8_t *block, int16_t *out) {
    AdpcmChannel state[2];
    const int ch = in_ch < 2 ? 1 : 2;
    for (int c = 0; c < ch; ++c) {
        const int k = block[c] < ncoef ? block[c] : 0;
        const uint8_t *header = block + ch + 2 * c;
        state[c] = (AdpcmChannel){ coef[2 * k], coef[2 * k + 1], adpcm_s16(header),
                                   adpcm_s16(header + 2 * ch), adpcm_s16(header + 4 * ch) };
        out[c] = (int16_t)state[c].s2;
        out[ch + c] = (int16_t)state[c].s1;
    }
    const uint8_t *nibbles = block + 7 * ch;
    for (int k = 0; k < (spb - 2) * ch; ++k) {
        const unsigned pair = nibbles[k / 2];
        out[2 * ch + k] = adpcm_decode(&state[k % ch], k % 2 ? pair & 15u : pair >> 4);
    }
}

typedef struct {  /* WAVEFORMATEX */
    uint16_t tag, channels;
    uint32_t rate, bytes_per_second;
    uint16_t block_align, bits, extra_bytes;
} WaveFormat;
#define WAVE_FORMAT_BYTES 18u  /* what follows depends on the tag */
enum { WAVE_PCM = 1, WAVE_MS_ADPCM = 2, WAVE_FLOAT = 3, WAVE_EXTENSIBLE = 0xFFFE };

static int sample_format(int tag, int bits) {
    switch (tag) {
    case WAVE_FLOAT:    return FMT_F32;
    case WAVE_MS_ADPCM: return FMT_ADPCM;
    case WAVE_PCM:      break;
    default:            return FMT_NONE;
    }
    switch (bits) {
    case 8:  return FMT_PCM8;
    case 24: return FMT_PCM24;
    case 32: return FMT_PCM32;
    default: return FMT_PCM16;
    }
}

static void set_voice_format(Voice *v, uint32_t wf) {
    const uint32_t extra = wf + WAVE_FORMAT_BYTES;
    WaveFormat format = {0};
    memcpy(&format, MEM + wf, WAVE_FORMAT_BYTES);
    /* WAVEFORMATEXTENSIBLE: the real tag opens the SubFormat GUID, behind the valid bits and the channel mask. */
    const int tag = format.tag == WAVE_EXTENSIBLE ? M16(extra + 6u) : format.tag;

    v->in_ch = format.channels < 1 ? 1 : format.channels > MAX_CH ? MAX_CH : format.channels;
    v->rate = (int)format.rate > 0 ? (int)format.rate : g_rate;
    v->block_align = format.block_align;
    v->fmt = sample_format(tag, format.bits);
    v->bpf = format.block_align ? format.block_align : v->in_ch * format.bits / 8;
    if (v->fmt == FMT_ADPCM) {  /* ADPCMWAVEFORMAT: frames per block, number of predictors, the predictors */
        v->spb = M16(extra);
        v->ncoef = M16(extra + 2u) < 16u ? M16(extra + 2u) : 16;
        memcpy(v->adpcm_coef, MEM + extra + 4u, 4u * (size_t)v->ncoef);
    }
    if (v->fmt == FMT_ADPCM || v->bpf <= 0) v->bpf = 2 * v->in_ch;

    static uint32_t s_warn = 0;
    if (v->fmt == FMT_NONE && ++s_warn <= 10u) {
        LOG("[xaudio2] unsupported source format tag=0x%04X (%d ch, %d Hz, %d bit)", tag, v->in_ch, v->rate, format.bits);
    }
}

/* Sample c of a frame in guest memory, scaled to -1..1. */
static inline float guest_sample(int fmt, uint32_t frame, uint32_t c) {
    switch (fmt) {
    case FMT_F32:   return MF32(frame + 4u * c);
    case FMT_PCM8:  return (float)((int)M8(frame + c) - 128) / 128.0f;  /* unsigned */
    case FMT_PCM16: return (float)(int16_t)M16(frame + 2u * c) / 32768.0f;
    case FMT_PCM32: return (float)(int32_t)M32(frame + 4u * c) / 2147483648.0f;
    case FMT_PCM24: {
        const uint32_t s = frame + 3u * c;
        return (float)(int32_t)((uint32_t)M16(s) << 8 | (uint32_t)M8(s + 2u) << 24) / 2147483648.0f;
    }
    default:        return 0.0f;
    }
}

static void read_sample_frame(const Voice *v, const SourceBuffer *b, uint32_t f, float *out) {
    const uint32_t channels = (uint32_t)v->in_ch;
    if (b->decoded) {
        const int16_t *frame = b->decoded + (size_t)f * channels;
        for (uint32_t c = 0; c < channels; ++c) out[c] = (float)frame[c] / 32768.0f;
    } else {
        const uint32_t frame = b->desc.pAudioData + f * (uint32_t)v->bpf;
        for (uint32_t c = 0; c < channels; ++c) out[c] = guest_sample(v->fmt, frame, c);
    }
}

/* ---- Voice callbacks ----
 *
 * The mixer runs under g_xa_lock and the game calls XAudio2 from its callbacks, so events are collected during a pass
 * and delivered after it. */
enum {  /* vtable order of IXAudio2VoiceCallback */
    ON_PASS_START, ON_PASS_END, ON_STREAM_END, ON_BUFFER_START, ON_BUFFER_END, ON_LOOP_END
};
typedef struct {
    Voice *voice;
    uint32_t callback, context;
    int method;
} XaEvent;
static XaEvent g_ev[MAX_EVENTS];
static int g_nev = 0;

static void push_event(Voice *v, int method, uint32_t context) {
    if (v->callback && g_nev < MAX_EVENTS) g_ev[g_nev++] = (XaEvent){ v, v->callback, context, method };
}

/* ---- Buffer queue ---- */
static void buffer_begin(Voice *v, SourceBuffer *b) {
    if (b->started) return;
    b->started = 1;
    push_event(v, ON_BUFFER_START, b->desc.pContext);
}

/* At the end of a run: rewinds to the loop start if another turn is due. */
static int buffer_loop(Voice *v, SourceBuffer *b) {
    const uint32_t begin = b->desc.LoopBegin;
    uint32_t end = begin + b->desc.LoopLength;
    if (end > b->frames) end = b->frames;
    if (!b->loops_left || end <= begin) return 0;
    if (b->loops_left != LOOP_FOREVER) b->loops_left--;
    b->pos = begin;
    b->end = end;
    push_event(v, ON_LOOP_END, b->desc.pContext);
    return 1;
}

/* Removes the finished first buffer. */
static void buffer_finish(Voice *v) {
    SourceBuffer *b = queued_buffer(v, 0);
    push_event(v, ON_BUFFER_END, b->desc.pContext);
    if (b->desc.Flags & END_OF_STREAM) push_event(v, ON_STREAM_END, 0u);
    free(b->decoded);
    b->decoded = NULL;
    v->first = (v->first + 1) % MAX_QUEUE;
    v->queued--;
}

/* The next input frame of a source voice, or silence when the queue is empty. */
static void next_frame(Voice *v, float *out) {
    for (; v->queued > 0; buffer_finish(v)) {
        SourceBuffer *b = queued_buffer(v, 0);
        buffer_begin(v, b);
        if (b->pos >= b->end) continue;
        read_sample_frame(v, b, b->pos++, out);
        v->played++;
        if (b->pos >= b->end) buffer_loop(v, b);
        return;
    }
    memset(out, 0, sizeof(float) * (size_t)v->in_ch);
}

/* How loud source channel s is in output channel d when the game set no matrix. */
static float default_gain(int s, int d, int sources, int outputs) {
    if (sources == 1) return d < 2 ? 1.0f : 0.0f;  /* front pair only, as measured with XAudio2 2.7 */
    if (outputs == 1) return 1.0f / (float)sources;
    if (outputs == 2 && sources > 2) {
        if (s == 2 || s == 3) return 0.707f;         /* centre and LFE go to both sides */
        if (s > 3) return s % 2 == d ? 0.707f : 0.0f;  /* surrounds stay on their side */
    }
    return s % outputs == d ? 1.0f : 0.0f;
}

static void default_matrix(int sources, int outputs, float *matrix) {
    memset(matrix, 0, sizeof(float) * MAX_CH * MAX_CH);
    for (int k = 0; k < sources * outputs; ++k) matrix[k] = default_gain(k % sources, k / sources, sources, outputs);
}

static void route_voice(Voice *v, const float *in, int frames) {
    if (v->volume == 0.0f) return;
    Voice *dests[MAX_SENDS];
    int n = v->nsends;
    for (int i = 0; i < n; ++i) dests[i] = v->send[i];
    if (!n && g_master && v != g_master) { dests[0] = g_master; n = 1; }
    int sc = v->in_ch;
    const float volume = v->volume * (v->reverb_off ? 1.0f : 1.0f - 0.01f * v->reverb_wet);
    for (int i = 0; i < n; ++i) {
        Voice *d = dests[i];
        if (!d || d->dead || !d->acc) continue;
        int dc_n = d->in_ch;
        float m[MAX_CH * MAX_CH];
        if (i < v->nsends && v->matrix_set[i]) memcpy(m, v->matrix[i], sizeof(m));
        else default_matrix(sc, dc_n, m);

        /* Pre-extract non-zero routing taps and detect diagonal 1:1 submix paths. */
        int nz_s[MAX_CH * MAX_CH], nz_d[MAX_CH * MAX_CH];
        float nz_g[MAX_CH * MAX_CH];
        int nnz = 0;
        int is_diag = (sc == dc_n);
        float diag_g[MAX_CH];
        for (int k = 0; k < MAX_CH; ++k) diag_g[k] = 0.0f;

        for (int dc = 0; dc < dc_n; ++dc) {
            for (int s = 0; s < sc; ++s) {
                float val = m[dc * sc + s] * (volume * v->chvol[s]);
                if (val != 0.0f) {
                    nz_s[nnz] = s;
                    nz_d[nnz] = dc;
                    nz_g[nnz] = val;
                    nnz++;
                    if (s == dc) diag_g[dc] = val;
                    else is_diag = 0;
                }
            }
        }
        if (nnz == 0) continue;
        d->has_audio = 1;
        float *acc = d->acc;

        if (is_diag && sc == 6) {
            /* Fast path for Crystal Tools 5.1 (6-channel) submix -> master routing. */
            int uni = (diag_g[0] == diag_g[1] && diag_g[0] == diag_g[2] &&
                       diag_g[0] == diag_g[3] && diag_g[0] == diag_g[4] &&
                       diag_g[0] == diag_g[5]);
            if (uni) {
                float g = diag_g[0];
                int total = frames * 6;
                int k = 0;
#if defined(__aarch64__)
                float32x4_t vg = vdupq_n_f32(g);
                for (; k + 4 <= total; k += 4) {
                    float32x4_t va = vld1q_f32(acc + k);
                    float32x4_t vi = vld1q_f32(in + k);
                    vst1q_f32(acc + k, vmlaq_f32(va, vi, vg));
                }
#endif
                for (; k < total; ++k) acc[k] += in[k] * g;
            } else {
                float g0 = diag_g[0], g1 = diag_g[1], g2 = diag_g[2];
                float g3 = diag_g[3], g4 = diag_g[4], g5 = diag_g[5];
                for (int f = 0; f < frames; ++f) {
                    const float *in_f = in + f * 6;
                    float *acc_f = acc + f * 6;
                    acc_f[0] += in_f[0] * g0;
                    acc_f[1] += in_f[1] * g1;
                    acc_f[2] += in_f[2] * g2;
                    acc_f[3] += in_f[3] * g3;
                    acc_f[4] += in_f[4] * g4;
                    acc_f[5] += in_f[5] * g5;
                }
            }
        } else if (sc == 2 && dc_n == 2) {
            float m00 = m[0] * volume * v->chvol[0];
            float m01 = m[1] * volume * v->chvol[1];
            float m10 = m[2] * volume * v->chvol[0];
            float m11 = m[3] * volume * v->chvol[1];
            for (int f = 0; f < frames; ++f) {
                float i0 = in[f * 2], i1 = in[f * 2 + 1];
                acc[f * 2]     += m00 * i0 + m01 * i1;
                acc[f * 2 + 1] += m10 * i0 + m11 * i1;
            }
        } else {
            /* Sparse matrix path: only touches non-zero routing entries. */
            for (int f = 0; f < frames; ++f) {
                const float *in_f = in + f * sc;
                float *acc_f = acc + f * dc_n;
                for (int t = 0; t < nnz; ++t) {
                    acc_f[nz_d[t]] += nz_g[t] * in_f[nz_s[t]];
                }
            }
        }
    }
}

/* Moves a voice nobody hears by one pass, with the same events as if it had been mixed. */
static void advance_source_silent(Voice *v, int frames) {
    if (!v->queued) return;
    const double step = (double)v->ratio * (double)v->rate / (double)g_rate;
    const double distance = v->frac + step * (double)frames;
    uint32_t skip = (uint32_t)distance;
    v->frac = distance - (double)skip;
    if (!v->primed) {  /* mixing would have loaded one frame first */
        v->primed = 1;
        skip++;
    }
    while (skip && v->queued) {
        SourceBuffer *b = queued_buffer(v, 0);
        buffer_begin(v, b);
        const uint32_t left = b->end > b->pos ? b->end - b->pos : 0u, n = skip < left ? skip : left;
        b->pos += n;
        v->played += n;
        if (n == skip && n < left) return;
        skip -= n;
        if (!buffer_loop(v, b)) buffer_finish(v);
    }
}

static inline float xa_soft_limit(float x) {
    float ax = x < 0.0f ? -x : x;
    if (ax <= 0.85f) return x;
    /* C1-continuous rational soft knee from 0.85 -> asymptotically 1.0 (eliminates hard-clip crackle). */
    float excess = ax - 0.85f;
    float y = 0.85f + (0.15f * excess) / (0.15f + excess);
    return x < 0.0f ? -y : y;
}

static void mix_source(Voice *v, int frames, float *tmp) {
    int perf = __atomic_load_n(&g_audio_perf_mode, __ATOMIC_ACQUIRE);
    if (perf >= 2 || g_user_master_vol <= 0.0001f || v->volume <= (perf == 1 ? 0.01f : 0.0001f)) {
        advance_source_silent(v, frames);
        return;
    }
    int ch = v->in_ch;
    if (!v->queued) {
        int silent = 1;
        for (int c = 0; c < ch; ++c) {
            if (v->prev[c] != 0.0f || v->cur[c] != 0.0f) { silent = 0; break; }
        }
        if (silent) return;
    }
    double step = (double)v->ratio * (double)v->rate / (double)g_rate;
    if (!v->primed) {
        next_frame(v, v->cur);
        for (int c = 0; c < ch; ++c) v->prev[c] = v->cur[c];
        v->primed = 1;
        v->frac = 0.0;
    }
    if (step == 1.0 && v->frac == 0.0) {
        for (int f = 0; f < frames; ++f) {
            float *dst = tmp + f * ch;
            for (int c = 0; c < ch; ++c) {
                dst[c] = v->cur[c];
                v->prev[c] = v->cur[c];
            }
            next_frame(v, v->cur);
        }
    } else if (ch == 2) {
        float p0 = v->prev[0], p1 = v->prev[1];
        float c0 = v->cur[0],  c1 = v->cur[1];
        double frac = v->frac;
        for (int f = 0; f < frames; ++f) {
            float ff = (float)frac;
            tmp[f * 2 + 0] = p0 + (c0 - p0) * ff;
            tmp[f * 2 + 1] = p1 + (c1 - p1) * ff;
            frac += step;
            while (frac >= 1.0) {
                p0 = c0; p1 = c1;
                next_frame(v, v->cur);
                c0 = v->cur[0]; c1 = v->cur[1];
                frac -= 1.0;
            }
        }
        v->prev[0] = p0; v->prev[1] = p1;
        v->cur[0]  = c0; v->cur[1]  = c1;
        v->frac = frac;
    } else if (ch == 1) {
        float p0 = v->prev[0], c0 = v->cur[0];
        double frac = v->frac;
        for (int f = 0; f < frames; ++f) {
            tmp[f] = p0 + (c0 - p0) * (float)frac;
            frac += step;
            while (frac >= 1.0) {
                p0 = c0;
                next_frame(v, v->cur);
                c0 = v->cur[0];
                frac -= 1.0;
            }
        }
        v->prev[0] = p0;
        v->cur[0]  = c0;
        v->frac = frac;
    } else {
        for (int f = 0; f < frames; ++f) {
            float frac = (float)v->frac;
            float *dst = tmp + f * ch;
            for (int c = 0; c < ch; ++c) {
                dst[c] = v->prev[c] + (v->cur[c] - v->prev[c]) * frac;
            }
            v->frac += step;
            while (v->frac >= 1.0) {
                for (int c = 0; c < ch; ++c) v->prev[c] = v->cur[c];
                next_frame(v, v->cur);
                v->frac -= 1.0;
            }
        }
    }
    route_voice(v, tmp, frames);
}

static void engine_pass(CPU *c, int frames, int16_t *out_pcm16) {
    static float tmp[MAX_CH * MAX_PASS_FRAMES];
    uint32_t args[2];

    /* 1. Engine & voice pass-start callbacks (unlocked). */
    for (int i = 0; i < g_nengine_cb; ++i) {
        uint32_t cb = g_engine_cb[i];
        if (cb) {
            args[0] = cb;
            rt_invoke(c, M32(M32(cb)), 1, args); /* OnProcessingPassStart */
        }
    }

    /* OnVoiceProcessingPassStart(BytesRequired): what the voice needs beyond its queue to get through this pass. */
    struct { uint32_t callback, bytes; } starving[MAX_VOICES];
    int nstarving = 0;
    rt_mutex_lock(&g_xa_lock);
    for (int i = 0; i < MAX_VOICES; ++i) {
        Voice *v = g_voices[i];
        if (!v || v->dead || v->kind != V_SOURCE || !v->callback || !v->running) continue;
        const uint64_t need = (uint64_t)(frames * v->ratio * (float)v->rate / (float)g_rate) + 2u;
        uint64_t have = 0;
        for (int k = 0; k < v->queued; ++k) {
            const SourceBuffer *b = queued_buffer(v, k);
            have += b->end - b->pos;
        }
        starving[nstarving].callback = v->callback;
        starving[nstarving++].bytes = have < need ? (uint32_t)((need - have) * (uint64_t)v->bpf) : 0u;
    }
    rt_mutex_unlock(&g_xa_lock);
    for (int i = 0; i < nstarving; ++i) {
        const uint32_t cb = starving[i].callback, vtable = M32(cb);
        args[0] = cb;
        args[1] = starving[i].bytes;
        rt_invoke(c, M32(vtable + 4u * ON_PASS_START), 2, args);
    }

    /* 2. Mix voices under lock. */
    rt_mutex_lock(&g_xa_lock);
    g_nev = 0;
    for (int i = 0; i < MAX_VOICES; ++i) {
        Voice *v = g_voices[i];
        if (v && !v->dead) {
            v->has_audio = 0;
            if (v->acc) memset(v->acc, 0, sizeof(float) * (size_t)(v->in_ch * frames));
        }
    }
    for (int i = 0; i < MAX_VOICES; ++i) {
        Voice *v = g_voices[i];
        if (v && !v->dead && v->kind == V_SOURCE && v->running) mix_source(v, frames, tmp);
    }
    for (int stage = 0; stage < 64; ++stage) {
        for (int i = 0; i < MAX_VOICES; ++i) {
            Voice *v = g_voices[i];
            if (v && !v->dead && v->kind == V_SUBMIX && v->stage == stage && v->has_audio) {
                route_voice(v, v->acc, frames);
            }
        }
    }

    if (g_master && g_master->acc && g_master->has_audio &&
        __atomic_load_n(&g_audio_perf_mode, __ATOMIC_ACQUIRE) < 2 &&
        g_user_master_vol > 0.0001f) {
        /* Downmix to stereo: front pair as it is, centre and surrounds at -3 dB, no LFE. A mono voice plays on both. */
        const Voice *m = g_master;
        const float gain = m->volume * g_user_master_vol * (m->in_ch > 2 ? 0.78f : 1.0f);
        float left[MAX_CH] = {0}, right[MAX_CH] = {0};
        for (int ch = 0; ch < m->in_ch; ++ch) {
            const float full = gain * m->chvol[ch], reduced = 0.707f * full;
            const int side = ch < 2 ? ch : ch == 2 ? 2 : ch == 3 ? 3 : ch & 1;  /* 0 left, 1 right, 2 both, 3 none */
            const float g = ch < 2 ? full : reduced;
            if (side == 0 || side == 2) left[ch] = g;
            if (side == 1 || side == 2 || m->in_ch == 1) right[ch] = g;
        }
        int peak = 0;
        for (int f = 0; f < frames; ++f) {
            const float *in = m->acc + f * m->in_ch;
            float l = 0.0f, r = 0.0f;
            for (int ch = 0; ch < m->in_ch; ++ch) {
                l += in[ch] * left[ch];
                r += in[ch] * right[ch];
            }
            const int il = (int)(xa_soft_limit(l) * 32767.0f), ir = (int)(xa_soft_limit(r) * 32767.0f);
            out_pcm16[2 * f] = (int16_t)il;
            out_pcm16[2 * f + 1] = (int16_t)ir;
            if (abs(il) > peak) peak = abs(il);
            if (abs(ir) > peak) peak = abs(ir);
        }
        extern uint64_t g_xa_mix_passes;
        extern uint64_t g_xa_nonzero_passes;
        extern int      g_xa_max_peak;
        g_xa_mix_passes++;
        if (peak > 16) {
            g_xa_nonzero_passes++;
            if (peak > g_xa_max_peak) g_xa_max_peak = peak;
            if (g_xa_nonzero_passes == 1u) {
                LOG("[xaudio2] First non-zero PCM audio output! (peak=%d / 32767)", peak);
            }
        }
    } else {
        memset(out_pcm16, 0, sizeof(int16_t) * 2u * (size_t)frames);
    }

    static XaEvent events[MAX_EVENTS];
    const int nevents = g_nev;
    memcpy(events, g_ev, sizeof(XaEvent) * (size_t)nevents);
    rt_mutex_unlock(&g_xa_lock);

    /* 3. Fire buffer & engine pass-end callbacks unlocked. */
    for (const XaEvent *e = events; e < events + nevents; ++e) {
        if (e->voice->dead) continue;  /* destroyed by an earlier callback */
        args[0] = e->callback;
        args[1] = e->context;
        rt_invoke(c, M32(M32(e->callback) + 4u * (uint32_t)e->method), e->method == ON_STREAM_END ? 1 : 2, args);
    }
    for (int i = 0; i < g_nengine_cb; ++i) {
        uint32_t cb = g_engine_cb[i];
        if (cb) {
            args[0] = cb;
            rt_invoke(c, M32(M32(cb) + 4u), 1, args); /* OnProcessingPassEnd */
        }
    }

    /* 4. Reclaim destroyed voices. */
    rt_mutex_lock(&g_xa_lock);
    for (int i = 0; i < MAX_VOICES; ++i) {
        Voice *v = g_voices[i];
        if (!v || !v->dead) continue;
        g_voices[i] = NULL;
        while (v->queued) free(queued_buffer(v, --v->queued)->decoded);
        free(v->acc);
        free(v);
    }
    rt_mutex_unlock(&g_xa_lock);
}

#ifdef _WIN32
#define WAVEOUT_BUFS 4
static unsigned __stdcall xa_engine_thread(void *arg) {
    (void)arg;
    GuestThread *gt = rt_thread_alloc(0x7001u);
    if (!gt) return 0;
    rt_set_current_thread(gt);

    int frames = g_rate * PASS_FRAMES_MS / 1000;
    if (frames < 64) frames = 480;
    size_t buf_bytes = (size_t)frames * 2u * sizeof(int16_t);

    HWAVEOUT hwo = NULL;
    WAVEFORMATEX wfx;
    memset(&wfx, 0, sizeof(wfx));
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = (DWORD)g_rate;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = 4;
    wfx.nAvgBytesPerSec = (DWORD)g_rate * 4u;

    WAVEHDR hdrs[WAVEOUT_BUFS];
    int16_t *bufs[WAVEOUT_BUFS];
    memset(hdrs, 0, sizeof(hdrs));
    for (int i = 0; i < WAVEOUT_BUFS; ++i) {
        bufs[i] = (int16_t *)calloc(1, buf_bytes);
    }

    if (waveOutOpen(&hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR) {
        LOG("[xaudio2] WinMM waveOut opened (%d Hz, 2ch, 16-bit PCM)", g_rate);
        for (int i = 0; i < WAVEOUT_BUFS; ++i) {
            hdrs[i].lpData = (LPSTR)bufs[i];
            hdrs[i].dwBufferLength = (DWORD)buf_bytes;
            waveOutPrepareHeader(hwo, &hdrs[i], sizeof(WAVEHDR));
            hdrs[i].dwFlags |= WHDR_DONE;
        }
    } else {
        LOG("[xaudio2] waveOutOpen failed; mixing silently on timer");
        hwo = NULL;
    }

    int cur_buf = 0;
    for (;;) {
        if (!g_running) {
            Sleep(PASS_FRAMES_MS);
            continue;
        }
        if (hwo) {
            int waited = 0;
            while (!(hdrs[cur_buf].dwFlags & WHDR_DONE) && waited < 200) {
                Sleep(1);
                waited++;
            }
            if (!(hdrs[cur_buf].dwFlags & WHDR_DONE)) {
                Sleep(PASS_FRAMES_MS);
                continue;
            }
            engine_pass(&gt->cpu, frames, bufs[cur_buf]);
            waveOutWrite(hwo, &hdrs[cur_buf], sizeof(WAVEHDR));
            cur_buf = (cur_buf + 1) % WAVEOUT_BUFS;
        } else {
            engine_pass(&gt->cpu, frames, bufs[0]);
            Sleep(PASS_FRAMES_MS);
        }
    }
    return 0;
}
#elif defined(FF13_USE_SDL2)
static void *xa_engine_thread_sdl(void *arg) {
    (void)arg;
    GuestThread *gt = rt_thread_alloc(0x7001u);
    if (!gt) return NULL;
    rt_set_current_thread(gt);

    /* CreateMasteringVoice runs on T1 (pinned to big cores), so pthread_create inherits
     * that big-core mask on Linux/Android. Unpin the audio mixer so the scheduler can place
     * it on any idle core instead of fighting T1 + DxvkCsThread on 2-big-core SoCs. */
    rt_affinity_allow_all_cores();

    /* Elevate audio mixer thread priority so shader compiler & guest threads don't starve AAudio. */
    setpriority(PRIO_PROCESS, 0, -10);

    int frames = g_rate * PASS_FRAMES_MS / 1000;
    if (frames < 64) frames = 480;
    size_t buf_bytes = (size_t)frames * 2u * sizeof(int16_t);
    int16_t *pcm = (int16_t *)calloc(1, buf_bytes);

    SDL_AudioSpec want, have;
    memset(&want, 0, sizeof(want));
    want.freq = g_rate;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;
    SDL_AudioDeviceID dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    int dev_paused = 1; /* SDL opens devices paused */
    if (dev != 0) {
        LOG("[xaudio2] SDL2/AAudio device opened (%d Hz, %d ch, 16-bit PCM, burst=%u, queue=200ms)",
            have.freq, have.channels, (unsigned)have.samples);
    } else {
        LOG("[xaudio2] SDL_OpenAudioDevice failed (%s); mixing silently on timer", SDL_GetError());
    }

    struct timespec slp = { 0, PASS_FRAMES_MS * 1000000L };
    struct timespec slp1 = { 0, 2000000L };
    int need_fade_in = 1;
    for (;;) {
        const int paused = __atomic_load_n(&g_audio_paused, __ATOMIC_ACQUIRE);
        if (dev != 0 && paused != dev_paused) {
            if (paused) SDL_ClearQueuedAudio(dev);
            SDL_PauseAudioDevice(dev, paused);
            dev_paused = paused;
        }
        if (!g_running || paused) {
            need_fade_in = 1;
            nanosleep(&slp, NULL);
            continue;
        }
        if (dev != 0) {
            /* Keep ~200 ms (20 x 10ms passes) buffered ahead to absorb battle/shader CPU spikes. */
            Uint32 queued = SDL_GetQueuedAudioSize(dev);
            while (queued > (Uint32)(buf_bytes * 20u) &&
                   !__atomic_load_n(&g_audio_paused, __ATOMIC_ACQUIRE)) {
                nanosleep(&slp1, NULL);
                queued = SDL_GetQueuedAudioSize(dev);
            }
            if (__atomic_load_n(&g_audio_paused, __ATOMIC_ACQUIRE)) {
                need_fade_in = 1;
                continue;
            }
            if (queued == 0u) need_fade_in = 1;
            engine_pass(&gt->cpu, frames, pcm);
            if (need_fade_in) {
                int ramp = frames < 240 ? frames : 240; /* 5 ms anti-pop ramp after underrun/resume */
                for (int f = 0; f < ramp; ++f) {
                    float w = (float)f / (float)ramp;
                    pcm[2 * f + 0] = (int16_t)((float)pcm[2 * f + 0] * w);
                    pcm[2 * f + 1] = (int16_t)((float)pcm[2 * f + 1] * w);
                }
                need_fade_in = 0;
            }
            SDL_QueueAudio(dev, pcm, (Uint32)buf_bytes);
        } else {
            engine_pass(&gt->cpu, frames, pcm);
            nanosleep(&slp, NULL);
        }
    }
    return NULL;
}
#endif

/* The first mastering voice starts the mixer; it runs until the process ends. */
static void engine_start_thread(void) {
    if (g_thread_started++) return;
#ifdef _WIN32
    HANDLE th = (HANDLE)_beginthreadex(NULL, 0, xa_engine_thread, NULL, 0, NULL);
    if (th) CloseHandle(th);
#elif defined(FF13_USE_SDL2)
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 4u * 1024u * 1024u);
    if (pthread_create(&th, &attr, xa_engine_thread_sdl, NULL) == 0) {
        pthread_detach(th);
    }
    pthread_attr_destroy(&attr);
#endif
}

/* ---- Voices ---- */
static Voice *voice_new(int kind, int channels, int rate, uint32_t flags) {
    Voice *v = (Voice *)calloc(1, sizeof(Voice));
    if (!v) rt_fatal("out of memory for an XAudio2 voice");
    *v = (Voice){ .kind = kind, .flags = flags, .in_ch = channels, .rate = rate, .volume = 1.0f, .ratio = 1.0f };
    if (channels < 1) v->in_ch = 2;
    if (channels > MAX_CH) v->in_ch = MAX_CH;
    if (!rate) v->rate = g_rate;
    for (float *vol = v->chvol; vol < v->chvol + MAX_CH; ++vol) *vol = 1.0f;
    if (kind != V_SOURCE) v->acc = (float *)calloc((size_t)v->in_ch * MAX_PASS_FRAMES, sizeof(float));

    rt_mutex_lock(&g_xa_lock);
    int slot = 0;
    while (slot < MAX_VOICES && g_voices[slot]) slot++;
    if (slot < MAX_VOICES) g_voices[slot] = v;
    else LOG("[xaudio2] more than %d voices: a new one stays silent", MAX_VOICES);
    rt_mutex_unlock(&g_xa_lock);
    return v;
}

/* XAUDIO2_VOICE_SENDS is { SendCount, pSends }, each send { Flags, pOutputVoice }. NULL selects the mastering voice. */
static void set_sends(Voice *v, uint32_t sends) {
    const uint32_t count = sends ? M32(sends) : 0u, list = sends ? M32(sends + 4u) : 0u;
    v->nsends = count < MAX_SENDS ? (int)count : MAX_SENDS;
    for (int i = 0; i < v->nsends; ++i) {
        v->send[i] = (Voice *)xa_com_host(M32(list + 8u * (uint32_t)i + 4u));
    }
    memset(v->matrix_set, 0, sizeof(v->matrix_set));
}

#define XV ((Voice *)xa_com_host(ARG(0)))

SHIM(xv_GetVoiceDetails) {
    Voice *v = XV;
    uint32_t p = ARG(1);
    if (v && p) {
        M32(p + 0u) = v->flags;
        M32(p + 4u) = (uint32_t)v->in_ch;
        M32(p + 8u) = (uint32_t)v->rate;
    }
    RET(0u, 2);
}
SHIM(xv_SetOutputVoices) {
    Voice *v = XV;
    if (v) { rt_mutex_lock(&g_xa_lock); set_sends(v, ARG(1)); rt_mutex_unlock(&g_xa_lock); }
    RET(0u, 2);
}
SHIM(xv_SetEffectChain)          { RET(0u, 2); }
SHIM(xv_EnableEffect)            { Voice *v = XV; if (v && ARG(1) == 0u) v->reverb_off = 0; RET(0u, 3); }
SHIM(xv_DisableEffect)           { Voice *v = XV; if (v && ARG(1) == 0u) v->reverb_off = 1; RET(0u, 3); }
SHIM(xv_GetEffectState)          { if (ARG(2)) M32(ARG(2)) = 1u; RET(0u, 3); }
/* The game plays most effects twice: directly, and through a mono submix voice with a reverb at 50 % WetDryMix and a
 * room 50 dB down. What is left of that is half the sound, so WetDryMix is all that matters here. */
#define REVERB_PARAMS_SIZE 52u  /* XAUDIO2FX_REVERB_PARAMETERS of XAudio2 2.7, packed */
SHIM(xv_SetEffectParameters) {
    Voice *v = XV;
    const uint32_t p = ARG(2);
    if (v && ARG(1) == 0u && ARG(3) == REVERB_PARAMS_SIZE && rt_mem_is_valid_ptr(p, REVERB_PARAMS_SIZE)) {
        const float wet = MF32(p);
        static uint32_t s_seen[2];
        if (s_seen[0] != M32(p) || s_seen[1] != M32(p + 24u)) {
            static uint32_t s_lines = 0;
            if (++s_lines <= 16u) {
                LOG("[xaudio2] reverb: wet %.0f%%, room %.0f dB, reflections %.0f dB, reverb %.0f dB, decay %.1f s",
                    wet, MF32(p + 24u), MF32(p + 32u), MF32(p + 36u), MF32(p + 40u));
            }
            s_seen[0] = M32(p);
            s_seen[1] = M32(p + 24u);
        }
        v->reverb_wet = wet >= 0.0f && wet <= 100.0f ? wet : 0.0f;
    }
    RET(0u, 5);
}
SHIM(xv_GetEffectParameters)     { if (ARG(2) && ARG(3)) memset(MEM + ARG(2), 0, ARG(3)); RET(0u, 4); }
SHIM(xv_SetFilterParameters)     { RET(0u, 3); }
SHIM(xv_GetFilterParameters)     { if (ARG(1)) { M32(ARG(1)) = 0u; MF32(ARG(1) + 4u) = 1.0f; MF32(ARG(1) + 8u) = 1.0f; } RET(0u, 2); }
SHIM(xv_SetOutputFilterParams)   { RET(0u, 4); }
SHIM(xv_GetOutputFilterParams)   { if (ARG(2)) { M32(ARG(2)) = 0u; MF32(ARG(2) + 4u) = 1.0f; MF32(ARG(2) + 8u) = 1.0f; } RET(0u, 3); }
SHIM(xv_SetVolume)               { Voice *v = XV; if (v) v->volume = ARGF(1); RET(0u, 3); }
SHIM(xv_GetVolume)               { Voice *v = XV; if (v && ARG(1)) MF32(ARG(1)) = v->volume; RET(0u, 2); }
SHIM(xv_SetChannelVolumes) {
    Voice *v = XV;
    const uint32_t count = ARG(1) < MAX_CH ? ARG(1) : MAX_CH;
    if (v && ARG(2)) memcpy(v->chvol, MEM + ARG(2), count * sizeof(float));
    RET(0u, 4);
}
SHIM(xv_GetChannelVolumes) {
    const Voice *v = XV;
    const uint32_t count = ARG(1) < MAX_CH ? ARG(1) : MAX_CH;
    if (v && ARG(2)) memcpy(MEM + ARG(2), v->chvol, count * sizeof(float));
    RET(0u, 3);
}
/* Index of the send that pDestinationVoice selects, or -1. XAudio2 accepts NULL when the voice has
 * exactly one send; bink2w32 always passes NULL (0x04018970 / 0x04018A80), so every
 * BinkSetSpeakerVolumes() after the first one depends on it. */
static int find_send(const Voice *v, uint32_t dest_va, const Voice *d) {
    if (!dest_va) return v->nsends == 1 ? 0 : -1;
    if (!d) return -1;
    for (int i = 0; i < v->nsends; ++i) if (v->send[i] == d) return i;
    return -1;
}
SHIM(xv_SetOutputMatrix) {
    Voice *v = XV, *d = (Voice *)xa_com_host(ARG(1));
    uint32_t sc = ARG(2), dc = ARG(3), m = ARG(4);
    if (v && m) {
        rt_mutex_lock(&g_xa_lock);
        if (!v->nsends && v->kind != V_MASTER) {
            v->send[0] = g_master;
            v->nsends = 1;
        }
        int idx = find_send(v, ARG(1), d);
        if (idx >= 0 && sc <= MAX_CH && dc <= MAX_CH) {
            memset(v->matrix[idx], 0, sizeof(v->matrix[idx]));
            for (uint32_t k = 0; k < sc * dc; ++k) v->matrix[idx][k] = MF32(m + 4u * k);
            static uint32_t s_movie_matrix = 0;
            if (!v->callback && s_movie_matrix < 48u) {
                /* Movie (callback-less) voices only: per-output gain summed over source channels. */
                float out[MAX_CH] = {0};
                for (uint32_t k = 0; k < sc * dc; ++k) out[k / sc] += v->matrix[idx][k];
                s_movie_matrix++;
                LOG("[xaudio2] movie voice 0x%08X matrix %u->%u (%s): FL=%.2f FR=%.2f C=%.2f LFE=%.2f BL=%.2f BR=%.2f",
                    v->guest, sc, dc, v->matrix_set[idx] ? "update" : "initial",
                    out[0], out[1], out[2], out[3], out[4], out[5]);
            }
            v->matrix_set[idx] = 1;
        }
        rt_mutex_unlock(&g_xa_lock);
    }
    RET(0u, 6);
}
SHIM(xv_GetOutputMatrix) {
    const Voice *v = XV;
    const uint32_t sources = ARG(2), outputs = ARG(3), matrix = ARG(4);
    if (v && matrix && sources <= MAX_CH && outputs <= MAX_CH) {
        const int send = find_send(v, ARG(1), (const Voice *)xa_com_host(ARG(1)));
        const float *set = send >= 0 && v->matrix_set[send] ? v->matrix[send] : NULL;
        for (uint32_t k = 0; k < sources * outputs; ++k) {
            MF32(matrix + 4u * k) = set ? set[k] : default_gain((int)(k % sources), (int)(k / sources), (int)sources, (int)outputs);
        }
    }
    RET(0u, 5);
}
/* The mixer may be using the voice, so engine_pass() frees it. From here on no other voice sends to it. */
SHIM(xv_DestroyVoice) {
    Voice *gone = XV;
    if (gone) {
        rt_mutex_lock(&g_xa_lock);
        gone->dead = 1;
        if (g_master == gone) g_master = NULL;
        for (Voice **slot = g_voices; slot < g_voices + MAX_VOICES; ++slot) {
            const int sends = *slot ? (*slot)->nsends : 0;
            for (int k = 0; k < sends; ++k) {
                if ((*slot)->send[k] == gone) (*slot)->send[k] = NULL;
            }
        }
        rt_mutex_unlock(&g_xa_lock);
    }
    uint32_t refs;
    xa_com_release(ARG(0), &refs);
    RET(0u, 1);
}

SHIM(xs_Start) { Voice *v = XV; if (v) v->running = 1; RET(0u, 3); }
SHIM(xs_Stop)  { Voice *v = XV; if (v) v->running = 0; RET(0u, 3); }
SHIM(xs_SubmitSourceBuffer) {
    Voice *v = XV;
    uint32_t b = ARG(1);
    if (!v || !b || !rt_mem_is_valid_ptr(b, 36u)) RET(0x88960001u, 3);

    SourceBuffer nb = {0};
    memcpy(&nb.desc, MEM + b, sizeof(nb.desc));

    /* Snapshot immutable voice format fields and decode MS-ADPCM OUTSIDE g_xa_lock so large
     * BGM/SFX submissions never block the real-time mixer thread. */
    int fmt, block_align, spb, in_ch, ncoef, bpf;
    uint8_t coef_copy[64];
    rt_mutex_lock(&g_xa_lock);
    if (v->dead || v->queued >= MAX_QUEUE) { rt_mutex_unlock(&g_xa_lock); RET(0x88960001u, 3); }
    fmt = v->fmt;
    block_align = v->block_align;
    spb = v->spb;
    in_ch = v->in_ch;
    ncoef = v->ncoef;
    bpf = v->bpf;
    memcpy(coef_copy, v->adpcm_coef, sizeof(coef_copy));
    rt_mutex_unlock(&g_xa_lock);

    if (fmt == FMT_ADPCM && block_align && spb) {
        if (nb.desc.AudioBytes && rt_mem_is_valid_ptr(nb.desc.pAudioData, nb.desc.AudioBytes)) {
            const uint32_t blocks = nb.desc.AudioBytes / (uint32_t)block_align;
            const size_t block_samples = (size_t)spb * (size_t)in_ch;
            nb.frames = blocks * (uint32_t)spb;
            nb.decoded = (int16_t *)malloc(sizeof(int16_t) * block_samples * blocks + 4u);
            for (uint32_t i = 0; nb.decoded && i < blocks; ++i) {
                adpcm_block_raw(in_ch, spb, ncoef, (const int16_t *)coef_copy,
                                MEM + nb.desc.pAudioData + i * (uint32_t)block_align, nb.decoded + i * block_samples);
            }
        }
    } else if (fmt != FMT_NONE && bpf) {
        nb.frames = nb.desc.AudioBytes / (uint32_t)bpf;
    }
    /* PlayLength 0 means "to the end", and so does LoopLength 0 with a loop count. */
    const uint32_t play_end = nb.desc.PlayLength ? nb.desc.PlayBegin + nb.desc.PlayLength : nb.frames;
    nb.pos = nb.desc.PlayBegin < nb.frames ? nb.desc.PlayBegin : nb.frames;
    nb.end = play_end < nb.frames ? play_end : nb.frames;
    nb.loops_left = nb.desc.LoopCount;
    if (nb.desc.LoopCount && !nb.desc.LoopLength) nb.desc.LoopLength = nb.end - nb.desc.LoopBegin;

    rt_mutex_lock(&g_xa_lock);
    if (v->dead || v->queued >= MAX_QUEUE) {
        rt_mutex_unlock(&g_xa_lock);
        free(nb.decoded);
        RET(0x88960001u, 3);
    }
    *queued_buffer(v, v->queued++) = nb;
    extern uint64_t g_xa_submits;
    if (++g_xa_submits <= 4u) {
        LOG("[xaudio2] SubmitSourceBuffer #%llu (fmt=%d bytes=%u nframes=%u)",
            (unsigned long long)g_xa_submits, fmt, nb.desc.AudioBytes, nb.frames);
    }
    rt_mutex_unlock(&g_xa_lock);
    RET(0u, 3);
}
/* Drops what has not started. The buffer that is playing stays, unless the voice is stopped. Dropped buffers still report
 * OnBufferEnd on the next pass, but no OnStreamEnd. */
SHIM(xs_FlushSourceBuffers) {
    Voice *v = XV;
    if (v) {
        rt_mutex_lock(&g_xa_lock);
        for (int k = v->running ? 1 : 0; k < v->queued; ++k) {
            SourceBuffer *b = queued_buffer(v, k);
            b->loops_left = 0;
            b->pos = b->end;
            b->desc.Flags &= ~END_OF_STREAM;
        }
        rt_mutex_unlock(&g_xa_lock);
    }
    RET(0u, 1);
}
SHIM(xs_Discontinuity) { RET(0u, 1); }
SHIM(xs_ExitLoop) {
    Voice *v = XV;
    if (v) {
        rt_mutex_lock(&g_xa_lock);
        if (v->queued) queued_buffer(v, 0)->loops_left = 0;
        rt_mutex_unlock(&g_xa_lock);
    }
    RET(0u, 2);
}
SHIM(xs_GetState) {
    Voice *v = XV;
    uint32_t s = ARG(1);
    if (v && s) {
        rt_mutex_lock(&g_xa_lock);
        M32(s + 0u)  = v->queued ? queued_buffer(v, 0)->desc.pContext : 0u;
        M32(s + 4u)  = (uint32_t)v->queued;
        M32(s + 8u)  = (uint32_t)v->played;
        M32(s + 12u) = (uint32_t)(v->played >> 32);
        rt_mutex_unlock(&g_xa_lock);
    }
    RET(0u, 2);
}
SHIM(xs_SetFrequencyRatio) {
    Voice *v = XV;
    if (v) {
        const float lowest = 1.0f / 1024.0f;  /* XAUDIO2_MIN_FREQ_RATIO */
        const float ratio = fmaxf(ARGF(1), lowest);
        v->ratio = v->max_ratio > 0.0f ? fminf(ratio, v->max_ratio) : ratio;
    }
    RET(0u, 3);
}
SHIM(xs_GetFrequencyRatio)  { Voice *v = XV; if (v && ARG(1)) MF32(ARG(1)) = v->ratio; RET(0u, 2); }
SHIM(xs_SetSourceSampleRate){ Voice *v = XV; if (v && ARG(1)) v->rate = (int)ARG(1); RET(0u, 2); }
#undef XV

#define VOICE_BASE_FNS \
    shim_xv_GetVoiceDetails, shim_xv_SetOutputVoices, shim_xv_SetEffectChain, shim_xv_EnableEffect, \
    shim_xv_DisableEffect, shim_xv_GetEffectState, shim_xv_SetEffectParameters, shim_xv_GetEffectParameters, \
    shim_xv_SetFilterParameters, shim_xv_GetFilterParameters, shim_xv_SetOutputFilterParams, \
    shim_xv_GetOutputFilterParams, shim_xv_SetVolume, shim_xv_GetVolume, \
    shim_xv_SetChannelVolumes, shim_xv_GetChannelVolumes, shim_xv_SetOutputMatrix, shim_xv_GetOutputMatrix, \
    shim_xv_DestroyVoice

static const ShimFn k_src_fns[] = {
    VOICE_BASE_FNS,
    shim_xs_Start, shim_xs_Stop, shim_xs_SubmitSourceBuffer, shim_xs_FlushSourceBuffers,
    shim_xs_Discontinuity, shim_xs_ExitLoop, shim_xs_GetState, shim_xs_SetFrequencyRatio,
    shim_xs_GetFrequencyRatio, shim_xs_SetSourceSampleRate
};
static const ShimFn k_sub_fns[] = { VOICE_BASE_FNS };

/* ---- IXAudio2 (16 COM slots) ---- */
SHIM(xa_qi)      { if (ARG(2)) M32(ARG(2)) = ARG(0); xa_com_addref(ARG(0)); RET(0u, 3); }
SHIM(xa_addref)  { RET(xa_com_addref(ARG(0)), 1); }
SHIM(xa_release) { uint32_t left; if (xa_com_release(ARG(0), &left)) g_running = 0; RET(left, 1); }
SHIM(xa_GetDeviceCount) { if (ARG(1)) M32(ARG(1)) = 1u; RET(0u, 2); }
SHIM(xa_GetDeviceDetails) {
    uint32_t d = ARG(2);
    if (d) {
        memset(MEM + d, 0, 1068);
        const char *id = "FF13_WINMM", *name = "FF13 Recomp Speakers";
        for (int i = 0; id[i]; ++i) M16(d + 2u * (uint32_t)i) = (uint8_t)id[i];
        for (int i = 0; name[i]; ++i) M16(d + 512u + 2u * (uint32_t)i) = (uint8_t)name[i];
        M32(d + 1024u) = 0xFu; /* GlobalDefaultDevice */
        uint32_t f = d + 1028u;
        /* The device this mixer presents is the mastering voice (5.1 for FF13), downmixed to stereo in
         * engine_pass(). bink2w32 (0x04018B80) truncates speaker routing to this channel count; reporting
         * 2 silenced the movies' center track, which carries the dialogue. */
        uint32_t ch = 2u;
        rt_mutex_lock(&g_xa_lock);
        if (g_master) ch = (uint32_t)g_master->in_ch;
        rt_mutex_unlock(&g_xa_lock);
        M16(f + 0u) = 0xFFFEu;
        M16(f + 2u) = (uint16_t)ch;
        M32(f + 4u) = (uint32_t)g_rate;
        M32(f + 8u) = (uint32_t)g_rate * ch * 4u;
        M16(f + 12u) = (uint16_t)(ch * 4u);
        M16(f + 14u) = 32u;
        M16(f + 16u) = 22u;
        M16(f + 18u) = 32u;
        M32(f + 20u) = (ch == 6u) ? 0x3Fu : (1u << ch) - 1u; /* 5.1 = FL|FR|FC|LFE|BL|BR */
        static const uint8_t k_float_guid[16] = {
            3, 0, 0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71
        };
        memcpy(MEM + f + 24u, k_float_guid, 16u);
        static uint32_t s_details = 0;
        if (++s_details <= 4u) LOG("[xaudio2] GetDeviceDetails #%u -> %u ch (caller 0x%08X)", s_details, ch, M32(c->r[4]));
    }
    RET(0u, 3);
}
SHIM(xa_Initialize) { RET(0u, 3); }
SHIM(xa_RegisterForCallbacks) {
    if (g_nengine_cb < 16 && ARG(1)) g_engine_cb[g_nengine_cb++] = ARG(1);
    RET(0u, 2);
}
SHIM(xa_UnregisterForCallbacks) {
    int at = 0;
    while (at < g_nengine_cb && g_engine_cb[at] != ARG(1)) ++at;
    if (at < g_nengine_cb) g_engine_cb[at] = g_engine_cb[--g_nengine_cb];
    RET(0u, 2);
}
/* Gives a new voice its COM object and hands that to the game. */
static void publish_voice(Voice *v, uint32_t vtable, uint32_t out_va) {
    v->guest = xa_com_new(vtable, v);
    if (out_va) M32(out_va) = v->guest;
}

SHIM(xa_CreateSourceVoice) {
    const uint32_t format = ARG(2);
    if (!ARG(1) || !format) RET(0x80070057u, 8);  /* E_INVALIDARG */
    Voice *v = voice_new(V_SOURCE, 0, 0, ARG(3));
    rt_mutex_lock(&g_xa_lock);
    set_voice_format(v, format);
    v->callback = ARG(5);
    v->max_ratio = ARGF(4);
    set_sends(v, ARG(6));
    rt_mutex_unlock(&g_xa_lock);
    publish_voice(v, g_vt_src, ARG(1));
    static uint32_t s_cnt = 0;
    if (++s_cnt <= 16u) {
        LOG("[xaudio2] CreateSourceVoice #%u (%d ch, %d Hz, fmt=%d, cb=0x%08X) -> 0x%08X",
            s_cnt, v->in_ch, v->rate, v->fmt, v->callback, v->guest);
    }
    RET(0u, 8);
}
SHIM(xa_CreateSubmixVoice) {
    Voice *v = voice_new(V_SUBMIX, (int)ARG(2), (int)ARG(3), ARG(4));
    rt_mutex_lock(&g_xa_lock);
    v->stage = (int)(ARG(5) < 64u ? ARG(5) : 63u);
    set_sends(v, ARG(6));
    rt_mutex_unlock(&g_xa_lock);
    publish_voice(v, g_vt_sub, ARG(1));
    LOG("[xaudio2] CreateSubmixVoice(%d ch, %d Hz, stage=%d) -> 0x%08X", v->in_ch, v->rate, v->stage, v->guest);
    RET(0u, 8);
}
SHIM(xa_CreateMasteringVoice) {
    if (ARG(3)) g_rate = (int)ARG(3);  /* 0 for channels or rate: XAudio2 picks the device's */
    Voice *v = g_master = voice_new(V_MASTER, (int)ARG(2), g_rate, ARG(4));
    publish_voice(v, g_vt_mst, ARG(1));
    LOG("[xaudio2] CreateMasteringVoice(%d ch, %d Hz) -> 0x%08X", v->in_ch, g_rate, v->guest);
    g_running = 1;
    engine_start_thread();
    RET(0u, 7);
}
SHIM(xa_StartEngine)         { g_running = 1; engine_start_thread(); RET(0u, 1); }
SHIM(xa_StopEngine)          { g_running = 0; RET(0u, 1); }
SHIM(xa_CommitChanges)       { RET(0u, 2); }
SHIM(xa_GetPerformanceData)  { if (ARG(1)) memset(MEM + ARG(1), 0, 64); RET(0u, 2); }
SHIM(xa_SetDebugConfiguration){ RET(0u, 3); }

static const ShimFn k_xa_fns[] = {
    shim_xa_qi, shim_xa_addref, shim_xa_release,
    shim_xa_GetDeviceCount, shim_xa_GetDeviceDetails, shim_xa_Initialize,
    shim_xa_RegisterForCallbacks, shim_xa_UnregisterForCallbacks,
    shim_xa_CreateSourceVoice, shim_xa_CreateSubmixVoice, shim_xa_CreateMasteringVoice,
    shim_xa_StartEngine, shim_xa_StopEngine, shim_xa_CommitChanges,
    shim_xa_GetPerformanceData, shim_xa_SetDebugConfiguration
};

/* ---- IClassFactory for CoGetClassObject(CLSID_XAudio2, IID_IClassFactory) ---- */
static void ensure_xa_vtables(void);

SHIM(cf_qi)      { if (ARG(2)) M32(ARG(2)) = ARG(0); xa_com_addref(ARG(0)); RET(0u, 3); }
SHIM(cf_addref)  { RET(xa_com_addref(ARG(0)), 1); }
SHIM(cf_release) { uint32_t left; xa_com_release(ARG(0), &left); RET(left, 1); }
SHIM(cf_create_instance) {
    uint32_t ppv = ARG(3);
    ensure_xa_vtables();
    uint32_t obj = xa_com_new(g_vt_xa, NULL);
    g_running = 1;
    if (ppv) M32(ppv) = obj;
    LOG("[xaudio2] IClassFactory::CreateInstance -> IXAudio2 0x%08X", obj);
    RET(0u /* S_OK */, 4);
}
SHIM(cf_lock_server) { RET(0u, 2); }

static const ShimFn k_cf_fns[] = {
    shim_cf_qi, shim_cf_addref, shim_cf_release, shim_cf_create_instance, shim_cf_lock_server
};

/* ---- XAPO / CLSID_AudioReverb / CLSID_AudioVolumeMeter stub ---- */
SHIM(fx_qi)      { if (ARG(2)) M32(ARG(2)) = ARG(0); xa_com_addref(ARG(0)); RET(0u, 3); }
SHIM(fx_addref)  { RET(xa_com_addref(ARG(0)), 1); }
SHIM(fx_release) { uint32_t left; xa_com_release(ARG(0), &left); RET(left, 1); }
SHIM(fx_stub)    { RET(0u, 1); }

static const ShimFn k_fx_fns[] = {
    shim_fx_qi, shim_fx_addref, shim_fx_release,
    shim_fx_stub, shim_fx_stub, shim_fx_stub, shim_fx_stub, shim_fx_stub
};

static void ensure_xa_vtables(void) {
    ensure_xa_lock();
    if (g_vt_xa) return;
    g_vt_xa  = xa_com_make_vtbl("IXAudio2",              k_xa_fns,  (uint32_t)(sizeof(k_xa_fns)  / sizeof(k_xa_fns[0])));
    g_vt_cf  = xa_com_make_vtbl("IClassFactory(XAudio2)",k_cf_fns,  (uint32_t)(sizeof(k_cf_fns)  / sizeof(k_cf_fns[0])));
    g_vt_src = xa_com_make_vtbl("IXAudio2SourceVoice",   k_src_fns, (uint32_t)(sizeof(k_src_fns) / sizeof(k_src_fns[0])));
    g_vt_sub = xa_com_make_vtbl("IXAudio2SubmixVoice",   k_sub_fns, (uint32_t)(sizeof(k_sub_fns) / sizeof(k_sub_fns[0])));
    g_vt_mst = xa_com_make_vtbl("IXAudio2MasteringVoice",k_sub_fns, (uint32_t)(sizeof(k_sub_fns) / sizeof(k_sub_fns[0])));
    g_vt_fx  = xa_com_make_vtbl("IXAudio2FX",            k_fx_fns,  (uint32_t)(sizeof(k_fx_fns)  / sizeof(k_fx_fns[0])));
}

int rt_xaudio2_cocreate(uint32_t rclsid_va, uint32_t riid_va, uint32_t ppv_va, uint32_t *out_hr) {
    (void)riid_va;
    if (guid_match(rclsid_va, k_clsid_xaudio2_27) || guid_match(rclsid_va, k_clsid_xaudio2_27_dbg)) {
        ensure_xa_vtables();
        uint32_t obj = xa_com_new(g_vt_xa, NULL);
        g_running = 1;
        if (ppv_va) M32(ppv_va) = obj;
        LOG("[xaudio2] CoCreateInstance(CLSID_XAudio2_27) -> 0x%08X (S_OK)", obj);
        if (out_hr) *out_hr = 0u;
        return 1;
    }
    if (guid_match(rclsid_va, k_clsid_audio_reverb) || guid_match(rclsid_va, k_clsid_audio_volmeter)) {
        ensure_xa_vtables();
        uint32_t obj = xa_com_new(g_vt_fx, NULL);
        if (ppv_va) M32(ppv_va) = obj;
        LOG("[xaudio2] CoCreateInstance(CLSID_AudioReverb/FX) -> 0x%08X (S_OK)", obj);
        if (out_hr) *out_hr = 0u;
        return 1;
    }
    return 0;
}

int rt_xaudio2_get_class_object(uint32_t rclsid_va, uint32_t riid_va, uint32_t ppv_va, uint32_t *out_hr) {
    (void)riid_va;
    if (guid_match(rclsid_va, k_clsid_xaudio2_27) || guid_match(rclsid_va, k_clsid_xaudio2_27_dbg)) {
        ensure_xa_vtables();
        uint32_t cf = xa_com_new(g_vt_cf, NULL);
        if (ppv_va) M32(ppv_va) = cf;
        LOG("[xaudio2] CoGetClassObject(CLSID_XAudio2_27) -> IClassFactory 0x%08X (S_OK)", cf);
        if (out_hr) *out_hr = 0u;
        return 1;
    }
    return 0;
}

uint64_t g_xa_submits = 0;
uint64_t g_xa_mix_passes = 0;
uint64_t g_xa_nonzero_passes = 0;
int      g_xa_max_peak = 0;

void rt_xaudio2_dump_stats(void) {
    rt_log("[xaudio2] Audio summary: submits=%llu mix_passes=%llu nonzero_passes=%llu max_peak=%d/32767",
           (unsigned long long)g_xa_submits,
           (unsigned long long)g_xa_mix_passes,
           (unsigned long long)g_xa_nonzero_passes,
           g_xa_max_peak);
}
