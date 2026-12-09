#include "mb_revoice.h"

#include "pico/stdlib.h"

#include <math.h>

#define PHASE_BITS     28
#define PHASE_MASK     ((1u << PHASE_BITS) - 1u)
#define NYQUIST_INC    (1u << (PHASE_BITS - 1))
#define MOD_SHIFT      14
#define FB_SHIFT_BASE  7
#define MIN_PERIOD     4
#define AUDIO_RATE_ENV 200
#define XFADE_LEN      64
#define SLEW_SHIFT     5         /* ~0.6 ms one-pole on level changes, since a step on a smooth tone clicks */
#define CAL_PERIOD     145       /* ~440 Hz at the Apple II clock */
#define CAL_LEN        2048
#define CAL_SETTLE     256
#define AY_STEPS       16
#define FILTER_MAX     (1 << 18)
#define FILTER_K       1.41421f   /* 1/Q for a flat (Butterworth) low-pass */
#define FILTER_MAX_W   0.45f
#define FADE_IN_LEN    50
#define HANDOFF_LEN    750
#define RING_MUL       22
#define ONSET_UP       10293
#define ONSET_VOL_RISE 3
#define MERGE_LEN      320        /* a start this soon after the last is the same note written across two buffers */

enum { ROUTE_PASS = 0, ROUTE_FM = 1 };

static const uint8_t MOD_SRC[8][REVOICE_OPS] = {
    { 0, 0x1, 0x2, 0x4 },
    { 0, 0,   0x3, 0x4 },
    { 0, 0,   0x2, 0x5 },
    { 0, 0x1, 0,   0x6 },
    { 0, 0x1, 0,   0x4 },
    { 0, 0x1, 0x1, 0x1 },
    { 0, 0x1, 0,   0   },
    { 0, 0,   0,   0   },
};
static const uint8_t CARRIERS[8] = { 0x8, 0x8, 0x8, 0x8, 0xA, 0xE, 0xE, 0xF };

typedef struct {
    revoice_patch patch;
    union {
        struct {
            uint32_t phase[REVOICE_OPS];
            uint32_t inc[REVOICE_OPS];
            uint16_t lvl[REVOICE_OPS];
            int32_t  fb[2];
        };
        struct {
            const revoice_zone *zone, *old_zone;
            uint32_t pos, step, old_pos, old_step;
            int32_t  old_scale, old_fade;
            uint16_t since;
        };
    };
    uint32_t pwm_phase, pwm_inc;
    int32_t  lpf;
    int32_t  scale;
    int32_t  mod;
    int32_t  scale_step[AY_STEPS];
    uint16_t mod_step[AY_STEPS];
    uint16_t period;
    uint8_t  route;
    uint8_t  xfade;
    uint8_t  last_vol;
    float    ic1, ic2;
    float    a1, a2, a3;
} voice;

