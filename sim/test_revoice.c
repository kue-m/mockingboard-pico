#include "mb_revoice.c"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLK  1020484
#define AY_FULL (255 << 4)
#define RATE 50000

static int g_pass, g_fail;
#define CHECK(cond, msg) do { if (cond) g_pass++; else { g_fail++; printf("FAIL: %s\n", msg); } } while (0)

static const revoice_patch SINE    = { 7, 0, { 1, 1, 1, 1 }, { 0, 0, 0, 32767 }, 0 };
static const revoice_patch RICH    = { 4, 5, { 1, 2, 1, 1 }, { 16000, 32767, 12000, 32767 }, 16384 };
static const revoice_patch HIGHMUL = { 0, 0, { 1, 1, 15, 15 }, { 0, 0, 0, 32767 }, 0 };

#define WAVE(shape, duty) { 0, 0, { 1, 1, 1, 1 }, { 0, 0, 0, 0 }, 0, REVOICE_WAVE, shape, duty }
static const revoice_patch SQUARE   = WAVE(REVOICE_PULSE, 32768);
static const revoice_patch PULSE8   = WAVE(REVOICE_PULSE, 8192);
static const revoice_patch PULSE5   = WAVE(REVOICE_PULSE, 3277);
static const revoice_patch SAW      = WAVE(REVOICE_SAW, 0);
static const revoice_patch TRIANGLE = WAVE(REVOICE_TRIANGLE, 0);
static const revoice_patch TRI_2A03  = WAVE(REVOICE_2A03_TRIANGLE, 0);
static const struct { const char *name; const revoice_patch *p; } WAVES[] = {
    { "square", &SQUARE }, { "pulse 12.5%", &PULSE8 }, { "pulse 5%", &PULSE5 },
    { "saw", &SAW }, { "triangle", &TRIANGLE }, { "2a03 triangle", &TRI_2A03 },
};
#define N_WAVES ((int)(sizeof WAVES / sizeof WAVES[0]))

static revoice_patch g_patch;
static revoice_pack  g_pk;
static PSG *new_psg(void);

static void use_patch(const revoice_patch *p, uint16_t ladder, uint16_t alpha) {
    g_patch = *p;
    memset(&g_pk, 0, sizeof g_pk);
    g_pk.patches = &g_patch;
    g_pk.n_patches = 1;
    g_pk.ladder_unit = ladder;
    g_pk.lpf_alpha = alpha;
    PSG *t = new_psg();
    revoice_init(&g_pk, t->voltbl, CLK, RATE);
    PSG_delete(t);
}

static PSG *new_psg(void) {
    PSG *p = PSG_new(CLK, RATE);
    PSG_setVolumeMode(p, EMU2149_VOL_AY_3_8910);
    PSG_reset(p);
    return p;
}

static void wr(PSG *a, PSG *b, int reg, int val) {
    PSG_writeReg(a, (uint32_t)reg, (uint32_t)val);
    if (b) PSG_writeReg(b, (uint32_t)reg, (uint32_t)val);
}

static void tone_a(PSG *a, PSG *b, int tp, int vol, int mixer) {
    wr(a, b, 0, tp & 0xFF);
    wr(a, b, 1, tp >> 8);
    wr(a, b, 7, mixer);
    wr(a, b, 8, vol);
}

static void render(PSG *p, double *buf, int n) {
    int32_t blk[REVOICE_BLOCK];
    for (int i = 0; i < n; i += REVOICE_BLOCK) {
        int m = n - i < REVOICE_BLOCK ? n - i : REVOICE_BLOCK;
        revoice_block(p, 0, blk, m);
        for (int j = 0; j < m; j++) buf[i + j] = blk[j];
    }
}

static void render_stock(PSG *p, double *buf, int n) {
    for (int i = 0; i < n; i++) {
        PSG_calc(p);
        buf[i] = p->ch_out[0] + p->ch_out[1] + p->ch_out[2];
    }
}

static double ac_rms(const double *x, int n) {
    double m = 0, s = 0;
    for (int i = 0; i < n; i++) m += x[i];
    m /= n;
    for (int i = 0; i < n; i++) s += (x[i] - m) * (x[i] - m);
    return sqrt(s / n);
}

static void fft(double *re, double *im, int n) {
    for (int i = 1, j = 0; i < n; i++) {
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            double t = re[i]; re[i] = re[j]; re[j] = t;
            t = im[i]; im[i] = im[j]; im[j] = t;
        }
    }
    for (int len = 2; len <= n; len <<= 1) {
        double a = -2 * M_PI / len;
        for (int i = 0; i < n; i += len)
            for (int k = 0; k < len / 2; k++) {
                double wr_ = cos(a * k), wi = sin(a * k);
                double xr = re[i + k + len / 2] * wr_ - im[i + k + len / 2] * wi;
                double xi = re[i + k + len / 2] * wi + im[i + k + len / 2] * wr_;
                re[i + k + len / 2] = re[i + k] - xr;
                im[i + k + len / 2] = im[i + k] - xi;
                re[i + k] += xr;
                im[i + k] += xi;
            }
    }
}

static double peak_hz(const double *x, int n) {
    double *re = calloc((size_t)n, sizeof(double)), *im = calloc((size_t)n, sizeof(double));
    for (int i = 0; i < n; i++) re[i] = x[i] * (0.5 - 0.5 * cos(2 * M_PI * i / (n - 1)));
    fft(re, im, n);
    int k = 4;
    double best = 0;
    for (int i = 4; i < n / 2; i++) {
        double m = re[i] * re[i] + im[i] * im[i];
        if (m > best) { best = m; k = i; }
    }
    double a = log(re[k - 1] * re[k - 1] + im[k - 1] * im[k - 1]);
    double b = log(best);
    double c = log(re[k + 1] * re[k + 1] + im[k + 1] * im[k + 1]);
    free(re);
    free(im);
    return (k + 0.5 * (a - c) / (a - 2 * b + c)) * RATE / n;
}

static double amp_at(const double *x, int n, double hz) {
    double sr = 0, si = 0;
    for (int i = 0; i < n; i++) {
        double w = 0.5 - 0.5 * cos(2 * M_PI * i / (n - 1));
        sr += w * x[i] * cos(2 * M_PI * hz * i / RATE);
        si += w * x[i] * sin(2 * M_PI * hz * i / RATE);
    }
    return sqrt(sr * sr + si * si);
}

static void test_increment_accuracy(void) {
    use_patch(&SINE, 0, 0);
    double worst = 0;
    for (uint32_t tp = MIN_PERIOD; tp <= 4095; tp++) {
        set_period(&voices[0], tp);
        double got = (double)voices[0].inc[3] * RATE / (double)(1u << PHASE_BITS);
        double want = (double)CLK / (16.0 * tp);
        double cents = fabs(1200 * log2(got / want));
        if (cents > worst) worst = cents;
    }
    printf("  phase increment: worst %.4f cent over TP 4..4095\n", worst);
    CHECK(worst <= 0.5, "pitch: increment within 0.5 cent of clk/(16 TP) for every period");
}

static void test_pitch_dft(void) {
    static const int tps[] = { 8, 29, 57, 145, 290, 580, 1160, 2320 };
    const int n = 1 << 18;
    double *buf = malloc(sizeof(double) * (size_t)n);
    double worst = 0;
    for (size_t t = 0; t < sizeof tps / sizeof tps[0]; t++) {
        use_patch(&SINE, 0, 0);
        PSG *p = new_psg();
        tone_a(p, NULL, tps[t], 15, 0x3E);
        render(p, buf, n);
        double want = (double)CLK / (16.0 * tps[t]);
        double cents = fabs(1200 * log2(peak_hz(buf, n) / want));
        if (cents > worst) worst = cents;
        PSG_delete(p);
    }
    free(buf);
    printf("  DFT pitch: worst %.4f cent\n", worst);
    CHECK(worst <= 0.5, "pitch: rendered fundamental within 0.5 cent of the AY tone");
}

