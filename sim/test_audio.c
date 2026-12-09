/* Golden CRCs recorded from the stock mixer at 6bc9116, the loud scenario at 9d06557. -DMB_AUDIO_GOLDEN_PRINT prints them. */
#include "mb_audio.c"

#include <stdio.h>
#include <string.h>

pwm_hw_t g_pwm_hw;
dma_hw_t g_dma_hw;
int g_dma_next_channel;
const volatile void *g_dma_read[16];
void (*g_tight_loop_hook)(void);

static uint32_t g_us;
uint32_t time_us_32(void) { return g_us += 1000; }

static int g_live[2];
void    speech_init(int clockHz, int sampleRate) { (void)clockHz; (void)sampleRate; }
void    speech_drain(void) {}
int     speech_live(int c) { return g_live[c & 1]; }
int32_t speech_sample(int c) {
    static int32_t t[2];
    if (!g_live[c & 1]) return 0;
    t[c & 1] = (t[c & 1] + 37) % 200;
    return t[c & 1] - 100;
}

static int g_pass, g_fail;
#define CHECK(cond, msg) do { if (cond) g_pass++; else { g_fail++; printf("FAIL: %s\n", msg); } } while (0)

static uint32_t crc32_update(uint32_t crc, const uint32_t *w, int n) {
    for (int i = 0; i < n; i++) {
        uint32_t v = w[i];
        for (int k = 0; k < 4; k++) {
            crc ^= (v >> (8 * k)) & 0xFF;
            for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
        }
    }
    return crc;
}

static void ay(int ch, int reg, int val) {
    mb_audio_post(ay_cmd(AY_OP_REG, ch, (uint8_t)reg));
    mb_audio_post(ay_cmd(AY_OP_DATA, ch, (uint8_t)val));
}

static uint32_t render(int buffers, uint32_t crc) {
    for (int i = 0; i < buffers; i++) {
        ay_drain();
        fill_buffer(i & 1);
        crc = crc32_update(crc, dmabuf[i & 1], SAMP_BUF);
    }
    return crc;
}

static void reset_chips(void) {
    mb_audio_post(ay_cmd(AY_OP_RESET, 0, 0));
    mb_audio_post(ay_cmd(AY_OP_RESET, 1, 0));
    ay_drain();
    g_live[0] = g_live[1] = 0;
}

static uint32_t scenario_silence(void) {
    reset_chips();
    return render(4, 0xFFFFFFFFu);
}

static uint32_t scenario_tones(void) {
    reset_chips();
    ay(0, 0, 145); ay(0, 1, 0); ay(0, 7, 0x3E); ay(0, 8, 15);
    ay(1, 2, 0x60); ay(1, 3, 0); ay(1, 7, 0x3D); ay(1, 9, 10);
    return render(8, 0xFFFFFFFFu);
}

static uint32_t scenario_envelope(void) {
    reset_chips();
    ay(0, 0, 200); ay(0, 1, 0); ay(0, 7, 0x3E); ay(0, 8, 0x10);
    ay(0, 11, 0x00); ay(0, 12, 0x02); ay(0, 13, 0x0E);
    return render(16, 0xFFFFFFFFu);
}

static uint32_t scenario_noise(void) {
    reset_chips();
    ay(1, 6, 0x08); ay(1, 7, 0x1F); ay(1, 10, 12);
    return render(8, 0xFFFFFFFFu);
}

static uint32_t scenario_speech_bias(void) {
    reset_chips();
    ay(0, 0, 145); ay(0, 7, 0x3E); ay(0, 8, 8);
    g_live[0] = 1;
    uint32_t crc = render(6, 0xFFFFFFFFu);
    g_live[0] = 0;
    g_live[1] = 1;
    crc = render(6, crc);
    g_live[1] = 0;
    return render(4, crc);
}

