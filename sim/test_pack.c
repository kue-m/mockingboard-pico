#include "mb_revoice.c"
#include "mb_revoice_pack_gen.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CLK  1020484
#define AY_FULL (255 << 4)
#define RATE 50000

static int g_pass, g_fail;
#define CHECK(cond, msg) do { if (cond) g_pass++; else { g_fail++; printf("FAIL: %s\n", msg); } } while (0)

static PSG *new_psg(void) {
    PSG *p = PSG_new(CLK, RATE);
    PSG_setVolumeMode(p, EMU2149_VOL_AY_3_8910);
    PSG_reset(p);
    return p;
}

static void tone(PSG *p, int ch, int tp, int vol) {
    PSG_writeReg(p, 2 * ch, tp & 0xFF);
    PSG_writeReg(p, 2 * ch + 1, tp >> 8);
    PSG_writeReg(p, 7, 0x3F & ~(1 << ch));
    PSG_writeReg(p, 8 + ch, vol);
}

static double ac_rms(const double *x, int n) {
    double m = 0, s = 0;
    for (int i = 0; i < n; i++) m += x[i];
    m /= n;
    for (int i = 0; i < n; i++) s += (x[i] - m) * (x[i] - m);
    return sqrt(s / n);
}

static double loudness_db(int v, int tp, int vol, int ladder, double *peak) {
    revoice_pack pk = MB_REVOICE_PACKS[0];
    if (!ladder) pk.ladder_unit = 0;
    PSG *p = new_psg(), *q = new_psg();
    revoice_init(&pk, p->voltbl, CLK, RATE);
    tone(p, v % 3, tp, vol);
    tone(q, v % 3, tp, vol);
    const int n = 16384, skip = 1024;
    double *a = malloc(sizeof(double) * n), *b = malloc(sizeof(double) * n);
    int32_t blk[REVOICE_BLOCK];
    for (int i = 0; i < n; i += REVOICE_BLOCK) {
        revoice_block(p, v / 3, blk, REVOICE_BLOCK);
        for (int j = 0; j < REVOICE_BLOCK; j++) a[i + j] = blk[j];
    }
    for (int i = 0; i < n; i++) {
        PSG_calc(q);
        b[i] = q->ch_out[0] + q->ch_out[1] + q->ch_out[2];
    }
    *peak = 0;
    for (int i = skip; i < n; i++) if (fabs(a[i]) > *peak) *peak = fabs(a[i]);
    double db = 20 * log10(ac_rms(a + skip, n - skip) / ac_rms(b + skip, n - skip));
    free(a);
    free(b);
    PSG_delete(p);
    PSG_delete(q);
    return db;
}

int main(void) {
    static const struct { int tp; double tol; } freqs[] = { { 580, 2.0 }, { 145, 1.0 }, { 36, 2.0 } };
    static const int vols[] = { 15, 8, 3 };
    int ok = 1;
    double worst_peak = 0;
    for (int v = 0; v < REVOICE_VOICES; v++) {
        int first = 1;
        for (int k = 0; k < v; k++) if (MB_REVOICE_PACKS[0].voice_patch[k] == MB_REVOICE_PACKS[0].voice_patch[v]) first = 0;
        if (!first) continue;
        printf("  patch %d (voice %d):\n", MB_REVOICE_PACKS[0].voice_patch[v], v);
        for (int f = 0; f < 3; f++)
            for (int i = 0; i < 3; i++) {
                double peak, peak_l;
                double db = loudness_db(v, freqs[f].tp, vols[i], 0, &peak);
                double db_l = loudness_db(v, freqs[f].tp, vols[i], 1, &peak_l);
                if (peak > worst_peak) worst_peak = peak;
                printf("    TP %4d vol %2d: %+5.2f dB (with ladder %+5.2f dB), peak %5.0f\n",
                       freqs[f].tp, vols[i], db, db_l, peak);
                if (fabs(db) > freqs[f].tol) ok = 0;
            }
    }
    printf("  worst single-voice peak %.0f (AY square spans 0..%d)\n", worst_peak, AY_FULL);
    CHECK(ok, "pack G3: every patch tracks the AY square's loudness (ladder excluded)");
    printf("%s: %d/%d checks passed\n", g_fail ? "FAIL" : "PASS", g_pass, g_pass + g_fail);
    return g_fail ? 1 : 0;
}