static void test_loudness(void) {
    static const struct { int tp; double tol; } freqs[] = { { 580, 2.0 }, { 145, 1.0 }, { 36, 2.0 } };
    static const int vols[] = { 15, 8, 3 };
    const revoice_patch *patches[] = { &SINE, &RICH };
    const uint16_t alphas[] = { 0, 23437 };
    const int n = 16384, skip = 1024;
    double *a = malloc(sizeof(double) * n), *b = malloc(sizeof(double) * n);
    double worst = 0;
    int ok = 1;
    for (int pi = 0; pi < 2; pi++)
        for (int ai = 0; ai < 2; ai++)
            for (int fi = 0; fi < 3; fi++)
                for (int vi = 0; vi < 3; vi++) {
                    use_patch(patches[pi], 0, alphas[ai]);
                    PSG *p = new_psg(), *q = new_psg();
                    tone_a(p, q, freqs[fi].tp, vols[vi], 0x3E);
                    render(p, a, n);
                    render_stock(q, b, n);
                    double db = 20 * log10(ac_rms(a + skip, n - skip) / ac_rms(b + skip, n - skip));
                    if (pi == 1 && freqs[fi].tp == 36) {
                        printf("  loudness (informational, multi-carrier + feedback at 1760 Hz): vol %d lpf %d %+.2f dB\n",
                               vols[vi], ai, db);
                        PSG_delete(p);
                        PSG_delete(q);
                        continue;
                    }
                    if (fabs(db) > worst) worst = fabs(db);
                    if (fabs(db) > freqs[fi].tol) {
                        ok = 0;
                        printf("  loudness: patch %d lpf %d TP %d vol %d off by %+.2f dB\n",
                               pi, ai, freqs[fi].tp, vols[vi], db);
                    }
                    PSG_delete(p);
                    PSG_delete(q);
                }
    free(a);
    free(b);
    printf("  loudness: worst %.2f dB\n", worst);
    CHECK(ok, "loudness: AC RMS matches the AY square (1 dB at 440 Hz, 2 dB at 110/1760 Hz; RICH at 1760 reported)");
}

static void test_bessel_sidebands(void) {
    const double index = 0.5;
    revoice_patch two_op = { 0, 0, { 1, 1, 1, 3 }, { 0, 0, 0, 32767 }, 0 };
    two_op.level[2] = (uint16_t)lround(index / (4 * M_PI) * 32768);
    use_patch(&two_op, 0, 0);
    PSG *p = new_psg();
    tone_a(p, NULL, 290, 15, 0x3E);
    const int n = 1 << 16;
    double *buf = malloc(sizeof(double) * n);
    render(p, buf, n);
    double f0 = (double)voices[0].inc[2] * RATE / (double)(1u << PHASE_BITS);
    double c = amp_at(buf, n, 3 * f0);
    double r1 = 20 * log10(amp_at(buf, n, 2 * f0) / c) - 20 * log10(jn(1, index) / jn(0, index));
    double r2 = 20 * log10(amp_at(buf, n, 4 * f0) / c) - 20 * log10(jn(1, index) / jn(0, index));
    double r3 = 20 * log10(amp_at(buf, n, 1 * f0) / c) - 20 * log10(jn(2, index) / jn(0, index));
    double r4 = 20 * log10(amp_at(buf, n, 5 * f0) / c) - 20 * log10(jn(2, index) / jn(0, index));
    printf("  sidebands vs Bessel: %+.2f %+.2f %+.2f %+.2f dB\n", r1, r2, r3, r4);
    CHECK(fabs(r1) < 1 && fabs(r2) < 1 && fabs(r3) < 1 && fabs(r4) < 1,
          "fm: 2-op sidebands match J1/J0 and J2/J0 within 1 dB");
    free(buf);
    PSG_delete(p);
}

static int same_as_stock(const revoice_patch *patch, int tp, int mixer, int vol, int env_period, int env_shape) {
    use_patch(patch, 0, 0);
    PSG *p = new_psg(), *q = new_psg();
    tone_a(p, q, tp, vol, mixer);
    wr(p, q, 6, 0x08);
    if (env_period) {
        wr(p, q, 11, env_period & 0xFF);
        wr(p, q, 12, env_period >> 8);
        wr(p, q, 13, env_shape);
    }
    const int n = 4096;
    double *a = malloc(sizeof(double) * n), *b = malloc(sizeof(double) * n);
    render(p, a, n);
    render_stock(q, b, n);
    int same = memcmp(a, b, sizeof(double) * n) == 0;
    free(a);
    free(b);
    PSG_delete(p);
    PSG_delete(q);
    return same;
}

static void test_routing(void) {
    CHECK(!same_as_stock(&SINE, 145, 0x3E, 15, 0, 0), "route: tone-only channel (mixer bit clear = enabled) is revoiced");
    CHECK(same_as_stock(&SINE, 145, 0x3F, 15, 0, 0), "route: tone disabled (mixer bit set) passes the AY through");
    CHECK(same_as_stock(&SINE, 145, 0x36, 15, 0, 0), "route: tone + noise passes the AY through");
    CHECK(same_as_stock(&SINE, 145, 0x37, 15, 0, 0), "route: noise only passes the AY through");
    CHECK(same_as_stock(&SINE, 3, 0x3E, 15, 0, 0), "route: period below 4 passes the AY through");
    CHECK(same_as_stock(&SINE, 145, 0x3E, 0x10, 100, 0x08), "route: audio-rate envelope passes the AY through");
    CHECK(!same_as_stock(&SINE, 145, 0x3E, 0x10, 0x400, 0x08), "route: slow envelope is revoiced");
}

static void test_envelope_follow(void) {
    use_patch(&SINE, 0, 0);
    PSG *p = new_psg();
    tone_a(p, NULL, 145, 0x10, 0x3E);
    wr(p, NULL, 11, 0x00);
    wr(p, NULL, 12, 0x04);
    wr(p, NULL, 13, 0x00);
    const int n = 50000;
    double *buf = malloc(sizeof(double) * n);
    render(p, buf, n);
    double early = ac_rms(buf + 512, 2048), late = ac_rms(buf + n - 2048, 2048);
    CHECK(early > 500, "envelope: decaying envelope starts loud");
    CHECK(late == 0 && buf[n - 1] == 0, "envelope: voice is silent once the envelope reaches zero");
    free(buf);
    PSG_delete(p);
}

static void test_crossfade(void) {
    use_patch(&SINE, 0, 0);
    PSG *p = new_psg(), *q = new_psg();
    tone_a(p, q, 145, 15, 0x3E);
    wr(p, q, 6, 0x08);
    const int n = 512;
    double a[512], b[512];
    render(p, a, n);
    render_stock(q, b, n);
    wr(p, q, 7, 0x36);
    render(p, a, n);
    render_stock(q, b, n);
    CHECK(a[0] != b[0], "xfade: a sounding route change blends instead of switching");
    CHECK(memcmp(a + XFADE_LEN, b + XFADE_LEN, sizeof(double) * (n - XFADE_LEN)) == 0,
          "xfade: after 64 samples the output is exactly the AY passthrough");
    CHECK(voices[0].xfade == 0, "xfade: counter finished");

    wr(p, q, 8, 0);
    render(p, a, n);
    render_stock(q, b, n);
    wr(p, q, 7, 0x3E);
    wr(p, q, 8, 15);
    render(p, a, 32);
    CHECK(voices[0].route == ROUTE_FM && voices[0].xfade == 0, "xfade: a route change while silent is immediate");
    PSG_delete(p);
    PSG_delete(q);
}

static void test_nyquist_mute(void) {
    use_patch(&HIGHMUL, 0, 0);
    set_period(&voices[0], 8);
    CHECK(voices[0].inc[3] == 0 && voices[0].inc[0] != 0, "nyquist: an operator above Nyquist is muted");
    PSG *p = new_psg();
    tone_a(p, NULL, 8, 15, 0x3E);
    double buf[2048];
    render(p, buf, 2048);
    CHECK(ac_rms(buf, 2048) == 0, "nyquist: a muted carrier makes the voice silent");
    PSG_delete(p);
}

static void test_ladder_and_filter(void) {
    CHECK(ladder_step(0, 16) == 64 && ladder_step(100, 16) == 164, "ladder: non-negative steps up 4 units");
    CHECK(ladder_step(-1, 16) == -49 && ladder_step(-100, 16) == -148, "ladder: negative steps down 3 units");
    int32_t st = 0;
    int64_t y = 0;
    for (int i = 0; i < 4; i++) y = one_pole(&st, 10000, 16384);
    CHECK(y == 9375, "lpf: step response follows 1 - (1 - a)^k");
    for (int i = 0; i < 200; i++) y = one_pole(&st, 10000, 16384);
    CHECK(y >= 9999 && y <= 10000, "lpf: settles at the input");

    use_patch(&SINE, 16, 23437);
    PSG *p = new_psg();
    tone_a(p, NULL, 145, 15, 0x3E);
    double buf[4096];
    render(p, buf, 4096);
    CHECK(ac_rms(buf + 1024, 3072) > 1500, "ladder+lpf: voice still sounds through the post chain");
    PSG_delete(p);
}