static uint32_t scenario_volume_pcm(void) {
    reset_chips();
    ay(0, 0, 0); ay(0, 1, 0); ay(0, 7, 0x3E);
    uint32_t crc = 0xFFFFFFFFu;
    for (int i = 0; i < 16; i++) {
        ay(0, 8, (i * 5) & 15);
        crc = render(1, crc);
    }
    return crc;
}

static uint32_t scenario_reset_midstream(void) {
    reset_chips();
    ay(0, 0, 100); ay(0, 7, 0x3E); ay(0, 8, 15);
    uint32_t crc = render(3, 0xFFFFFFFFu);
    mb_audio_post(ay_cmd(AY_OP_RESET, 0, 0));
    return render(3, crc);
}

static uint32_t scenario_loud(void) {
    reset_chips();
    for (int c = 0; c < 2; c++) {
        ay(c, 0, 145); ay(c, 2, 97); ay(c, 4, 73); ay(c, 7, 0x38);
        ay(c, 8, 15); ay(c, 9, 15); ay(c, 10, 15);
    }
    g_live[0] = g_live[1] = 1;
    uint32_t crc = render(8, 0xFFFFFFFFu);
    g_live[0] = g_live[1] = 0;
    return render(4, crc);
}

static const struct { const char *name; uint32_t (*run)(void); uint32_t golden; } SCENARIOS[] = {
    { "silence",          scenario_silence,         0x38E3FFEEu },
    { "tones",            scenario_tones,           0x90DD7075u },
    { "envelope",         scenario_envelope,        0x1D977FCEu },
    { "noise",            scenario_noise,           0x980F2D34u },
    { "speech bias",      scenario_speech_bias,     0x02C51E78u },
    { "volume pcm",       scenario_volume_pcm,      0x6D57D4ADu },
    { "reset midstream",  scenario_reset_midstream, 0x5C46DD43u },
    { "loud",             scenario_loud,            0x2CE01873u },
};
#define N_SCENARIOS ((int)(sizeof(SCENARIOS) / sizeof(SCENARIOS[0])))

static void test_dma_ping_pong(void) {
    g_dma_next_channel = 0;
    dma_delivery_start();
    CHECK(dma_a == 0 && dma_b == 1, "dma: two channels claimed");
    need_fill[0] = need_fill[1] = 0;
    dma_hw->ints0 = 1u << dma_a;
    dma_irq();
    CHECK(need_fill[0] == 1 && need_fill[1] == 0, "dma: channel A completion requests buffer 0");
    dma_hw->ints0 = 1u << dma_b;
    dma_irq();
    CHECK(need_fill[1] == 1, "dma: channel B completion requests buffer 1");
}

#ifdef MB_REVOICE
static void test_revoice_path(void) {
    reset_chips();
    revoice_on = true;
    revoice_hold[0] = revoice_hold[1] = 0;
    ay(0, 0, 145); ay(0, 1, 0); ay(0, 7, 0x3E); ay(0, 8, 15);
    uint32_t crc = render(8, 0xFFFFFFFFu);
    CHECK(crc != SCENARIOS[1].golden, "revoice: a tone channel no longer renders the stock square");
    CHECK(revoice_hold[0] > 0 && revoice_hold[1] == 0, "revoice: only the sounding side holds its bias");
    uint16_t lvl = (uint16_t)(dmabuf[1][SAMP_BUF - 1] & 0xFFFF);
    CHECK(lvl > 0 && lvl < PWM_WRAP, "revoice: output sits inside the PWM range");
    ay(0, 8, 0);
    render(2, 0);
    int held = revoice_hold[0];
    CHECK(held > 0, "revoice: bias held after the note ends");
    int fills = 0;
    while (revoice_hold[0] > 0 && fills < 1000) fill_buffer(0), fills++;
    CHECK(revoice_hold[0] == 0 && fills * SAMP_BUF >= held - SAMP_BUF && fills * SAMP_BUF <= held + SAMP_BUF,
          "revoice: bias hold runs out about a second after the note");
    revoice_on = false;
}
#endif