static const int16_t sine_q[256] = {
      101,   302,   503,   704,   905,  1106,  1307,  1507,  1708,  1909,  2110,  2310,
     2511,  2711,  2911,  3112,  3312,  3512,  3712,  3911,  4111,  4310,  4509,  4708,
     4907,  5106,  5305,  5503,  5701,  5899,  6096,  6294,  6491,  6688,  6885,  7081,
     7277,  7473,  7669,  7864,  8059,  8254,  8448,  8642,  8836,  9030,  9223,  9416,
     9608,  9800,  9992, 10183, 10374, 10564, 10754, 10944, 11133, 11322, 11511, 11699,
    11886, 12074, 12260, 12446, 12632, 12817, 13002, 13187, 13370, 13554, 13736, 13919,
    14101, 14282, 14462, 14643, 14822, 15001, 15180, 15358, 15535, 15712, 15888, 16063,
    16238, 16413, 16586, 16759, 16932, 17104, 17275, 17445, 17615, 17784, 17953, 18121,
    18288, 18454, 18620, 18785, 18950, 19113, 19276, 19438, 19600, 19761, 19921, 20080,
    20238, 20396, 20553, 20709, 20865, 21019, 21173, 21326, 21479, 21630, 21781, 21930,
    22079, 22227, 22375, 22521, 22667, 22812, 22956, 23099, 23241, 23382, 23522, 23662,
    23801, 23938, 24075, 24211, 24346, 24480, 24613, 24746, 24877, 25007, 25137, 25265,
    25393, 25519, 25645, 25770, 25893, 26016, 26138, 26259, 26378, 26497, 26615, 26732,
    26848, 26962, 27076, 27189, 27300, 27411, 27521, 27629, 27737, 27843, 27949, 28053,
    28157, 28259, 28360, 28460, 28560, 28658, 28755, 28850, 28945, 29039, 29131, 29223,
    29313, 29403, 29491, 29578, 29664, 29749, 29832, 29915, 29997, 30077, 30156, 30234,
    30311, 30387, 30462, 30535, 30607, 30679, 30749, 30818, 30885, 30952, 31017, 31082,
    31145, 31206, 31267, 31327, 31385, 31442, 31498, 31553, 31607, 31659, 31710, 31760,
    31809, 31857, 31903, 31949, 31993, 32036, 32077, 32118, 32157, 32195, 32232, 32267,
    32302, 32335, 32367, 32397, 32427, 32455, 32482, 32508, 32533, 32556, 32578, 32599,
    32619, 32637, 32655, 32671, 32685, 32699, 32711, 32722, 32732, 32741, 32748, 32755,
    32759, 32763, 32766, 32767
};
static int16_t __scratch_x("revoice") tri_2a03[32];
static voice __scratch_x("revoice") voices[REVOICE_VOICES];
static uint32_t __scratch_x("revoice") inc_k;
static float    __scratch_x("revoice") g_tone_k;
static int32_t  __scratch_x("revoice") g_ladder;
static int32_t  __scratch_x("revoice") g_lpf_alpha;
static float    __scratch_x("revoice") g_rate;
static const uint32_t *g_voltbl;

static int16_t sine_t[1024];

static inline int32_t sine(uint32_t phase) {
    return sine_t[(phase & PHASE_MASK) >> (PHASE_BITS - 10)];
}

/* A. Simper, "Solving the continuous SVF equations using trapezoidal integration and equivalent currents" */
static void filter_tune(voice *v) {
    float w = g_tone_k / v->period * v->patch.cutoff;
    if (w > FILTER_MAX_W) w = FILTER_MAX_W;
    float g = tanf(3.14159265f * w);
    v->a1 = 1.0f / (1.0f + g * (g + FILTER_K));
    v->a2 = g * v->a1;
    v->a3 = g * v->a2;
}

static const revoice_zone *nearest_zone(const revoice_patch *p, uint32_t tp) {
    float note = g_tone_k * g_rate / (float)tp;
    const revoice_zone *best = &p->zones[0];
    float best_d = 1e9f;
    for (int k = 0; k < p->n_zones; k++) {
        float r = note / p->zones[k].root;
        float d = r > 1.0f ? r : 1.0f / r;
        if (d < best_d) {
            best_d = d;
            best = &p->zones[k];
        }
    }
    return best;
}

static uint32_t zone_step(const revoice_zone *z, uint32_t tp) {
    return (uint32_t)(g_tone_k / (float)tp / z->root * (float)z->rate * 65536.0f);
}

static inline int32_t zone_read(const revoice_zone *z, uint32_t *pos, uint32_t step) {
    uint32_t p = *pos;
    uint32_t i = p >> 16;
    uint32_t j = i + 1 < z->loop_end ? i + 1 : z->loop_start;
    int32_t a = z->data[i];
    int32_t y = a * 256 + (((z->data[j] - a) * (int32_t)(p & 0xFFFF)) >> 8);
    p += step;
    while ((p >> 16) >= z->loop_end) p -= (z->loop_end - z->loop_start) << 16;
    *pos = p;
    return y;
}