static void test_calibration(void) {
    use_patch(&RICH, 0, 0);
    int32_t uncal = (int32_t)(((int64_t)(g_voltbl[30] << 4) << 16) >> 8);
    CHECK(voices[0].scale_step[15] != uncal && voices[0].scale_step[0] == 0, "calibration: scale set per AY volume step");
    CHECK(voices[1].scale_step[8] == voices[0].scale_step[8], "calibration: voices sharing a patch share its calibration");
    int mod_ok = 1;
    for (int g = 0; g < AY_STEPS; g++)
        if (voices[0].mod_step[g] != (32767 - RICH.brightness) + (RICH.brightness * (int32_t)g_voltbl[2 * g]) / 255) mod_ok = 0;
    CHECK(mod_ok, "calibration: modulator depth per step follows the AY level by the patch brightness");
    PSG *p = new_psg();
    tone_a(p, NULL, 145, 15, 0x3E);
    double buf[8192];
    int32_t blk[REVOICE_BLOCK];
    CHECK(revoice_block(p, 0, blk, REVOICE_BLOCK), "sounding: a revoiced voice reports itself");
    render(p, buf, 8192);
    double mean = 0, peak = 0;
    for (int i = 512; i < 8192; i++) mean += buf[i];
    mean /= 8192 - 512;
    for (int i = 512; i < 8192; i++) if (fabs(buf[i]) > peak) peak = fabs(buf[i]);
    printf("  bipolar voice: mean %.1f, peak %.0f (AY square swings 0..%d)\n", mean, peak, AY_FULL);
    CHECK(fabs(mean) < 0.25 * (AY_FULL / 2), "bipolar: a revoiced voice's DC is small next to the AY square's own");
    tone_a(p, NULL, 145, 15, 0x3F);
    for (int k = 0; k < 3; k++) revoice_block(p, 0, blk, REVOICE_BLOCK);
    CHECK(!revoice_block(p, 0, blk, REVOICE_BLOCK), "sounding: passthrough alone does not report once the crossfade ends");
    PSG_delete(p);
}

static void test_scale_arithmetic(void) {
    static const revoice_patch QUIET = { 7, 0, { 1, 1, 1, 1 }, { 0, 0, 0, 64 }, 32767 };
    const int32_t ymax = REVOICE_OPS * 32767;
    const int32_t smax = (1 << 26) - 1;
    const int32_t ys[] = { 0, 1, -1, 4095, -4096, 32767, -32768, ymax, -ymax };
    const int32_t ss[] = { 0, 1, 0xFFF, 0x1000, 0x12345, 848560, smax };
    int exact = 1;
    for (unsigned i = 0; i < sizeof ys / sizeof ys[0]; i++)
        for (unsigned j = 0; j < sizeof ss / sizeof ss[0]; j++)
            if (apply_scale(ys[i], ss[j]) != (int32_t)(((int64_t)ys[i] * ss[j]) >> 23)) exact = 0;
    uint32_t r = 1;
    for (int n = 0; n < 1000000; n++) {
        r = r * 1664525u + 1013904223u;
        int32_t y = (int32_t)(r % (2u * ymax + 1)) - ymax;
        r = r * 1664525u + 1013904223u;
        int32_t sc = (int32_t)(r & smax);
        if (apply_scale(y, sc) != (int32_t)(((int64_t)y * sc) >> 23)) exact = 0;
    }
    CHECK(exact, "32-bit scale: matches the 64-bit product for operator sums and scales below 2^26");

    CHECK(scale_limit(&SINE) == ((int64_t)(INT32_MAX / 32767 - 1) << 12 | 0xFFF), "32-bit scale: limit follows the carrier sum");
    revoice_patch all4 = SINE;
    for (int k = 0; k < REVOICE_OPS; k++) all4.level[k] = 32767;
    CHECK(scale_limit(&all4) == smax, "32-bit scale: four full carriers allow scales below 2^26");
    revoice_patch mute = SINE;
    mute.level[3] = 0;
    CHECK(scale_limit(&mute) == INT32_MAX, "32-bit scale: a patch with silent carriers has no limit");

    const revoice_patch *pats[] = { &SINE, &RICH, &HIGHMUL, &QUIET };
    int fits = 1, unclamped = 1;
    for (unsigned k = 0; k < sizeof pats / sizeof pats[0]; k++) {
        use_patch(pats[k], 0, 0);
        int64_t lim = scale_limit(pats[k]);
        for (int g = 0; g < AY_STEPS; g++) {
            int32_t sc = voices[0].scale_step[g];
            if (sc < 0 || sc > lim) fits = 0;
            if (sc == lim) unclamped = 0;
        }
    }
    CHECK(fits, "32-bit scale: calibrated scales stay within each patch's limit, quiet patches included");
    CHECK(unclamped, "32-bit scale: calibration of real patches never reaches the limit");

    use_patch(&SINE, 0, 0);
    set_gain(&voices[0], 15, INT32_MAX);
    CHECK(voices[0].scale_step[15] == scale_limit(&SINE), "32-bit scale: an excessive gain is held at the limit");
}

static void test_silence_and_determinism(void) {
    use_patch(&RICH, 0, 23437);
    PSG *p = new_psg();
    tone_a(p, NULL, 145, 0, 0x3E);
    double buf[4096];
    render(p, buf, 4096);
    int silent = 1;
    for (int i = 0; i < 4096; i++) if (buf[i] != 0) silent = 0;
    CHECK(silent, "silence: volume 0 renders exactly 0");
    PSG_delete(p);

    double a[4096], b[4096];
    for (int r = 0; r < 2; r++) {
        use_patch(&RICH, 16, 23437);
        PSG *s = new_psg();
        tone_a(s, NULL, 200, 12, 0x3E);
        render(s, r ? b : a, 4096);
        PSG_delete(s);
    }
    CHECK(memcmp(a, b, sizeof a) == 0, "determinism: identical init and input render identically");
}

static void test_level_slew(void) {
    use_patch(&SINE, 0, 0);
    PSG *p = new_psg();
    tone_a(p, NULL, 145, 15, 0x3E);
    double a[4096], b[256];
    render(p, a, 4096);
    double steady = 0;
    for (int i = 2048; i < 4096; i++) {
        double d2 = fabs(a[i] - 2 * a[i - 1] + a[i - 2]);
        if (d2 > steady) steady = d2;
    }
    wr(p, NULL, 8, 4);
    render(p, b, 256);
    double after = fabs(b[0] - 2 * a[4095] + a[4094]);
    for (int i = 2; i < 256; i++) {
        double d2 = fabs(b[i] - 2 * b[i - 1] + b[i - 2]);
        if (d2 > after) after = d2;
    }
    printf("  level slew: curvature after a 15->4 step %.0f, steady note %.0f\n", after, steady);
    CHECK(after <= 1.5 * steady, "slew: a volume step mid-note does not click");
    wr(p, NULL, 8, 0);
    render(p, b, 256);
    CHECK(b[0] != 0 && b[255] == 0, "slew: note-off fades out, then the voice is exactly silent");
    PSG_delete(p);
}

static double peak_near(const double *x, int n, double hz) {
    double *re = calloc((size_t)n, sizeof(double)), *im = calloc((size_t)n, sizeof(double));
    for (int i = 0; i < n; i++) re[i] = x[i] * (0.5 - 0.5 * cos(2 * M_PI * i / (n - 1)));
    fft(re, im, n);
    int lo = (int)(hz * 0.94 * n / RATE), hi = (int)(hz * 1.06 * n / RATE) + 1, k = lo;
    double best = 0;
    for (int i = lo; i <= hi; i++) {
        double m = re[i] * re[i] + im[i] * im[i];
        if (m > best) { best = m; k = i; }
    }
    double a = log(re[k - 1] * re[k - 1] + im[k - 1] * im[k - 1]);
    double b = log(best);
    double c = log(re[k + 1] * re[k + 1] + im[k + 1] * im[k + 1]);
    free(re);
    free(im);
    return (k + 0.5 * (a - c) / (a - 2 * b + c)) * RATE / n;
}

static double inharmonic_share(const double *x, int n, double f0) {
    double *re = calloc((size_t)n, sizeof(double)), *im = calloc((size_t)n, sizeof(double));
    double m = 0;
    for (int i = 0; i < n; i++) m += x[i];
    m /= n;
    for (int i = 0; i < n; i++) re[i] = (x[i] - m) * (0.5 - 0.5 * cos(2 * M_PI * i / (n - 1)));
    fft(re, im, n);
    double total = 0, off = 0, bin = (double)RATE / n;
    for (int i = 1; i < n / 2; i++) {
        double e = re[i] * re[i] + im[i] * im[i];
        double h = i * bin / f0;
        total += e;
        if (fabs(h - round(h)) * f0 / bin > 4 || round(h) < 1) off += e;
    }
    free(re);
    free(im);
    return off / total;
}

static void test_wave_pitch(void) {
    static const int tps[] = { 580, 145, 36, 8 };
    const int n = 1 << 18;
    double *buf = malloc(sizeof(double) * (size_t)n);
    double worst = 0;
    for (int w = 0; w < N_WAVES; w++)
        for (size_t t = 0; t < sizeof tps / sizeof tps[0]; t++) {
            use_patch(WAVES[w].p, 0, 0);
            PSG *p = new_psg();
            tone_a(p, NULL, tps[t], 15, 0x3E);
            render(p, buf, n);
            double want = (double)CLK / (16.0 * tps[t]);
            double cents = fabs(1200 * log2(peak_near(buf, n, want) / want));
            if (cents > worst) worst = cents;
            PSG_delete(p);
        }
    free(buf);
    printf("  wave pitch: worst %.4f cent\n", worst);
    CHECK(worst <= 0.5, "wave pitch: every shape's fundamental within 0.5 cent of the AY tone");
}

