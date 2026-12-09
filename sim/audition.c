/* Usage: audition [--stock] [--raw] [--pwm] [--channel N] IN.vgm OUT.wav */
#include "mb_audio.c"

#include <stdio.h>
#include <string.h>

pwm_hw_t g_pwm_hw;
dma_hw_t g_dma_hw;
int g_dma_next_channel;
const volatile void *g_dma_read[16];
uint32_t time_us_32(void) { return 0; }
static void buffers_free(void) { need_fill[0] = need_fill[1] = 1; }
void (*g_tight_loop_hook)(void) = buffers_free;

void    speech_init(int clockHz, int sampleRate) { (void)clockHz; (void)sampleRate; }
void    speech_drain(void) {}
int     speech_live(int c) { (void)c; return 0; }
int32_t speech_sample(int c) { (void)c; return 0; }

#define VGM_RATE 44100
#define AY_CLOCK 1020484

static uint32_t g_clock_now;
static uint32_t clock_now(void) { return g_clock_now; }
static uint32_t ticks_at_sample(uint64_t s) { return (uint32_t)(s * AY_CLOCK / 50000); }

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static uint8_t *read_all(const char *path, long *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    *len = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *d = malloc((size_t)*len);
    if (fread(d, 1, (size_t)*len, f) != (size_t)*len) { free(d); d = NULL; }
    fclose(f);
    return d;
}

typedef struct { double a, b, dc; } analog;
static int16_t analog_out(analog *s, double pwm, int raw) {
    double x = pwm;
    if (!raw) {
        const double k = 0.866;
        s->a += (x - s->a) * k;
        s->b += (s->a - s->b) * k;
        x = s->b;
    }
    s->dc += (x - s->dc) * 0.0006;
    double y = (x - s->dc) * 32.0;
    if (y > 32767) y = 32767;
    if (y < -32768) y = -32768;
    return (int16_t)y;
}

static void wav_header(FILE *f, uint32_t frames) {
    uint32_t data = frames * 4, riff = 36 + data, rate = 50000, byterate = rate * 4;
    uint16_t fmt = 1, ch = 2, block = 4, bits = 16;
    uint32_t sz = 16;
    fwrite("RIFF", 1, 4, f); fwrite(&riff, 4, 1, f); fwrite("WAVE", 1, 4, f);
    fwrite("fmt ", 1, 4, f); fwrite(&sz, 4, 1, f);
    fwrite(&fmt, 2, 1, f); fwrite(&ch, 2, 1, f); fwrite(&rate, 4, 1, f);
    fwrite(&byterate, 4, 1, f); fwrite(&block, 2, 1, f); fwrite(&bits, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&data, 4, 1, f);
}

int main(int argc, char **argv) {
    int stock = 0, raw = 0, pwm = 0, only = -1, a = 1;
    for (; a < argc && argv[a][0] == '-'; a++) {
        if (!strcmp(argv[a], "--stock")) stock = 1;
        else if (!strcmp(argv[a], "--raw")) raw = 1;
        else if (!strcmp(argv[a], "--pwm")) pwm = 1;
        else if (!strcmp(argv[a], "--channel") && a + 1 < argc) only = atoi(argv[++a]);
        else break;
    }
    if (argc - a != 2 || only > 2) {
        fprintf(stderr, "usage: audition [--stock] [--raw] [--pwm] [--channel N] IN.vgm OUT.wav\n");
        return 2;
    }
    long len;
    uint8_t *d = read_all(argv[a], &len);
    if (!d || len < 0x40 || memcmp(d, "Vgm ", 4)) {
        fprintf(stderr, "not a VGM: %s\n", argv[a]);
        return 1;
    }
    audioInit(AY_CLOCK, 50000);
#ifdef MB_REVOICE
    revoice_on = !stock;
#else
    (void)stock;
#endif
    FILE *out = fopen(argv[a + 1], "wb");
    wav_header(out, 0);
    uint32_t frames = 0;
    analog al = { 0, 0, 0 }, ar = { 0, 0, 0 };
    uint64_t vgm_pos = 0;
    int buf = 0;
    long p = (rd32(d + 0x08) >= 0x150) ? 0x34 + rd32(d + 0x34) : 0x40;
    g_clock_now = ticks_at_sample(0) + 64 - ticks_at_sample(SAMP_BUF);
    audio_set_clock(clock_now);
    while (p < len) {
        uint8_t cmd = d[p++];
        uint32_t wait = 0;
        if (cmd == 0xA0) {
            uint8_t reg = d[p], val = d[p + 1];
            p += 2;
            int chip = reg & 0x80 ? 1 : 0;
            reg &= 0x7F;
            if (only >= 0 && reg >= 8 && reg <= 10 && reg - 8 != only) val = 0;
            uint32_t at = (uint32_t)(vgm_pos * AY_CLOCK / VGM_RATE);
            mb_audio_post(ay_cmd_at(AY_OP_REG, chip, reg, at));
            mb_audio_post(ay_cmd_at(AY_OP_DATA, chip, val, at));
            continue;
        } else if (cmd == 0x61) { wait = d[p] | d[p + 1] << 8; p += 2; }
        else if (cmd == 0x62) wait = 735;
        else if (cmd == 0x63) wait = 882;
        else if (cmd >= 0x70 && cmd <= 0x7F) wait = (cmd & 0x0F) + 1;
        else break;
        vgm_pos += wait;
        uint64_t target = vgm_pos * 50000 / VGM_RATE;
        while (frames + SAMP_BUF <= target) {
            g_clock_now = ticks_at_sample(frames + SAMP_BUF) + 64;
            fill_buffer(buf);
            for (int i = 0; i < SAMP_BUF; i++) {
                int16_t s[2];
                if (pwm) {
                    s[0] = (int16_t)(dmabuf[buf][i] & 0xFFFF);
                    s[1] = (int16_t)(dmabuf[buf][i] >> 16);
                } else {
                    s[0] = analog_out(&al, dmabuf[buf][i] & 0xFFFF, raw);
                    s[1] = analog_out(&ar, dmabuf[buf][i] >> 16, raw);
                }
                fwrite(s, 2, 2, out);
            }
            frames += SAMP_BUF;
            buf ^= 1;
#ifdef MB_REVOICE
            switch_pending();
#endif
        }
    }
    fseek(out, 0, SEEK_SET);
    wav_header(out, frames);
    fclose(out);
    free(d);
#ifdef MB_REVOICE
    unsigned limited = (unsigned)g_pwm_limited;
#else
    unsigned limited = 0;
#endif
    printf("wrote %s: %.1f s, clamped %u, limited %u\n", argv[a + 1], frames / 50000.0, (unsigned)g_pwm_clamped, limited);
    return 0;
}