static int note_starts(const voice *v, uint32_t tp, uint32_t vol, int envelope) {
    if (g_voltbl[v->last_vol] == 0) return g_voltbl[vol] != 0;
    if (tp * 10000u > v->period * (uint32_t)ONSET_UP || v->period * 10000u > tp * (uint32_t)ONSET_UP) return 1;
    return !envelope && (int32_t)(vol >> 1) - (int32_t)(v->last_vol >> 1) >= ONSET_VOL_RISE;
}

static void sample_start(voice *v) {
    if (v->zone && v->since < MERGE_LEN && nearest_zone(&v->patch, v->period) == v->zone) return;
    if (v->zone && v->scale > 0) {
        v->old_zone = v->zone;
        v->old_pos = v->pos;
        v->old_step = v->step;
        v->old_scale = v->scale;
        v->old_fade = v->scale / HANDOFF_LEN + 1;
    }
    v->zone = nearest_zone(&v->patch, v->period);
    v->step = zone_step(v->zone, v->period);
    v->pos = 0;
    v->since = 0;
}

static void set_period(voice *v, uint32_t tp) {
    v->period = (uint16_t)tp;
    if (v->patch.type == REVOICE_SAMPLE) {
        if (v->zone) v->step = zone_step(v->zone, tp);
        return;
    }
    uint32_t base = (inc_k + tp / 2) / tp;
    if (v->patch.cutoff > 0) filter_tune(v);
    for (int k = 0; k < REVOICE_OPS; k++) {
        uint32_t inc = base * v->patch.mul[k];
        v->inc[k] = inc >= NYQUIST_INC ? 0 : inc;
        v->lvl[k] = v->inc[k] ? v->patch.level[k] : 0;
    }
}

static inline __attribute__((always_inline)) int32_t fm_op(voice *v, int k, int32_t lvl, uint32_t mod) {
    uint32_t ph = v->phase[k] += v->inc[k];
    return (sine(ph + mod) * lvl) >> 15;
}

static inline __attribute__((always_inline)) int32_t fm_alg(voice *v, int32_t mod_scale, const int alg) {
    const revoice_patch *p = &v->patch;
    int32_t o[REVOICE_OPS];
    int32_t out = 0;
    uint32_t fb = p->feedback ? (uint32_t)((v->fb[0] + v->fb[1]) >> 1) << (p->feedback + FB_SHIFT_BASE) : 0;
    for (int k = 0; k < REVOICE_OPS; k++) {
        int32_t lvl = v->lvl[k];
        if (!(CARRIERS[alg] & (1u << k))) lvl = (lvl * mod_scale) >> 15;
        int32_t mod = 0;
        for (int s = 0; s < k; s++)
            if (MOD_SRC[alg][k] & (1u << s)) mod += o[s];
        o[k] = fm_op(v, k, lvl, k == 0 ? fb : (uint32_t)mod << MOD_SHIFT);
        if (CARRIERS[alg] & (1u << k)) out += o[k];
    }
    v->fb[1] = v->fb[0];
    v->fb[0] = o[0];
    return out;
}

static int32_t fm_sample(voice *v, int32_t mod_scale) {
    switch (v->patch.algorithm) {
    case 0:  return fm_alg(v, mod_scale, 0);
    case 1:  return fm_alg(v, mod_scale, 1);
    case 2:  return fm_alg(v, mod_scale, 2);
    case 3:  return fm_alg(v, mod_scale, 3);
    case 4:  return fm_alg(v, mod_scale, 4);
    case 5:  return fm_alg(v, mod_scale, 5);
    case 6:  return fm_alg(v, mod_scale, 6);
    default: return fm_alg(v, mod_scale, 7);
    }
}

static inline int32_t frac_q15(uint32_t a, uint32_t b) {
    int k = 16 - __builtin_clz(b);
    if (k < 0) k = 0;
    return (int32_t)(((a >> k) << 15) / (b >> k));
}

static inline int32_t blep(uint32_t t, uint32_t dt) {
    if (t < dt) {
        int32_t x = 32768 - frac_q15(t, dt);
        return -((x * x) >> 15);
    }
    uint32_t u = (1u << PHASE_BITS) - t;
    if (u < dt) {
        int32_t y = 32768 - frac_q15(u, dt);
        return (y * y) >> 15;
    }
    return 0;
}