#ifdef MB_REVOICE
static void test_soft_limit(void) {
    const int32_t hi = PWM_WRAP - 1 - LIMIT_KNEE;
    int same = 1, mono = 1, inside = 1, smooth = 1;
    for (int32_t v = LIMIT_KNEE; v <= hi; v++) same &= soft_limit(v, PWM_WRAP / 2) == v;
    for (int32_t v = 0; v <= hi; v++) same &= soft_limit(v, 0) == v;
    int32_t prev = soft_limit(-20000, PWM_WRAP / 2);
    for (int32_t v = -20000; v <= 20000; v++) {
        int32_t y = soft_limit(v, PWM_WRAP / 2);
        mono &= y >= prev;
        inside &= y > 0 && y < PWM_WRAP - 1;
        smooth &= v < -1000 || v > 2000 || y - prev <= 1;
        prev = y;
    }
    for (int32_t bias = 1; bias < LIMIT_KNEE; bias++)
        for (int32_t v = -2000; v < bias; v++) inside &= soft_limit(v, bias) > 0 && soft_limit(v, bias) <= bias;
    CHECK(same, "limiter: levels away from the rails pass unchanged, and all of them on a side resting at 0");
    CHECK(mono, "limiter: never reverses the order of two levels");
    CHECK(inside, "limiter: never reaches a rail");
    CHECK(smooth, "limiter: no jumps through the knees");
}

static void test_pack_never_clamps(void) {
    revoice_on = true;
    uint32_t before = g_pwm_clamped, limited = g_pwm_limited;
    scenario_loud();
    CHECK(g_pwm_clamped == before, "limiter: a pack at full volume with speech never clamps");
    CHECK(g_pwm_limited > limited, "limiter: and that load does reach the knees");
    revoice_on = false;
}

static const uint32_t PACK1_GOLDEN[] = {
    0x6E9300AEu, 0x92DB8736u, 0xD2129119u, 0xFE052C86u, 0x86957D73u, 0x7BF308DBu, 0xB6F31F99u, 0xFEB7F4C8u,
};

static void test_pack1_goldens(void) {
    revoice_on = true;
    revoice_init(&MB_REVOICE_PACKS[0], psg0->voltbl, g_psgClock, (uint32_t)g_sampleRate);
    for (int i = 0; i < N_SCENARIOS; i++) {
        uint32_t crc = SCENARIOS[i].run();
#ifdef MB_AUDIO_GOLDEN_PRINT
        printf("    pack 1 %s 0x%08Xu\n", SCENARIOS[i].name, crc);
#else
        char msg[96];
        snprintf(msg, sizeof msg, "pack 1 golden: %s", SCENARIOS[i].name);
        CHECK(crc == PACK1_GOLDEN[i], msg);
#endif
    }
    revoice_on = false;
}
#endif

#ifdef MB_REVOICE
#include "voice_flash_fake.h"

static void voice_knock(uint8_t voice) {
    ay(0, 14, 'M'); ay(0, 15, 'B'); ay(0, 14, 'V'); ay(0, 15, voice); ay(0, 15, (uint8_t)~voice);
    ay_drain();
}

static void reset_both(void) {
    mb_audio_post(ay_cmd(AY_OP_RESET, 0, 0));
    mb_audio_post(ay_cmd(AY_OP_RESET, 1, 0));
    ay_drain();
}

static uint32_t tone_crc(void) {
    reset_both();
    revoice_hold[0] = revoice_hold[1] = 0;
    render(2, 0);
    reset_both();
    ay(0, 0, 145); ay(0, 1, 0); ay(0, 7, 0x3E); ay(0, 8, 15);
    ay(1, 2, 0x60); ay(1, 3, 0); ay(1, 7, 0x3D); ay(1, 9, 10);
    uint32_t crc = render(8, 0xFFFFFFFFu);
    reset_both();
    return crc;
}

static uint8_t saved_voice(void) {
    return mb_voice_store_load(mb_voice_flash_ops(), mb_voice_flash_sector(), MB_VOICE_LIST_ID);
}