static void test_wave_loudness(void) {
    static const struct { int tp; double tol; } freqs[] = { { 580, 2.0 }, { 145, 1.0 }, { 36, 2.0 } };
    static const int vols[] = { 15, 8, 3 };
    const int n = 16384, skip = 1024;
    double *a = malloc(sizeof(double) * n), *b = malloc(sizeof(double) * n);
    double worst = 0;
    int ok = 1;
    for (int w = 0; w < N_WAVES; w++)
        for (int fi = 0; fi < 3; fi++)
            for (int vi = 0; vi < 3; vi++) {
                use_patch(WAVES[w].p, 0, 0);
                PSG *p = new_psg(), *q = new_psg();
                tone_a(p, q, freqs[fi].tp, vols[vi], 0x3E);
                render(p, a, n);
                render_stock(q, b, n);
                double db = 20 * log10(ac_rms(a + skip, n - skip) / ac_rms(b + skip, n - skip));
                if (fabs(db) > worst) worst = fabs(db);
                if (fabs(db) > freqs[fi].tol) {
                    ok = 0;
                    printf("  wave loudness: %s TP %d vol %d off by %+.2f dB\n", WAVES[w].name, freqs[fi].tp, vols[vi], db);
                }
                PSG_delete(p);
                PSG_delete(q);
            }
    free(a);
    free(b);
    printf("  wave loudness: worst %.2f dB\n", worst);
    CHECK(ok, "wave loudness: AC RMS matches the AY square (1 dB at 440 Hz, 2 dB at 110/1760 Hz)");
}

static void test_wave_aliasing(void) {
    static const int tps[] = { 145, 36, 18 };
    const int n = 1 << 16, skip = 2048;
    double *a = malloc(sizeof(double) * (n + skip)), *b = malloc(sizeof(double) * (n + skip));
    int ok = 1;
    for (size_t t = 0; t < sizeof tps / sizeof tps[0]; t++) {
        double f0 = (double)CLK / (16.0 * tps[t]);
        PSG *q = new_psg();
        tone_a(q, NULL, tps[t], 15, 0x3E);
        render_stock(q, b, n + skip);
        double ay = inharmonic_share(b + skip, n, f0);
        PSG_delete(q);
        for (int w = 0; w < N_WAVES; w++) {
            use_patch(WAVES[w].p, 0, 0);
            PSG *p = new_psg();
            tone_a(p, NULL, tps[t], 15, 0x3E);
            render(p, a, n + skip);
            double share = inharmonic_share(a + skip, n, f0);
            printf("  aliasing at %.0f Hz: %-12s %.2e (AY square %.2e)\n", f0, WAVES[w].name, share, ay);
            if (share > ay) ok = 0;
            PSG_delete(p);
        }
    }
    free(a);
    free(b);
    CHECK(ok, "wave aliasing: no shape has more inharmonic energy than the AY square at the same pitch");
}

static void test_wave_shapes(void) {
    use_patch(&PULSE8, 0, 0);
    set_period(&voices[0], 2320);
    voices[0].phase[0] = 0;
    uint32_t cycle = (1u << PHASE_BITS) / voices[0].inc[0];
    int high = 0;
    double sum = 0;
    for (uint32_t i = 0; i < 10 * cycle; i++) {
        int32_t y = wave_sample(&voices[0]);
        high += y > 0;
        sum += y;
    }
    double duty = (double)high / (10 * cycle);
    CHECK(fabs(duty - 0.125) < 0.01, "wave: a 12.5% pulse is high 12.5% of the cycle");
    CHECK(fabs(sum / (10 * cycle)) < 300, "wave: a narrow pulse carries no DC");

    use_patch(&TRI_2A03, 0, 0);
    voices[0].inc[0] = 1u << (PHASE_BITS - 5);
    voices[0].phase[0] = (1u << (PHASE_BITS - 6)) - voices[0].inc[0];
    int exact = 1;
    for (int i = 0; i < 64; i++) {
        int s = i % 32, level = s < 16 ? 15 - s : s - 16;
        exact &= wave_sample(&voices[0]) == (2 * level - 15) * 32767 / 15;
    }
    CHECK(exact, "wave: the 2A03 triangle steps 15..0, 0..15 at its 16 levels");

    use_patch(&SAW, 0, 0);
    set_period(&voices[0], 145);
    voices[0].phase[0] = 0;
    int bounded = 1;
    for (int i = 0; i < 20000; i++) {
        int32_t y = wave_sample(&voices[0]);
        bounded &= y >= -32768 && y <= 32768;
    }
    use_patch(&PULSE5, 0, 0);
    set_period(&voices[0], 8);
    for (int i = 0; i < 20000; i++) {
        int32_t y = wave_sample(&voices[0]);
        bounded &= y >= -65536 && y <= 65536;
    }
    CHECK(bounded, "wave: corrected edges stay within the shape's range, also at high pitch and 5% duty");
    CHECK(scale_limit(&SAW) == ((int64_t)(INT32_MAX / 65536 - 1) << 12 | 0xFFF), "wave: scale limit covers a 2x pulse");
    CHECK(frac_q15(1, 3) == 10922 && frac_q15(1u << 26, 3u << 26) == 10922, "wave: Q15 ratio at small and large increments");
}

static void test_wave_routing_and_envelope(void) {
    CHECK(!same_as_stock(&PULSE8, 145, 0x3E, 15, 0, 0), "wave route: a tone-only channel is revoiced");
    CHECK(same_as_stock(&PULSE8, 145, 0x36, 15, 0, 0), "wave route: tone + noise passes the AY through");
    CHECK(same_as_stock(&SAW, 145, 0x3E, 0x10, 100, 0x08), "wave route: audio-rate envelope passes the AY through");
    use_patch(&TRI_2A03, 0, 0);
    PSG *p = new_psg();
    tone_a(p, NULL, 145, 0x10, 0x3E);
    wr(p, NULL, 11, 0x00);
    wr(p, NULL, 12, 0x04);
    wr(p, NULL, 13, 0x00);
    const int n = 50000;
    double *buf = malloc(sizeof(double) * n);
    render(p, buf, n);
    double early = ac_rms(buf + 512, 2048), late = ac_rms(buf + n - 2048, 2048);
    CHECK(early > 500 && late == 0 && buf[n - 1] == 0, "wave envelope: the 2A03 triangle follows the AY envelope down to silence");
    free(buf);
    PSG_delete(p);
    set_period(&voices[0], 1);
    CHECK(voices[0].inc[0] == 0 && wave_sample(&voices[0]) == 0, "wave: a tone above Nyquist is muted");
}

#define FILTERED(shape, duty, cut) { 0, 0, { 1, 1, 1, 1 }, { 0, 0, 0, 0 }, 0, REVOICE_WAVE, shape, duty, cut }

static double filter_gain_db(voice *v, double hz) {
    const int n = 40000, settle = 20000;
    double in = 0, out = 0;
    v->ic1 = v->ic2 = 0;
    for (int i = 0; i < n; i++) {
        int32_t x = (int32_t)lround(16384 * sin(2 * M_PI * hz * i / RATE));
        int32_t y = filter_sample(v, x);
        if (i >= settle) { in += (double)x * x; out += (double)y * y; }
    }
    return 10 * log10(out / in);
}

static void test_filter_response(void) {
    double fc = (double)CLK / (16.0 * 145) * 2.27;
    revoice_patch flat = FILTERED(REVOICE_SAW, 0, 2.27f);
    use_patch(&flat, 0, 0);
    set_period(&voices[0], 145);
    double pass = filter_gain_db(&voices[0], fc / 8), at = filter_gain_db(&voices[0], fc), stop = filter_gain_db(&voices[0], fc * 4);
    printf("  low-pass at %.0f Hz: %+.2f dB at fc/8, %+.2f at fc, %+.2f at 4 fc\n", fc, pass, at, stop);
    CHECK(fabs(pass) < 0.3 && fabs(at + 3.01) < 0.5 && stop < -22 && stop > -26,
          "filter: the low-pass passes, is -3 dB at the cutoff and falls 12 dB/oct");
}

static void test_filter_stability(void) {
    static const struct { int tp; float cut; } cases[] = { { 4, 32.0f }, { 4095, 0.5f }, { 8, 16.0f }, { 36, 1.0f } };
    int bounded = 1, settles = 1;
    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        revoice_patch p = FILTERED(REVOICE_PULSE, 8192, cases[c].cut);
        use_patch(&p, 0, 0);
        set_period(&voices[0], (uint32_t)cases[c].tp);
        for (int i = 0; i < 400000; i++) {
            int32_t y = filter_sample(&voices[0], (i / 7) % 2 ? 65536 : -65536);
            bounded &= y >= -FILTER_MAX && y <= FILTER_MAX && !isnan(voices[0].ic1) && !isnan(voices[0].ic2);
        }
        for (int i = 0; i < 400000; i++) filter_sample(&voices[0], 0);
        settles &= fabsf(voices[0].ic1) < 1 && fabsf(voices[0].ic2) < 1;
    }
    CHECK(bounded, "filter: full-scale input at every cutoff stays bounded");
    CHECK(settles, "filter: silence after any input decays to rest");
}