static inline uint32_t pulse_width(voice *v) {
    if (v->patch.duty_span == 0) return v->patch.duty;
    uint32_t ph = v->pwm_phase += v->pwm_inc;
    uint32_t tri = ((ph & 0x80000000u) ? ~ph : ph) >> 15;
    return v->patch.duty + ((tri * v->patch.duty_span) >> 16);
}

static inline __attribute__((always_inline)) int32_t wave_shape(voice *v, const int shape) {
    uint32_t dt = v->inc[0];
    if (dt == 0) return 0;
    uint32_t t = v->phase[0] = (v->phase[0] + dt) & PHASE_MASK;
    if (shape == REVOICE_PULSE) {
        uint32_t duty = pulse_width(v);
        uint32_t edge = duty << (PHASE_BITS - 16);
        int32_t y = t < edge ? 32768 : -32768;
        y += blep(t, dt) - blep((t - edge) & PHASE_MASK, dt);
        return y - ((int32_t)duty - 32768);
    }
    if (shape == REVOICE_SAW) return (int32_t)(t >> (PHASE_BITS - 16)) - 32768 - blep(t, dt);
    if (shape == REVOICE_TRIANGLE) {
        int32_t r = (int32_t)(t >> (PHASE_BITS - 17));
        return t < (1u << (PHASE_BITS - 1)) ? r - 32768 : 98304 - r;
    }
    return tri_2a03[t >> (PHASE_BITS - 5)];
}

static int32_t wave_sample(voice *v) {
    switch (v->patch.shape) {
    case REVOICE_PULSE:    return wave_shape(v, REVOICE_PULSE);
    case REVOICE_SAW:      return wave_shape(v, REVOICE_SAW);
    case REVOICE_TRIANGLE: return wave_shape(v, REVOICE_TRIANGLE);
    default:               return wave_shape(v, REVOICE_2A03_TRIANGLE);
    }
}

static int32_t filter_sample(voice *v, int32_t x) {
    float v3 = (float)x - v->ic2;
    float v1 = v->a1 * v->ic1 + v->a2 * v3;
    float v2 = v->ic2 + v->a2 * v->ic1 + v->a3 * v3;
    v->ic1 = 2.0f * v1 - v->ic1;
    v->ic2 = 2.0f * v2 - v->ic2;
    if (v2 > FILTER_MAX) return FILTER_MAX;
    if (v2 < -FILTER_MAX) return -FILTER_MAX;
    return (int32_t)v2;
}

/* The YM2612 (model 1) DAC steps up 4 units and down 3, so quiet notes keep a fixed step */
static inline int32_t ladder_step(int32_t y, int32_t unit) {
    return y + ((y >= 0) ? 4 * unit : -3 * unit);
}

static inline int32_t one_pole(int32_t *state, int32_t x, int32_t alpha) {
    *state += ((x - *state) * alpha) >> 15;
    return *state;
}

static inline int32_t apply_scale(int32_t y, int32_t scale) {
    return ((y * (scale >> 12)) + ((y * (scale & 0xFFF)) >> 12)) >> 11;
}

static inline int32_t slew(int32_t now, int32_t target) {
    int32_t d = target - now;
    if (d > -(1 << SLEW_SHIFT) && d < (1 << SLEW_SHIFT)) return target;
    return now + (d >> SLEW_SHIFT);
}