static int voice_of(int k) {
    for (int i = 0; i < MB_VOICE_COUNT; i++) if (MB_VOICE_PACK[i] == k) return i;
    return -1;
}

static void voice_save(uint8_t voice) {
    ay(0, 14, 'M'); ay(0, 15, 'B'); ay(0, 14, 'S'); ay(0, 15, voice); ay(0, 15, (uint8_t)~voice);
    ay_drain();
}

static void test_voice_switch(void) {
    const int stock = voice_of(-1), p1 = voice_of(0);
    audioInit(1020484, 50000);
    int names_ok = 1;
    for (int i = 0; i < MB_VOICE_COUNT; i++) names_ok &= !strcmp(mb_voice_name((uint8_t)i), MB_VOICE_NAMES[i]);
    CHECK(saved_voice() == MB_VOICE_STORE_NONE, "voices: nothing saved on a blank sector");
    CHECK(mb_voice_count() == MB_VOICE_COUNT && names_ok, "voices: the build's voices, in its order and names");
    CHECK(stock < 0 || !strcmp(mb_voice_name((uint8_t)stock), "MOCKINGBOARD C"), "voices: the stock voice is MOCKINGBOARD C");
    CHECK(mb_voice_active() == 0 && revoice_on == (MB_VOICE_PACK[0] >= 0), "voices: boot on the first voice listed");
    CHECK(mb_voice_saved() == 0, "voices: with nothing saved, the saved voice is the one the card boots with");
    if (mb_voice_active() == p1) voice_knock((uint8_t)stock);
    int programs = g_fake_programs, erases = g_fake_erases;
    voice_knock((uint8_t)p1);
    CHECK(mb_voice_active() == p1 && revoice_on, "voices: the sequence switches to pack 1");
    CHECK(g_fake_programs == programs && g_fake_erases == erases && saved_voice() == MB_VOICE_STORE_NONE &&
          mb_voice_saved() == 0, "voices: a switch writes no flash and leaves the saved voice");
    uint32_t pack1 = tone_crc();
    CHECK(pack1 != SCENARIOS[1].golden, "voices: pack 1 re-voices the tones");
#if MB_REVOICE_PACK_COUNT > 1
    const int p2 = voice_of(1);
    voice_knock((uint8_t)p2);
    CHECK(mb_voice_active() == p2 && revoice_on, "voices: the sequence switches to pack 2");
    uint32_t pack2 = tone_crc();
    CHECK(pack2 != pack1 && pack2 != SCENARIOS[1].golden, "voices: pack 2 sounds different from pack 1");
    voice_knock((uint8_t)p1);
    CHECK(tone_crc() == pack1, "voices: switching back reloads pack 1 exactly");
#endif
    audioInit(1020484, 50000);
    CHECK(mb_voice_active() == 0, "voices: a switch is gone at power-on");
    const uint8_t keep = (uint8_t)(p1 != 0 ? p1 : stock);
    voice_knock(keep);
    programs = g_fake_programs;
    voice_save(keep);
    CHECK(mb_voice_active() == keep && saved_voice() == keep && mb_voice_saved() == keep && g_fake_programs == programs + 1,
          "voices: a save writes the playing voice once");
    programs = g_fake_programs;
    voice_save(keep);
    CHECK(g_fake_programs == programs, "voices: saving the saved voice again writes nothing");
    voice_knock(MB_VOICE_COUNT);
    voice_save(MB_VOICE_COUNT);
    CHECK(mb_voice_active() == keep && mb_voice_saved() == keep && g_fake_programs == programs,
          "voices: a voice past the count is ignored, switched or saved");
    voice_knock(keep);
    CHECK(g_fake_programs == programs, "voices: no flash write without a change");
    audioInit(1020484, 50000);
    CHECK(mb_voice_active() == keep && mb_voice_saved() == keep, "voices: boot restores the saved voice");
    voice_save((uint8_t)p1);
    const uint8_t other = (uint8_t)(p1 == 0 ? 1 : 0);
    ay(0, 14, 'M'); ay(0, 15, 'B'); ay(0, 7, 0x3E); ay(0, 14, 'V'); ay(0, 15, other); ay(0, 15, (uint8_t)~other);
    ay_drain();
    CHECK(mb_voice_active() == p1, "voices: an interleaved write discards the sequence");
    ay(0, 14, 'M'); ay(0, 15, 'B'); ay(0, 7, 0x3E); ay(0, 14, 'S'); ay(0, 15, other); ay(0, 15, (uint8_t)~other);
    ay_drain();
    CHECK(mb_voice_active() == p1 && mb_voice_saved() == p1, "voices: an interleaved write discards a save");
    ay(1, 14, 'M'); ay(1, 15, 'B'); ay(1, 14, 'V'); ay(1, 15, other); ay(1, 15, (uint8_t)~other);
    ay_drain();
    CHECK(mb_voice_active() == p1, "voices: the sequence on chip 1 does nothing");
    programs = g_fake_programs;
    voice_save((uint8_t)stock);
    CHECK(mb_voice_active() == stock && !revoice_on && mb_voice_saved() == stock && saved_voice() == stock &&
          g_fake_programs == programs + 1, "voices: saving another voice switches to it and saves it");
    CHECK(tone_crc() == SCENARIOS[1].golden, "voices: the stock voice renders the stock golden");
    audioInit(1020484, 50000);
    CHECK(mb_voice_active() == stock && !revoice_on, "voices: boot restores the stock voice");
    const uint8_t later = (uint8_t)(stock != 0 ? stock : p1);
    mb_voice_store_save(mb_voice_flash_ops(), mb_voice_flash_sector(), later, MB_VOICE_LIST_ID ^ 1u);
    audioInit(1020484, 50000);
    CHECK(later != 0 && mb_voice_active() == 0 && revoice_on == (MB_VOICE_PACK[0] >= 0) && mb_voice_saved() == 0,
          "voices: a voice saved under another voice list boots the first voice listed");
    voice_save(later);
    audioInit(1020484, 50000);
    CHECK(mb_voice_active() == later, "voices: the next save saves under this list again");
    CHECK(g_fake_violations == 0, "voices: flash rules kept");
}