static double h3_db(const revoice_patch *p, int tp, int vol) {
    use_patch(p, 0, 0);
    PSG *q = new_psg();
    tone_a(q, NULL, tp, vol, 0x3E);
    const int n = 1 << 16;
    double *buf = malloc(sizeof(double) * n);
    render(q, buf, n);
    double f0 = (double)CLK / (16.0 * tp);
    double r = 20 * log10(amp_at(buf + 4096, n - 4096, 3 * f0) / amp_at(buf + 4096, n - 4096, f0));
    free(buf);
    PSG_delete(q);
    return r;
}

static void test_filter_tracking(void) {
    revoice_patch p = FILTERED(REVOICE_SAW, 0, 2.0f);
    double lo = h3_db(&p, 580, 15), mid = h3_db(&p, 145, 15), hi = h3_db(&p, 36, 15), raw = h3_db(&SAW, 145, 15);
    printf("  3rd harmonic vs fundamental, saw cut at 2x: %+.1f / %+.1f / %+.1f dB at 110/440/1760 Hz (unfiltered %+.1f)\n",
           lo, mid, hi, raw);
    CHECK(fabs(lo - mid) < 1 && fabs(hi - mid) < 1.5, "filter: the cutoff follows the note, so every pitch is equally dark");
    CHECK(mid < raw - 6, "filter: and it is darker than the unfiltered voice");
}

static void test_filter_pitch_and_loudness(void) {
    revoice_patch patches[] = {
        FILTERED(REVOICE_SAW, 0, 2.0f), FILTERED(REVOICE_PULSE, 8192, 3.0f), FILTERED(REVOICE_TRIANGLE, 0, 1.5f), RICH,
    };
    patches[3].cutoff = 4.0f;
    static const struct { int tp; double tol; } freqs[] = { { 580, 2.0 }, { 145, 1.0 }, { 36, 2.0 } };
    static const int vols[] = { 15, 8, 3 };
    const int n = 1 << 17, skip = 2048;
    double *a = malloc(sizeof(double) * n), *b = malloc(sizeof(double) * n);
    double worst_db = 0, worst_cent = 0;
    int ok = 1;
    for (size_t pi = 0; pi < sizeof patches / sizeof patches[0]; pi++)
        for (int fi = 0; fi < 3; fi++)
            for (int vi = 0; vi < 3; vi++) {
                use_patch(&patches[pi], 0, 0);
                PSG *p = new_psg(), *q = new_psg();
                tone_a(p, q, freqs[fi].tp, vols[vi], 0x3E);
                render(p, a, n);
                render_stock(q, b, n);
                double db = 20 * log10(ac_rms(a + skip, n - skip) / ac_rms(b + skip, n - skip));
                double want = (double)CLK / (16.0 * freqs[fi].tp);
                double cents = fabs(1200 * log2(peak_near(a, n, want) / want));
                if (fabs(db) > worst_db) worst_db = fabs(db);
                if (cents > worst_cent) worst_cent = cents;
                if (fabs(db) > freqs[fi].tol || cents > 0.5) {
                    ok = 0;
                    printf("  filtered patch %zu TP %d vol %d: %+.2f dB, %.3f cent\n", pi, freqs[fi].tp, vols[vi], db, cents);
                }
                PSG_delete(p);
                PSG_delete(q);
            }
    free(a);
    free(b);
    printf("  filtered voices: worst loudness %.2f dB, worst pitch %.4f cent\n", worst_db, worst_cent);
    CHECK(ok, "filter: pitch within 0.5 cent and loudness within the G3 tolerances with the filter on");
    revoice_patch big = FILTERED(REVOICE_SAW, 0, 2.0f);
    CHECK(scale_limit(&big) == ((int64_t)(INT32_MAX / FILTER_MAX - 1) << 12 | 0xFFF), "filter: scale limit covers the filtered peak");
}

#define PWM(duty, span, hz) { 0, 0, { 1, 1, 1, 1 }, { 0, 0, 0, 0 }, 0, REVOICE_WAVE, REVOICE_PULSE, duty, 0.0f, span, hz }
static const revoice_patch PWM_SLOW = PWM(6554, 26214, 0.5f);
static const revoice_patch PWM_EDGE = PWM(3277, 58982, 20.0f);

static double band_limit_error(const revoice_patch *patch, int tp, int n, int skip) {
    use_patch(patch, 0, 0);
    voice *v = &voices[0];
    set_period(v, (uint32_t)tp);
    int harmonics = (int)((RATE / 2.0) / ((double)CLK / (16.0 * tp)));
    double err = 0, ref = 0;
    for (int i = 0; i < n + skip; i++) {
        double y = wave_sample(v);
        double p = (double)v->phase[0] / (1u << PHASE_BITS);
        uint32_t tri = ((v->pwm_phase & 0x80000000u) ? ~v->pwm_phase : v->pwm_phase) >> 15;
        double d = (v->patch.duty + ((tri * v->patch.duty_span) >> 16)) / 65536.0;
        double x = 0;
        for (int k = 1; k <= harmonics; k++)
            x += 2 / (M_PI * k) * (sin(2 * M_PI * k * p) + sin(2 * M_PI * k * (d - p)));
        x *= 32768;
        if (i >= skip) {
            err += (y - x) * (y - x);
            ref += x * x;
        }
    }
    return err / ref;
}

static void test_pwm_sweep(void) {
    use_patch(&PWM_SLOW, 0, 0);
    set_period(&voices[0], 145);
    uint32_t lo = UINT32_MAX, hi = 0;
    int last_min = -1, period = 0, steps_ok = 1;
    uint32_t prev = pulse_width(&voices[0]);
    for (int i = 1; i < 5 * RATE; i++) {
        uint32_t w = pulse_width(&voices[0]);
        if (w < lo) lo = w;
        if (w > hi) hi = w;
        steps_ok &= (w > prev ? w - prev : prev - w) <= 2;
        if (w == 6554 && prev != 6554) {
            if (last_min >= 0) period = i - last_min;
            last_min = i;
        }
        prev = w;
    }
    printf("  pwm sweep: %u-%u, one cycle every %d samples\n", lo, hi, period);
    CHECK(lo == 6554 && hi >= 32768 - 2 && hi <= 32768, "pwm: the width stays within duty_min and duty_max and reaches both");
    CHECK(abs(period - 2 * RATE) <= 2, "pwm: one full sweep cycle per 1/pwm_hz seconds");
    CHECK(steps_ok, "pwm: the width moves smoothly, without jumps");

    use_patch(&PULSE8, 0, 0);
    int fixed = 1;
    for (int i = 0; i < 1000; i++) fixed &= pulse_width(&voices[0]) == 8192;
    CHECK(fixed && voices[0].pwm_phase == 0, "pwm: a fixed-width pulse keeps its width and does not sweep");

    use_patch(&PWM_EDGE, 0, 0);
    int bounded = 1;
    int64_t sum = 0;
    for (int tp = 0; tp < 2; tp++) {
        set_period(&voices[0], tp ? 8 : 145);
        voices[0].pwm_phase = 0;
        voices[0].phase[0] = 0;
        int n = RATE / 20 * 20;
        for (int i = 0; i < n; i++) {
            int32_t y = wave_sample(&voices[0]);
            bounded &= y >= -65536 && y <= 65536;
            if (tp == 0) sum += y;
        }
        if (tp == 0) printf("  pwm DC over whole sweeps at 440 Hz: %.1f\n", (double)sum / n);
        if (tp == 0) CHECK(llabs(sum / n) < 300, "pwm: a sweeping pulse carries no DC");
    }
    CHECK(bounded, "pwm: corrected edges stay within range across the full 5-95% sweep, also at high pitch");
    CHECK(voices[0].pwm_inc == (uint32_t)(20.0f * (4294967296.0f / RATE)), "pwm: the sweep increment follows pwm_hz and the sample rate");
}