static int32_t sample_out(voice *v, uint32_t vol) {
    int32_t target = v->scale_step[vol >> 1];
    if (target == 0 && v->scale == 0 && !v->old_zone) return 0;
    if (target == 0) {
        int32_t d = (int32_t)(((int64_t)v->scale * RING_MUL) >> 16);
        v->scale -= d > 0 ? d : (v->scale > 0);
    } else {
        v->scale = slew(v->scale, target);
    }
    int32_t y = 0;
    if (v->zone && v->scale) {
        int32_t s = zone_read(v->zone, &v->pos, v->step);
        if (v->since < FADE_IN_LEN) s = s * (v->since + 1) / FADE_IN_LEN;
        y = apply_scale(s, v->scale);
    }
    if (v->since < UINT16_MAX) v->since++;
    if (v->old_zone) {
        y += apply_scale(zone_read(v->old_zone, &v->old_pos, v->old_step), v->old_scale);
        v->old_scale -= v->old_fade;
        if (v->old_scale <= 0) v->old_zone = 0;
    }
    if (g_ladder) y = ladder_step(y, g_ladder);
    if (g_lpf_alpha) y = one_pole(&v->lpf, y, g_lpf_alpha);
    return y;
}

static int32_t voice_out(voice *v, uint32_t vol) {
    if (v->patch.type == REVOICE_SAMPLE) return sample_out(v, vol);
    int32_t scale = v->scale_step[vol >> 1];
    if (scale == 0 && v->scale == 0) {
        v->lpf = 0;
        return 0;
    }
    v->scale = slew(v->scale, scale);
    v->mod = slew(v->mod, v->mod_step[vol >> 1]);
    int32_t y = v->patch.type == REVOICE_WAVE ? wave_sample(v) : fm_sample(v, v->mod);
    if (v->patch.cutoff > 0) y = filter_sample(v, y);
    y = apply_scale(y, v->scale);
    if (g_ladder) y = ladder_step(y, g_ladder);
    if (g_lpf_alpha) y = one_pole(&v->lpf, y, g_lpf_alpha);
    return y;
}

static inline __attribute__((always_inline)) int voice_run(voice *v, const uint8_t *restrict vol, int32_t *restrict out, int n,
                                                           const int wave, const int sel) {
    const int filtered = v->patch.cutoff > 0;
    const int32_t ladder = g_ladder, alpha = g_lpf_alpha;
    int32_t sounding = 0;
    for (int j = 0; j < n; j++) {
        int32_t scale = v->scale_step[vol[j] >> 1];
        if (scale == 0 && v->scale == 0) {
            v->lpf = 0;
            continue;
        }
        v->scale = slew(v->scale, scale);
        v->mod = slew(v->mod, v->mod_step[vol[j] >> 1]);
        int32_t y = wave ? wave_shape(v, sel) : fm_alg(v, v->mod, sel);
        if (filtered) y = filter_sample(v, y);
        y = apply_scale(y, v->scale);
        if (ladder) y = ladder_step(y, ladder);
        if (alpha) y = one_pole(&v->lpf, y, alpha);
        sounding |= y;
        out[j] += y;
    }
    return sounding != 0;
}

static int fm_block(voice *v, const uint8_t *vol, int32_t *out, int n) {
    switch (v->patch.algorithm) {
    case 0:  return voice_run(v, vol, out, n, 0, 0);
    case 1:  return voice_run(v, vol, out, n, 0, 1);
    case 2:  return voice_run(v, vol, out, n, 0, 2);
    case 3:  return voice_run(v, vol, out, n, 0, 3);
    case 4:  return voice_run(v, vol, out, n, 0, 4);
    case 5:  return voice_run(v, vol, out, n, 0, 5);
    case 6:  return voice_run(v, vol, out, n, 0, 6);
    default: return voice_run(v, vol, out, n, 0, 7);
    }
}

static int wave_block(voice *v, const uint8_t *vol, int32_t *out, int n) {
    switch (v->patch.shape) {
    case REVOICE_PULSE:    return voice_run(v, vol, out, n, 1, REVOICE_PULSE);
    case REVOICE_SAW:      return voice_run(v, vol, out, n, 1, REVOICE_SAW);
    case REVOICE_TRIANGLE: return voice_run(v, vol, out, n, 1, REVOICE_TRIANGLE);
    default:               return voice_run(v, vol, out, n, 1, REVOICE_2A03_TRIANGLE);
    }
}