#define LOG_MAX 16384
static uint32_t g_log[LOG_MAX];
static uint8_t  g_log_paused[LOG_MAX];
static int      g_log_n, g_play_ch, g_play_garbage, g_irq_off;
static uint32_t g_play_left, g_irq_pending;

/* INTS0 is write-1-to-clear on the chip, so raise one channel's bit per handler call, then clear it. */
static void raise_irqs(void) {
    for (int ch = 0; ch < 16; ch++)
        if (g_irq_pending & (1u << ch)) {
            dma_hw->ints0 = 1u << ch;
            dma_irq();
            dma_hw->ints0 = 0;
        }
    g_irq_pending = 0;
}

static void play(int n) {
    for (int k = 0; k < n; k++) {
        int ch = g_play_ch ? dma_b : dma_a;
        int paused = !(dma_hw->ch[ch].al1_ctrl & DMA_CH0_CTRL_TRIG_EN_BITS);
        if (!paused) {
            const uint32_t *p = (const uint32_t *)g_dma_read[ch];
            if (p >= &dmabuf[0][0] && p < &dmabuf[0][0] + 2 * SAMP_BUF) pwm_hw->slice[audioSlice].cc = *p;
            else g_play_garbage++;
            g_dma_read[ch] = p + 1;
        }
        if (g_log_n < LOG_MAX) {
            g_log_paused[g_log_n] = (uint8_t)paused;
            g_log[g_log_n++] = pwm_hw->slice[audioSlice].cc;
        }
        if (paused) continue;
        if (--g_play_left == 0) {
            g_irq_pending |= 1u << ch;
            if (!g_irq_off) raise_irqs();
            g_play_ch ^= 1;
            g_play_left = SAMP_BUF;
        }
    }
}

static void play_one(void) { play(1); }