static void test_pwm_pitch_and_aliasing(void) {
    static const int pitch_tps[] = { 580, 145, 36, 8 };
    static const int alias_tps[] = { 145, 36, 18 };
    const int n = 1 << 18;
    double *a = malloc(sizeof(double) * n), *b = malloc(sizeof(double) * n);
    double worst = 0;
    for (size_t t = 0; t < sizeof pitch_tps / sizeof pitch_tps[0]; t++) {
        use_patch(&PWM_SLOW, 0, 0);
        PSG *p = new_psg();
        tone_a(p, NULL, pitch_tps[t], 15, 0x3E);
        render(p, a, n);
        double want = (double)CLK / (16.0 * pitch_tps[t]);
        double cents = fabs(1200 * log2(peak_near(a, n, want) / want));
        if (cents > worst) worst = cents;
        PSG_delete(p);
    }
    printf("  pwm pitch: worst %.4f cent\n", worst);
    CHECK(worst <= 0.5, "pwm pitch: the fundamental stays within 0.5 cent while the width sweeps");

    const int m = 1 << 16, skip = 2048;
    int ok = 1;
    for (size_t t = 0; t < sizeof alias_tps / sizeof alias_tps[0]; t++) {
        double f0 = (double)CLK / (16.0 * alias_tps[t]);
        PSG *q = new_psg();
        tone_a(q, NULL, alias_tps[t], 15, 0x3E);
        render_stock(q, b, m + skip);
        double ay = inharmonic_share(b + skip, m, f0);
        PSG_delete(q);
        double pwm = band_limit_error(&PWM_SLOW, alias_tps[t], m, skip);
        double fixed = band_limit_error(&PULSE8, alias_tps[t], m, skip);
        printf("  aliasing at %.0f Hz: pwm 10-50%% %.2e, fixed 12.5%% %.2e (AY square %.2e)\n", f0, pwm, fixed, ay);
        if (pwm > ay) ok = 0;
    }
    free(a);
    free(b);
    CHECK(ok, "pwm aliasing: the error against an ideal band-limited sweep stays below the AY square's off-harmonic share");
}

static void test_pwm_loudness(void) {
    static const struct { int tp; double tol; } freqs[] = { { 580, 2.0 }, { 145, 1.0 }, { 36, 2.0 } };
    static const int vols[] = { 15, 8, 3 };
    const int n = 16384, skip = 1024;
    revoice_patch whole = PWM_SLOW;
    whole.pwm_hz = 3.0f * RATE / (n - skip);
    double *a = malloc(sizeof(double) * n), *b = malloc(sizeof(double) * n);
    double worst = 0;
    int ok = 1;
    for (int fi = 0; fi < 3; fi++)
        for (int vi = 0; vi < 3; vi++) {
            use_patch(&whole, 0, 0);
            PSG *p = new_psg(), *q = new_psg();
            tone_a(p, q, freqs[fi].tp, vols[vi], 0x3E);
            render(p, a, n);
            render_stock(q, b, n);
            double db = 20 * log10(ac_rms(a + skip, n - skip) / ac_rms(b + skip, n - skip));
            if (fabs(db) > worst) worst = fabs(db);
            if (fabs(db) > freqs[fi].tol) {
                ok = 0;
                printf("  pwm loudness: TP %d vol %d off by %+.2f dB\n", freqs[fi].tp, vols[vi], db);
            }
            PSG_delete(p);
            PSG_delete(q);
        }
    printf("  pwm loudness over whole sweeps: worst %.2f dB\n", worst);
    CHECK(ok, "pwm loudness: AC RMS over whole sweeps matches the AY square (1 dB at 440 Hz, 2 dB at 110/1760 Hz)");

    use_patch(&PWM_SLOW, 0, 0);
    PSG *p = new_psg(), *q = new_psg();
    tone_a(p, q, 145, 15, 0x3E);
    const int len = 2 * RATE;
    double *c = malloc(sizeof(double) * len), *d = malloc(sizeof(double) * 4096);
    render(p, c, len);
    render_stock(q, d, 4096);
    double ref = ac_rms(d + skip, 4096 - skip), quiet = 1e9, loud = 0;
    for (int i = 0; i + 1250 <= len; i += 1250) {
        double r = ac_rms(c + i, 1250);
        if (r < quiet) quiet = r;
        if (r > loud) loud = r;
    }
    printf("  pwm loudness within a 10-50%% sweep: %+.2f to %+.2f dB\n", 20 * log10(quiet / ref), 20 * log10(loud / ref));
    CHECK(20 * log10(loud / quiet) < 6, "pwm loudness: the swing across a 10-50% sweep stays under 6 dB");
    free(a);
    free(b);
    free(c);
    free(d);
    PSG_delete(p);
    PSG_delete(q);
}

static void test_pwm_determinism(void) {
    double a[8192], b[8192];
    for (int r = 0; r < 2; r++) {
        use_patch(&PWM_EDGE, 0, 0);
        PSG *s = new_psg();
        tone_a(s, NULL, 200, 12, 0x3E);
        render(s, r ? b : a, 8192);
        PSG_delete(s);
    }
    CHECK(memcmp(a, b, sizeof a) == 0, "pwm determinism: identical init and input render identically");
}

#define ZRATE 22050
#define ZLEN  12000
static int8_t g_zdata[4][ZLEN];
static revoice_zone g_zones[4];
static const int ZPERIOD[4] = { 200, 100, 50, 25 };

static void make_zones(void) {
    for (int k = 0; k < 4; k++) {
        int p = ZPERIOD[k];
        double root = (double)ZRATE / p, peak = 0, *x = malloc(sizeof(double) * ZLEN);
        for (int i = 0; i < ZLEN; i++) {
            x[i] = 0;
            for (int h = 1; h * root < 9000; h++) x[i] += sin(2 * M_PI * h * i / p) / h;
            if (fabs(x[i]) > peak) peak = fabs(x[i]);
        }
        for (int i = 0; i < ZLEN; i++) g_zdata[k][i] = (int8_t)lround(x[i] / peak * 120);
        free(x);
        int start = 10 * p, loops = (ZLEN - start) / p;
        g_zones[k] = (revoice_zone){ g_zdata[k], (uint32_t)start, (uint32_t)(start + loops * p), ZRATE, (float)root };
    }
}

static revoice_patch sample_patch(int n) {
    revoice_patch p = { 0, 0, { 1, 1, 1, 1 }, { 0, 0, 0, 0 }, 0, REVOICE_SAMPLE };
    p.zones = g_zones;
    p.n_zones = (uint8_t)n;
    return p;
}

static double frame_rms(const double *x, int n) {
    double s = 0;
    for (int i = 0; i < n; i++) s += x[i] * x[i];
    return sqrt(s / n);
}

static void test_sample_pitch_and_loudness(void) {
    revoice_patch p = sample_patch(4);
    static const struct { int tp; double tol; } freqs[] = { { 580, 2.0 }, { 145, 1.0 }, { 36, 2.0 } };
    static const int vols[] = { 15, 8, 3 };
    const int n = 1 << 17, skip = 2048;
    double *a = malloc(sizeof(double) * n), *b = malloc(sizeof(double) * n);
    double worst_db = 0, worst_cent = 0;
    int ok = 1;
    for (int fi = 0; fi < 3; fi++)
        for (int vi = 0; vi < 3; vi++) {
            use_patch(&p, 0, 0);
            PSG *x = new_psg(), *q = new_psg();
            tone_a(x, q, freqs[fi].tp, vols[vi], 0x3E);
            render(x, a, n);
            render_stock(q, b, n);
            double db = 20 * log10(ac_rms(a + skip, n - skip) / ac_rms(b + skip, n - skip));
            double want = (double)CLK / (16.0 * freqs[fi].tp);
            double cents = fabs(1200 * log2(peak_near(a, n, want) / want));
            if (fabs(db) > worst_db) worst_db = fabs(db);
            if (cents > worst_cent) worst_cent = cents;
            if (fabs(db) > freqs[fi].tol || cents > 0.5) {
                ok = 0;
                printf("  sample TP %d vol %d: %+.2f dB, %.3f cent\n", freqs[fi].tp, vols[vi], db, cents);
            }
            PSG_delete(x);
            PSG_delete(q);
        }
    free(a);
    free(b);
    printf("  sample voice: worst loudness %.2f dB, worst pitch %.4f cent\n", worst_db, worst_cent);
    CHECK(ok, "sample: pitch within 0.5 cent and loudness within the G3 tolerances");
    CHECK(scale_limit(&p) == ((int64_t)(INT32_MAX / 32768 - 1) << 12 | 0xFFF), "sample: scale limit covers a full-scale zone");
}