static int wants_fm(const PSG *psg, int i) {
    if (psg->tmask[i] || !psg->nmask[i]) return 0;     /* mixer bits are set when disabled */
    if (psg->freq[i] < MIN_PERIOD) return 0;
    if ((psg->volume[i] & 32) && psg->env_freq < AUDIO_RATE_ENV) return 0;
    return 1;
}

int revoice_block(PSG *psg, int chip, int32_t *out, int n) {
    int sounding = 0;
    uint8_t  vol[3][REVOICE_BLOCK];
    uint16_t pass[3][REVOICE_BLOCK];
    for (int j = 0; j < n; j++) {
        PSG_calc(psg);
        for (int i = 0; i < 3; i++) {
            pass[i][j] = (uint16_t)psg->ch_out[i];
            vol[i][j] = (psg->volume[i] & 32) ? psg->env_ptr : (psg->volume[i] & 31);
        }
        out[j] = 0;
    }
    for (int i = 0; i < 3; i++) {
        voice *v = &voices[chip * 3 + i];
        int want = wants_fm(psg, i) ? ROUTE_FM : ROUTE_PASS;
        int start = want == ROUTE_FM && v->patch.type == REVOICE_SAMPLE &&
                    (v->route != ROUTE_FM || note_starts(v, psg->freq[i], vol[i][0], psg->volume[i] & 32));
        if (want != v->route) {
            v->xfade = g_voltbl[v->last_vol] ? XFADE_LEN : 0;
            v->route = (uint8_t)want;
        }
        if (want == ROUTE_FM && psg->freq[i] != v->period) set_period(v, psg->freq[i]);
        if (start) sample_start(v);
        if (v->route == ROUTE_FM && !v->xfade && v->patch.type != REVOICE_SAMPLE) {
            sounding |= v->patch.type == REVOICE_FM ? fm_block(v, vol[i], out, n) : wave_block(v, vol[i], out, n);
            v->last_vol = vol[i][n - 1];
            continue;
        }
        for (int j = 0; j < n; j++) {
            int32_t fm = 0;
            if (v->route == ROUTE_FM || v->xfade) {
                fm = voice_out(v, vol[i][j]);
                sounding |= fm != 0;
            }
            int32_t now = v->route == ROUTE_FM ? fm : pass[i][j];
            if (v->xfade) {
                int32_t before = v->route == ROUTE_FM ? pass[i][j] : fm;
                now = (now * (XFADE_LEN - v->xfade) + before * v->xfade) / XFADE_LEN;
                v->xfade--;
            }
            out[j] += now;
        }
        v->last_vol = vol[i][n - 1];
    }
    return sounding;
}

static uint32_t isqrt64(uint64_t x) {
    uint64_t r = 0, bit = 1ull << 62;
    while (bit > x) bit >>= 2;
    while (bit) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)r;
}

static void voice_clear(voice *v) {
    if (v->patch.type == REVOICE_SAMPLE) {
        v->zone = v->old_zone = 0;
        v->pos = v->step = v->old_pos = v->old_step = 0;
        v->old_scale = v->old_fade = 0;
        v->since = 0;
    } else {
        for (int k = 0; k < REVOICE_OPS; k++) v->phase[k] = 0;
        v->fb[0] = v->fb[1] = 0;
    }
    v->lpf = 0;
    v->scale = 0;
    v->mod = 0;
    v->ic1 = v->ic2 = 0;
    v->pwm_phase = 0;
}

static int64_t scale_limit(const revoice_patch *p) {
    int32_t sum = 0;
    if (p->cutoff > 0) {
        sum = FILTER_MAX;
    } else if (p->type == REVOICE_WAVE) {
        sum = 65536;
    } else if (p->type == REVOICE_SAMPLE) {
        sum = 32768;
    } else {
        for (int k = 0; k < REVOICE_OPS; k++)
            if (CARRIERS[p->algorithm] & (1u << k)) sum += p->level[k];
    }
    if (sum == 0) return INT32_MAX;
    int64_t limit = ((int64_t)(INT32_MAX / sum - 1) << 12) | 0xFFF;
    return limit < INT32_MAX ? limit : INT32_MAX;
}