/* Program 1 ms, sector erase 45 ms (typical), both with core1's interrupts off. */
static void flash_busy(int erase) {
    g_irq_off = 1;
    play(erase ? 2250 : 50);
    g_irq_off = 0;
    raise_irqs();
}

static void player_reset(void) {
    for (int i = 0; i < 2; i++) {
        int ch = i ? dma_b : dma_a;
        g_dma_read[ch] = dmabuf[i];
        dma_hw->ch[ch].al1_ctrl |= DMA_CH0_CTRL_TRIG_EN_BITS;
        fill_buffer(i);
    }
    dma_hw->ints0 = 0;
    g_irq_pending = 0;
    need_fill[0] = need_fill[1] = 0;
    g_play_ch = 0;
    g_play_left = SAMP_BUF;
    g_irq_off = 0;
    g_log_n = 0;
    g_tight_loop_hook = play_one;
    g_fake_flash_busy = flash_busy;
}

static void run_card(int samples) {
    for (int i = 0; i < samples; i++) {
        play(1);
        if (need_fill[0]) { need_fill[0] = 0; fill_buffer(0); }
        if (need_fill[1]) { need_fill[1] = 0; fill_buffer(1); }
    }
}

static int side(uint32_t w, int s) { return (int)((w >> (16 * s)) & 0xFFFF); }

static int max_step(int from, int to) {
    int m = 0;
    for (int i = from + 1; i < to; i++)
        for (int s = 0; s < 2; s++) {
            int d = abs(side(g_log[i], s) - side(g_log[i - 1], s));
            if (d > m) m = d;
        }
    return m;
}

static int peak_dev(int from, int to, uint32_t rest) {
    int m = 0;
    for (int i = from; i < to; i++)
        for (int s = 0; s < 2; s++) {
            int d = abs(side(g_log[i], s) - side(rest, s));
            if (d > m) m = d;
        }
    return m;
}

static void chord(int vol) {
    for (int c = 0; c < 2; c++) {
        ay(c, 0, 145); ay(c, 1, 0); ay(c, 2, 97); ay(c, 3, 0); ay(c, 4, 73); ay(c, 5, 0); ay(c, 7, 0x38);
        ay(c, 8, vol); ay(c, 9, vol); ay(c, 10, vol);
    }
    ay_drain();
}