static void test_sample_zones_and_starts(void) {
    revoice_patch p = sample_patch(4);
    use_patch(&p, 0, 0);
    PSG *x = new_psg();
    double buf[4096];
    tone_a(x, NULL, (int)lround(CLK / (16.0 * 230)), 15, 0x3E);
    render(x, buf, 1024);
    CHECK(voices[0].zone == &g_zones[1], "sample: a 230 Hz note plays the 220.5 Hz zone");
    uint16_t since = voices[0].since;
    tone_a(x, NULL, voices[0].period + 2, 15, 0x3E);
    render(x, buf, 1024);
    CHECK(voices[0].zone == &g_zones[1] && voices[0].since > since, "sample: a slide under half a semitone keeps the note playing");
    tone_a(x, NULL, (int)lround(CLK / (16.0 * 330)), 15, 0x3E);
    render(x, buf, 64);
    CHECK(voices[0].zone == &g_zones[2] && voices[0].since <= 64, "sample: a jump to 330 Hz restarts on the 441 Hz zone");
    PSG_delete(x);

    voice v = { 0 };
    v.period = 1000;
    v.last_vol = 2 * 8 + 1;
    CHECK(!note_starts(&v, 1000, 2 * 8 + 1, 0), "onset: a held note is not a start");
    CHECK(note_starts(&v, 1030, 2 * 8 + 1, 0) && note_starts(&v, 971, 2 * 8 + 1, 0), "onset: a pitch move past half a semitone starts");
    CHECK(!note_starts(&v, 1029, 2 * 8 + 1, 0) && !note_starts(&v, 972, 2 * 8 + 1, 0), "onset: a pitch move within half a semitone does not");
    CHECK(note_starts(&v, 1000, 2 * 11 + 1, 0) && !note_starts(&v, 1000, 2 * 10 + 1, 0), "onset: a volume rise of 3 starts, 2 does not");
    CHECK(!note_starts(&v, 1000, 2 * 13 + 1, 1), "onset: envelope mode never starts on volume");
    v.last_vol = 1;
    CHECK(note_starts(&v, 1000, 3, 0) && !note_starts(&v, 1000, 1, 0), "onset: silence to sound starts, silence to silence does not");
}

static void test_sample_split_writes(void) {
    revoice_patch p = sample_patch(4);
    use_patch(&p, 0, 0);
    PSG *x = new_psg();
    double buf[4096];
    tone_a(x, NULL, 145, 15, 0x3E);
    render(x, buf, 4096);
    wr(x, NULL, 8, 4);
    render(x, buf, 2048);
    wr(x, NULL, 8, 15);
    render(x, buf, 256);
    CHECK(voices[0].since <= 256 && voices[0].since > 200, "split: the volume rise starts the note");
    int32_t fading = voices[0].old_scale;
    tone_a(x, NULL, 140, 15, 0x3E);
    render(x, buf, 32);
    CHECK(voices[0].since > 256 && voices[0].old_scale < fading,
          "split: a pitch written one buffer later retunes it, without a second start or a new handoff");
    CHECK(voices[0].step == zone_step(voices[0].zone, 140), "split: the retuned note plays the new pitch");
    render(x, buf, 1024);
    tone_a(x, NULL, 116, 15, 0x3E);
    render(x, buf, 32);
    CHECK(voices[0].since <= 32, "split: a pitch change after the merge window starts a new note");
    render(x, buf, 64);
    tone_a(x, NULL, 36, 15, 0x3E);
    render(x, buf, 32);
    CHECK(voices[0].zone == &g_zones[3] && voices[0].old_zone != 0, "split: a quick change to another zone still restarts and hands off");
    PSG_delete(x);
}

static void test_sample_fade_handoff_ring(void) {
    revoice_patch p = sample_patch(4);
    use_patch(&p, 0, 0);
    PSG *x = new_psg();
    const int n = 50000;
    double *buf = malloc(sizeof(double) * n);
    tone_a(x, NULL, 145, 15, 0x3E);
    render(x, buf, 4096);
    double held = frame_rms(buf + 2048, 2048);
    double first = 0;
    for (int i = 0; i < 10; i++) if (fabs(buf[i]) > first) first = fabs(buf[i]);
    CHECK(first < 0.25 * held * sqrt(2), "sample: a note from silence fades in");

    double end_step = 0;
    for (int i = 2048; i < 4096; i++) if (fabs(buf[i] - buf[i - 1]) > end_step) end_step = fabs(buf[i] - buf[i - 1]);
    tone_a(x, NULL, 116, 15, 0x3E);
    render(x, buf, 4096);
    double steady = frame_rms(buf + 2048, 2048), after = 0, step = 0;
    double during = frame_rms(buf, HANDOFF_LEN) / steady;
    for (int i = HANDOFF_LEN + 250; i + 250 <= 2048; i += 250) {
        double r = frame_rms(buf + i, 250) / steady;
        if (r > after) after = r;
    }
    for (int i = 1; i < 64; i++) if (fabs(buf[i] - buf[i - 1]) > step) step = fabs(buf[i] - buf[i - 1]);
    printf("  sample handoff: %+.2f dB over the 15 ms handoff, loudest 5 ms after it %+.2f dB, vs steady\n",
           20 * log10(during), 20 * log10(after));
    CHECK(20 * log10(during) < 3.7 && 20 * log10(after) < 0.5, "sample: a legato change overlaps for 15 ms, then holds steady");
    CHECK(step < 2 * end_step, "sample: a legato change adds no step");
    CHECK(voices[0].old_zone == 0, "sample: the handoff ends within 15 ms");

    double before = frame_rms(buf + 2048, 2048);
    wr(x, NULL, 8, 0);
    render(x, buf, n);
    double at_tau = frame_rms(buf + 3000 - 250, 500) / before;
    printf("  sample ring-out: %.2f of the level 60 ms after the note ends\n", at_tau);
    CHECK(at_tau > 0.28 && at_tau < 0.45, "sample: a note ending in silence rings out with a 60 ms time constant");
    CHECK(buf[n - 1] == 0 && voices[0].scale == 0, "sample: the ring-out reaches silence");
    free(buf);
    PSG_delete(x);
}

static void test_sample_loop_and_bounds(void) {
    revoice_patch p = sample_patch(4);
    use_patch(&p, 0, 0);
    PSG *x = new_psg();
    const int n = 2 * RATE;
    double *buf = malloc(sizeof(double) * n);
    tone_a(x, NULL, 145, 15, 0x3E);
    render(x, buf, n);
    double early = 0, all = 0;
    for (int i = 4097; i < n; i++) {
        double d = fabs(buf[i] - buf[i - 1]);
        if (i < 4097 + 2000 && d > early) early = d;
        if (d > all) all = d;
    }
    CHECK(all <= early * 1.05, "sample: loop wraps add no step beyond the waveform's own");
    free(buf);
    PSG_delete(x);

    uint32_t pos = (g_zones[2].loop_end - 1) << 16 | 0x8000;
    int32_t y = zone_read(&g_zones[2], &pos, 0x18000);
    int32_t want = (g_zdata[2][g_zones[2].loop_end - 1] * 256 + g_zdata[2][g_zones[2].loop_start] * 256) / 2;
    CHECK(abs(y - want) <= 1 && pos >> 16 == g_zones[2].loop_start + 1, "sample: interpolation and wrap at the loop end use the loop start");

    double a[8192], b[8192];
    int bounded = 1;
    for (int r = 0; r < 2; r++) {
        use_patch(&p, 0, 0);
        PSG *s = new_psg();
        for (int k = 0; k < 8; k++) {
            tone_a(s, NULL, k & 1 ? 36 : 290, 15 - k, 0x3E);
            render(s, r ? b + k * 1024 : a + k * 1024, 1024);
        }
        PSG_delete(s);
    }
    for (int i = 0; i < 8192; i++) bounded &= fabs(a[i]) <= 2 * AY_FULL;
    CHECK(memcmp(a, b, sizeof a) == 0, "sample: identical init and input render identically");
    CHECK(bounded, "sample: rapid restarts with handoffs stay within twice the AY square's swing");
    CHECK(!same_as_stock(&p, 145, 0x3E, 15, 0, 0) && same_as_stock(&p, 145, 0x36, 15, 0, 0),
          "sample: tone-only is revoiced, tone + noise passes the AY through");
}

static void test_sample_aliasing(void) {
    static const int tps[] = { 145, 36, 18 };
    revoice_patch p = sample_patch(4);
    const int n = 1 << 16, skip = 4096;
    double *a = malloc(sizeof(double) * (n + skip)), *b = malloc(sizeof(double) * (n + skip));
    int ok = 1;
    for (size_t t = 0; t < sizeof tps / sizeof tps[0]; t++) {
        double f0 = (double)CLK / (16.0 * tps[t]);
        PSG *q = new_psg(), *x = new_psg();
        tone_a(q, NULL, tps[t], 15, 0x3E);
        render_stock(q, b, n + skip);
        use_patch(&p, 0, 0);
        tone_a(x, NULL, tps[t], 15, 0x3E);
        render(x, a, n + skip);
        double ay = inharmonic_share(b + skip, n, f0), s = inharmonic_share(a + skip, n, f0);
        printf("  aliasing at %.0f Hz: sample %.2e (AY square %.2e)\n", f0, s, ay);
        if (s > ay) ok = 0;
        PSG_delete(q);
        PSG_delete(x);
    }
    free(a);
    free(b);
    CHECK(ok, "sample aliasing: no more inharmonic energy than the AY square at the same pitch");
}