static void set_gain(voice *v, int32_t g, int32_t gain) {
    int32_t level = (int32_t)g_voltbl[2 * g];
    int64_t scale = ((int64_t)(level << 4) * gain) >> 8;
    int64_t limit = scale_limit(&v->patch);
    v->scale_step[g] = (int32_t)(scale < limit ? scale : limit);
}

static void set_mod_steps(voice *v) {
    int32_t b = v->patch.brightness;
    for (int g = 0; g < AY_STEPS; g++)
        v->mod_step[g] = (uint16_t)((32767 - b) + (b * (int32_t)g_voltbl[2 * g]) / 255);
}

static void calibrate_step(voice *v, uint32_t vol) {
    int32_t g = vol >> 1;
    int32_t amp = (int32_t)g_voltbl[vol] << 4;
    set_gain(v, g, 1 << 16);
    voice_clear(v);
    if (v->patch.type == REVOICE_SAMPLE) {
        v->zone = nearest_zone(&v->patch, v->period);
        v->step = zone_step(v->zone, v->period);
        v->pos = v->zone->loop_start << 16;
        v->since = FADE_IN_LEN;
    }
    int64_t sum = 0;
    uint64_t sum2 = 0;
    for (int t = 0; t < CAL_LEN; t++) {
        int32_t y = voice_out(v, vol);
        if (t >= CAL_SETTLE) {
            sum += y;
            sum2 += (uint64_t)((int64_t)y * y);
        }
    }
    int64_t count = CAL_LEN - CAL_SETTLE;
    int64_t mean = sum / count;
    uint32_t rms = isqrt64(sum2 / (uint64_t)count - (uint64_t)(mean * mean));
    if (rms) set_gain(v, g, (int32_t)(((int64_t)(amp / 2) << 16) / rms));
}

static void calibrate(voice *v) {
    v->pwm_inc = (uint32_t)((1ull << 32) / (CAL_LEN - CAL_SETTLE));
    set_period(v, CAL_PERIOD);
    set_gain(v, 0, 0);
    for (uint32_t g = 1; g < AY_STEPS; g++) calibrate_step(v, 2 * g);
}

void revoice_init(const revoice_pack *pack, const uint32_t *voltbl, uint32_t clk, uint32_t rate) {
    g_voltbl = voltbl;
    g_ladder = 0;
    for (int idx = 0; idx < 1024; idx++) {
        int32_t q = sine_q[(idx & 0x100) ? 0xFF - (idx & 0xFF) : (idx & 0xFF)];
        sine_t[idx] = (int16_t)((idx & 0x200) ? -q : q);
    }
    for (int i = 0; i < 32; i++) {
        int32_t level = i < 16 ? 15 - i : i - 16;
        tri_2a03[i] = (int16_t)((2 * level - 15) * 32767 / 15);
    }
    g_lpf_alpha = pack->lpf_alpha;
    inc_k = (uint32_t)(((uint64_t)clk << PHASE_BITS) / (16u * rate));
    g_tone_k = (float)clk / (16.0f * (float)rate);
    g_rate = (float)rate;
    for (int i = 0; i < REVOICE_VOICES; i++) {
        voice *v = &voices[i];
        v->patch = pack->patches[pack->voice_patch[i]];
        voice_clear(v);
        set_mod_steps(v);
        int shared = -1;
        for (int k = 0; k < i; k++) if (pack->voice_patch[k] == pack->voice_patch[i]) shared = k;
        if (shared >= 0) {
            for (int g = 0; g < AY_STEPS; g++) v->scale_step[g] = voices[shared].scale_step[g];
        } else {
            calibrate(v);
        }
        voice_clear(v);
        v->pwm_inc = (uint32_t)(v->patch.pwm_hz * (4294967296.0f / (float)rate));
        v->period = 0;
        v->route = ROUTE_PASS;
        v->xfade = 0;
        v->last_vol = 0;
    }
    g_ladder = pack->ladder_unit;
}