static void check_switch(uint8_t to, const char *name, bool save) {
    char msg[128];
    run_card(8 * SAMP_BUF);
    g_log_n = 0;
    run_card(16 * SAMP_BUF);
    int steady = 16 * SAMP_BUF;
    int old_step = max_step(0, steady);
    for (uint32_t i = 0; i < MB_VOICE_STORE_SECTOR; i++) g_fake_flash[mb_voice_flash_sector() + i] = 0;
    int erases = g_fake_erases, programs = g_fake_programs, garbage = g_play_garbage;
    uint8_t saved = mb_voice_saved();
    if (save) voice_save(to);
    else voice_knock(to);
    int sw_end = g_log_n;
    run_card(8 * SAMP_BUF);
    int new_from = g_log_n;
    run_card(16 * SAMP_BUF);
    int new_step = max_step(new_from, g_log_n);

    int p0 = steady, p1;
    while (p0 < sw_end && !g_log_paused[p0]) p0++;
    for (p1 = p0; p1 < sw_end && g_log_paused[p1]; p1++) {}
    uint32_t rest = g_log[p1];
    int fade_from = p0 - SAMP_BUF;

    if (save) {
        snprintf(msg, sizeof msg, "switch %s: voice active and saved", name);
        CHECK(mb_voice_active() == to && saved_voice() == to && mb_voice_saved() == to, msg);
        snprintf(msg, sizeof msg, "switch %s: the save erased the sector while the output held", name);
        CHECK(g_fake_erases == erases + 1 && p1 - p0 >= 2250 + 50, msg);
    } else {
        snprintf(msg, sizeof msg, "switch %s: voice active, nothing written, the saved voice kept", name);
        CHECK(mb_voice_active() == to && g_fake_erases == erases && g_fake_programs == programs &&
              mb_voice_saved() == saved, msg);
    }
    snprintf(msg, sizeof msg, "switch %s: no word read outside the buffers", name);
    CHECK(g_play_garbage == garbage, msg);
    int held = 1;
    for (int i = p0; i < p1; i++) held &= g_log[i] == g_log[p0];
    snprintf(msg, sizeof msg, "switch %s: the output holds one level through the reload", name);
    CHECK(held && fade_from >= steady, msg);
    int rested = 1;
    for (int i = p1; i < p1 + SAMP_BUF; i++) rested &= g_log[i] == rest;
    snprintf(msg, sizeof msg, "switch %s: a buffer at the resting level follows", name);
    CHECK(rested, msg);
    int peak = peak_dev(0, steady, rest), env = 1;
    for (int i = 0; i < SAMP_BUF; i++)
        env &= peak_dev(fade_from + i, fade_from + i + 1, rest) <= peak * (SAMP_BUF - i) / SAMP_BUF + 2;
    snprintf(msg, sizeof msg, "switch %s: the old voice fades out to rest (peak %d)", name, peak);
    CHECK(peak > 100 && env, msg);
    int in = p1 + SAMP_BUF;
    int new_peak = peak_dev(new_from, g_log_n, rest), env_in = 1;
    for (int i = 0; i < SAMP_BUF; i++)
        env_in &= peak_dev(in + i, in + i + 1, rest) <= new_peak * (i + 1) / SAMP_BUF + 2 * (i + 1);
    snprintf(msg, sizeof msg, "switch %s: the new voice fades in from rest", name);
    CHECK(env_in, msg);
    int limit = (old_step > new_step ? old_step : new_step) + 4;
    int sw_step = max_step(fade_from - 1, in + SAMP_BUF + 1);
    snprintf(msg, sizeof msg, "switch %s: no step larger than the music's own (%d <= %d)", name, sw_step, limit);
    CHECK(sw_step <= limit, msg);
}

static void test_switch_mute(void) {
    const uint8_t stock = (uint8_t)voice_of(-1), p1 = (uint8_t)voice_of(0);
    reset_both();
    voice_knock(stock);
    revoice_hold[0] = revoice_hold[1] = 0;
    player_reset();
    chord(15);
    check_switch(p1, "stock to pack", false);
    check_switch(stock, "pack to stock", false);
    voice_save(p1);
    voice_knock(stock);
    check_switch(stock, "save the playing voice", true);
    check_switch(p1, "save another voice", true);
    voice_knock(stock);
    uint32_t clamped = g_pwm_clamped;
    run_card(8 * SAMP_BUF);
    CHECK(g_pwm_clamped == clamped, "switch: a full chord in the stock voice after a pack never clamps");
    reset_both();
    run_card(4 * SAMP_BUF);
    CHECK(pwm_hw->slice[audioSlice].cc == 0, "switch: the stock voice drops the pack's mid-rail bias");
    g_fake_flash_busy = NULL;
}
#endif


#define NOMINAL 5225
static uint32_t g_now;
static uint32_t clock_now(void) { return g_now; }
static void timed_fill(void) { g_now += NOMINAL; fill_buffer(0); }
static uint32_t at_sample(int i) { return g_now + NOMINAL - 64 - NOMINAL + (uint32_t)(NOMINAL * i / SAMP_BUF); }
static void stamped(int ch, int reg, int val, uint32_t at) {
    mb_audio_post(ay_cmd_at(AY_OP_REG, ch, (uint8_t)reg, at));
    mb_audio_post(ay_cmd_at(AY_OP_DATA, ch, (uint8_t)val, at));
}
static int steps(int *at, int max) {
    int n = 0;
    for (int i = 1; i < SAMP_BUF && n < max; i++)
        if ((dmabuf[0][i] & 0xFFFF) != (dmabuf[0][i - 1] & 0xFFFF)) at[n++] = i;
    return n;
}
static void timed_silence(int pack) {
    reset_chips();
#ifdef MB_REVOICE
    revoice_on = pack;
    revoice_hold[0] = revoice_hold[1] = 0;
#else
    (void)pack;
#endif
    ay(0, 7, 0x3F); ay(0, 8, 0);
    ay_drain();
    g_now = 7000;
    audio_set_clock(clock_now);
    for (int i = 0; i < 8; i++) timed_fill();
}