static int32_t fm_reference(voice *v, int32_t mod_scale) {
    const revoice_patch *p = &v->patch;
    uint8_t carriers = CARRIERS[p->algorithm];
    int32_t o[REVOICE_OPS];
    int32_t out = 0;
    for (int k = 0; k < REVOICE_OPS; k++) {
        v->phase[k] += v->inc[k];
        int32_t lvl = p->level[k];
        if (!(carriers & (1u << k))) lvl = (lvl * mod_scale) >> 15;
        if (lvl == 0 || v->inc[k] == 0) {
            o[k] = 0;
            continue;
        }
        uint32_t ph = v->phase[k];
        if (k == 0) {
            if (p->feedback) ph += (uint32_t)((v->fb[0] + v->fb[1]) >> 1) << (p->feedback + FB_SHIFT_BASE);
        } else {
            int32_t mod = 0;
            for (int s = 0; s < k; s++)
                if (MOD_SRC[p->algorithm][k] & (1u << s)) mod += o[s];
            ph += (uint32_t)mod << MOD_SHIFT;
        }
        o[k] = (sine(ph) * lvl) >> 15;
        if (carriers & (1u << k)) out += o[k];
    }
    v->fb[1] = v->fb[0];
    v->fb[0] = o[0];
    return out;
}

static void test_fm_paths_match_reference(void) {
    uint32_t seed = 12345;
    int same = 1, algs = 0, muted = 0;
    use_patch(&SINE, 0, 0);
    for (int trial = 0; trial < 4000; trial++) {
        voice a, b;
        memset(&a, 0, sizeof a);
        for (int k = 0; k < REVOICE_OPS; k++) seed = seed * 1103515245u + 12345u, a.phase[k] = seed;
        a.patch.algorithm = (uint8_t)(trial & 7);
        a.patch.feedback = (uint8_t)((trial >> 3) & 7);
        for (int k = 0; k < REVOICE_OPS; k++) {
            seed = seed * 1103515245u + 12345u;
            a.patch.mul[k] = (uint8_t)(1 + (seed >> 8) % 15);
            a.patch.level[k] = (seed >> 20) % 5 == 0 ? 0 : (uint16_t)((seed >> 12) & 0x7FFF);
        }
        seed = seed * 1103515245u + 12345u;
        set_period(&a, MIN_PERIOD + (seed >> 8) % 600);
        for (int k = 0; k < REVOICE_OPS; k++) muted += a.inc[k] == 0;
        seed = seed * 1103515245u + 12345u;
        int32_t mod_scale = (int32_t)((seed >> 9) % 32769);
        b = a;
        for (int n = 0; n < 64; n++) same &= fm_sample(&a, mod_scale) == fm_reference(&b, mod_scale);
        same &= memcmp(&a, &b, sizeof a) == 0;
        algs |= 1 << a.patch.algorithm;
    }
    CHECK(same && algs == 0xFF && muted > 100, "fm: every algorithm's path matches the operator graph bit for bit, state included");
}


static int32_t wave_reference(voice *v) {
    uint32_t dt = v->inc[0];
    if (dt == 0) return 0;
    uint32_t t = v->phase[0] = (v->phase[0] + dt) & PHASE_MASK;
    switch (v->patch.shape) {
    case REVOICE_PULSE: {
        uint32_t duty = pulse_width(v);
        uint32_t edge = duty << (PHASE_BITS - 16);
        int32_t y = t < edge ? 32768 : -32768;
        y += blep(t, dt) - blep((t - edge) & PHASE_MASK, dt);
        return y - ((int32_t)duty - 32768);
    }
    case REVOICE_SAW:
        return (int32_t)(t >> (PHASE_BITS - 16)) - 32768 - blep(t, dt);
    case REVOICE_TRIANGLE: {
        int32_t r = (int32_t)(t >> (PHASE_BITS - 17));
        return t < (1u << (PHASE_BITS - 1)) ? r - 32768 : 98304 - r;
    }
    default:
        return tri_2a03[t >> (PHASE_BITS - 5)];
    }
}

static uint32_t lcg(uint32_t *seed) {
    *seed = *seed * 1103515245u + 12345u;
    return *seed >> 8;
}

static void random_wave(revoice_patch *p, uint32_t *seed, int trial) {
    memset(p, 0, sizeof *p);
    p->type = REVOICE_WAVE;
    p->mul[0] = p->mul[1] = p->mul[2] = p->mul[3] = 1;
    p->shape = (uint8_t)(trial & 3);
    p->duty = (uint16_t)(3277 + lcg(seed) % 55000);
    if (trial & 4) {
        p->duty_span = (uint16_t)(lcg(seed) % (62259u - p->duty));
        p->pwm_hz = 0.05f + (float)(lcg(seed) % 2000) / 100.0f;
    }
    p->cutoff = (trial & 8) ? 1.0f + (float)(lcg(seed) % 30) : 0.0f;
}

static void test_wave_paths_match_reference(void) {
    uint32_t seed = 777;
    int same = 1, shapes = 0, muted = 0;
    for (int trial = 0; trial < 64; trial++) {
        revoice_patch p;
        random_wave(&p, &seed, trial);
        use_patch(&p, 0, 0);
        voice a = voices[0];
        set_period(&a, MIN_PERIOD + lcg(&seed) % 2000);
        a.phase[0] = lcg(&seed) << 8;
        a.pwm_phase = lcg(&seed) << 8;
        if (trial % 8 == 7) a.inc[0] = 0;
        muted += a.inc[0] == 0;
        voice b = a;
        for (int n = 0; n < 4000; n++) same &= wave_sample(&a) == wave_reference(&b);
        same &= memcmp(&a, &b, sizeof a) == 0;
        shapes |= 1 << p.shape;
    }
    CHECK(same && shapes == 0xF && muted > 0, "wave: every shape's path matches the per-sample switch bit for bit, state included");
}

static void test_block_path_matches_per_sample(void) {
    uint32_t seed = 4242;
    int same = 1, kinds = 0;
    for (int trial = 0; trial < 96; trial++) {
        revoice_patch p;
        if (trial & 1) {
            random_wave(&p, &seed, trial >> 1);
        } else {
            p = RICH;
            p.algorithm = (uint8_t)((trial >> 1) & 7);
            p.feedback = (uint8_t)(lcg(&seed) & 7);
            p.cutoff = (trial & 2) ? 2.0f + (float)(lcg(&seed) % 20) : 0.0f;
        }
        use_patch(&p, (trial & 4) ? 11 : 0, (trial & 8) ? 20000 : 0);
        voice a = voices[0];
        set_period(&a, MIN_PERIOD + lcg(&seed) % 1500);
        voice b = a;
        for (int blk = 0; blk < 40; blk++) {
            uint8_t vol[REVOICE_BLOCK];
            int quiet = lcg(&seed) % 4 == 0;
            for (int j = 0; j < REVOICE_BLOCK; j++) vol[j] = quiet ? 0 : (uint8_t)(lcg(&seed) % 32);
            int32_t out_a[REVOICE_BLOCK] = { 0 }, out_b[REVOICE_BLOCK] = { 0 };
            int snd_a = p.type == REVOICE_FM ? fm_block(&a, vol, out_a, REVOICE_BLOCK)
                                             : wave_block(&a, vol, out_a, REVOICE_BLOCK);
            int snd_b = 0;
            for (int j = 0; j < REVOICE_BLOCK; j++) {
                out_b[j] = voice_out(&b, vol[j]);
                snd_b |= out_b[j] != 0;
            }
            same &= snd_a == snd_b && memcmp(out_a, out_b, sizeof out_a) == 0;
        }
        same &= memcmp(&a, &b, sizeof a) == 0;
        kinds |= 1 << (p.type == REVOICE_FM ? 0 : 1 + p.shape);
    }
    CHECK(same && kinds == 0x1F, "block path: FM and every wave shape match voice_out sample by sample, state included");
}

int main(void) {
    test_wave_paths_match_reference();
    test_block_path_matches_per_sample();
    test_fm_paths_match_reference();
    test_increment_accuracy();
    test_level_slew();
    test_pitch_dft();
    test_loudness();
    test_bessel_sidebands();
    test_routing();
    test_envelope_follow();
    test_crossfade();
    test_nyquist_mute();
    test_ladder_and_filter();
    test_calibration();
    test_scale_arithmetic();
    test_silence_and_determinism();
    test_wave_pitch();
    test_wave_loudness();
    test_wave_aliasing();
    test_wave_shapes();
    test_wave_routing_and_envelope();
    test_filter_response();
    test_filter_stability();
    test_filter_tracking();
    test_filter_pitch_and_loudness();
    test_pwm_sweep();
    test_pwm_pitch_and_aliasing();
    test_pwm_loudness();
    test_pwm_determinism();
    make_zones();
    test_sample_pitch_and_loudness();
    test_sample_zones_and_starts();
    test_sample_split_writes();
    test_sample_fade_handoff_ring();
    test_sample_loop_and_bounds();
    test_sample_aliasing();
    printf("%s: %d/%d checks passed\n", g_fail ? "FAIL" : "PASS", g_pass, g_pass + g_fail);
    return g_fail ? 1 : 0;
}