static void test_timed(int pack) {
    const char *path = pack ? "pack" : "stock";
    char msg[96];
    timed_silence(pack);
    stamped(0, 8, 15, at_sample(100));
    timed_fill();
    int at[4], n = steps(at, 4);
    snprintf(msg, sizeof msg, "timed (%s): a volume-only (digi) write lands at its own sample", path);
    CHECK(n == 1 && at[0] >= 99 && at[0] <= 101, msg);

    timed_silence(pack);
    stamped(0, 8, 9, at_sample(10));
    stamped(0, 8, 15, at_sample(20));
    timed_fill();
    n = steps(at, 4);
    snprintf(msg, sizeof msg, "timed (%s): two writes 10 samples apart both land on time", path);
    CHECK(n == 2 && at[0] >= 9 && at[0] <= 11 && at[1] >= 19 && at[1] <= 21, msg);

    timed_silence(pack);
    g_now += 4 * NOMINAL;
    stamped(0, 8, 15, at_sample(200));
    timed_fill();
    n = steps(at, 4);
    snprintf(msg, sizeof msg, "timed (%s): after the clock jumps, writes land at the buffer start", path);
    CHECK(n == 0 && (dmabuf[0][0] & 0xFFFF) != 0, msg);
    audio_set_clock(0);
#ifdef MB_REVOICE
    revoice_on = false;
#endif
}

#ifdef MB_REVOICE
static int first_sound(void) {
    for (int i = 0; i < SAMP_BUF; i++) if ((dmabuf[0][i] & 0xFFFF) != 0) return i;
    return -1;
}

static void test_timed_note(void) {
    timed_silence(1);
    stamped(0, 0, 145, at_sample(160));
    stamped(0, 1, 0, at_sample(160));
    stamped(0, 7, 0x3E, at_sample(160));
    stamped(0, 8, 15, at_sample(160));
    timed_fill();
    int e = first_sound();
    printf("    timed: a pack note stamped at sample 160 starts at sample %d\n", e);
    CHECK(e >= 0 && e <= 2 && revoice_hold[0] > 0, "timed: a revoiced note is music: it starts at its buffer's start");
    audio_set_clock(0);
    revoice_on = false;
}
#endif

int main(void) {
#ifdef MB_REVOICE
    fake_flash_reset();
#endif
    audioInit(1020484, 50000);
    test_dma_ping_pong();
#ifdef MB_REVOICE
    test_revoice_path();
#endif
#ifdef MB_REVOICE
    player_reset();
    test_voice_switch();
    test_switch_mute();
#endif
    for (int i = 0; i < N_SCENARIOS; i++) {
        uint32_t crc = SCENARIOS[i].run();
#ifdef MB_AUDIO_GOLDEN_PRINT
        printf("    { \"%s\", 0x%08Xu },\n", SCENARIOS[i].name, crc);
#else
        char msg[96];
        snprintf(msg, sizeof msg, "golden: %s matches the main-branch mixer", SCENARIOS[i].name);
        CHECK(crc == SCENARIOS[i].golden, msg);
#endif
    }
    CHECK(g_pwm_clamped > 0, "golden: the loud scenario drives the stock mix to the rails");
#ifdef MB_REVOICE
    test_soft_limit();
    test_pack_never_clamps();
    test_pack1_goldens();
    test_timed(1);
    test_timed_note();
#endif
    test_timed(0);
    printf("%s: %d/%d checks passed\n", g_fail ? "FAIL" : "PASS", g_pass, g_pass + g_fail);
    return g_fail ? 1 : 0;
}
