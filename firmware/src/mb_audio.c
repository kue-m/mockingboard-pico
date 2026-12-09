/*
 * Core from Troy Schrapel's pico-56 (MIT, Copyright (c) 2023 Troy Schrapel,
 * https://github.com/visrealm/pico-56). Repinned + core-loop added here.
 */
#include "mb_audio.h"
#include "mb_pins.h"
#include "mb_speech.h"
#include "emu2149.h"
#ifdef MB_REVOICE
#include "mb_revoice.h"
#include "mb_revoice_pack_gen.h"
#include "mb_voice.h"
#include "mb_voice_flash.h"
static void voice_note_ay_data(int ch, uint8_t v);
#endif

#include "pico/stdlib.h"
#include "hardware/pwm.h"
#include "hardware/dma.h"
#include "hardware/clocks.h"
#include "hardware/irq.h"
#include "hardware/sync.h"
#include <stdlib.h>

#define PWM_WRAP 1024

// Lock-free SPSC queue from core0 to core1, sized for two buffers of the 6502's fastest posting (about 2600 entries).
#define AYQ_SIZE 4096  // power of two
static volatile uint32_t ayq[AYQ_SIZE];
static volatile uint32_t ayq_head = 0;
static volatile uint32_t ayq_tail = 0;
static volatile uint32_t ayq_dropped = 0;

void mb_audio_post(uint32_t cmd) {
    uint32_t h = ayq_head;
    uint32_t n = (h + 1) & (AYQ_SIZE - 1);
    if (n == ayq_tail) {                 // full: drop
        ayq_dropped++;
        return;
    }
    ayq[h] = cmd;
    __dmb();                             // publish payload before advancing head
    ayq_head = n;
}

uint32_t mb_audio_dropped(void) {
    return ayq_dropped;
}

static int ayq_peek(uint32_t *cmd) {
    if (ayq_tail == ayq_head) return 0;
    __dmb();                             // acquire before reading the payload head guards
    *cmd = ayq[ayq_tail];
    return 1;
}

static void ayq_pop(void) {
    ayq_tail = (ayq_tail + 1) & (AYQ_SIZE - 1);
}

static void ay_apply(uint32_t cmd) {
    int     op = (cmd >> 16) & 3;
    int     ch = (cmd >> 8) & 1;
    uint8_t v  = cmd & 0xFF;
    switch (op) {
        case AY_OP_REG:   ch ? audioWritePsg1Reg(v) : audioWritePsg0Reg(v); break;
        case AY_OP_DATA:
#ifdef MB_REVOICE
            voice_note_ay_data(ch, v);
#endif
            ch ? audioWritePsg1(v) : audioWritePsg0(v);
            break;
        case AY_OP_RESET: ch ? audioResetPsg1()     : audioResetPsg0();     break;
    }
}

static PSG*    psg0 = NULL;
static PSG*    psg1 = NULL;
static uint    audioSlice = 0;
static uint8_t psg0Reg = 0;
static uint8_t psg1Reg = 0;

#ifdef MB_REVOICE
static int revoice_hold[2];
static bool revoice_on;
static uint32_t g_psgClock;
#endif

static int     g_sampleUs = 20;
static int     g_sampleRate = 50000;

#ifdef MB_REVOICE
static void voice_load(uint8_t voice) {
    int pack = MB_VOICE_PACK[voice];
    revoice_on = pack >= 0;
    if (!revoice_on) revoice_hold[0] = revoice_hold[1] = 0;
    revoice_init(&MB_REVOICE_PACKS[revoice_on ? pack : 0], psg0->voltbl, g_psgClock, (uint32_t)g_sampleRate);
}

static void voice_switch(uint8_t voice, bool save);

static int g_switch_to = -1;
static bool g_save;

static void voice_note_ay_data(int ch, uint8_t v) {
    if (ch) return;
    int r = mb_voice_note(psg0Reg, v);
    if (r < 0) return;
    g_switch_to = r & 0xFF;
    g_save = (r & MB_VOICE_SAVE) != 0;
}

static void switch_pending(void) {
    if (g_switch_to < 0) return;
    uint8_t voice = (uint8_t)g_switch_to;
    bool save = g_save && voice != mb_voice_saved();
    g_switch_to = -1;
    if (voice != mb_voice_active() || save) voice_switch(voice, save);
}
#endif

#define SAMP_BUF      256          // 5.12 ms per buffer at 50 kHz
#define WINDOW_MARGIN 64           // PHI2 cycles of slack for a write to reach the queue after its bus cycle
static uint32_t (*g_clock)(void);
static bool     g_timed;
static uint32_t g_win;
static uint32_t g_win_len;
static uint32_t g_len_q8;
static uint32_t g_nominal_q8;
static uint32_t g_last_now;

void audio_set_clock(uint32_t (*now)(void)) {
    g_clock = now;
    g_timed = false;
    if (now) g_last_now = now() - WINDOW_MARGIN;
}

static void window_open(void) {
    if (!g_clock) return;
    uint32_t now = g_clock() - WINDOW_MARGIN;
    uint32_t elapsed = now - g_last_now, nominal = g_nominal_q8 >> 8;
    g_last_now = now;
    if (elapsed < nominal / 2 || elapsed > 2 * nominal) {
        g_timed = false;
        return;
    }
    if (!g_timed) {
        g_timed = true;
        g_win = now - nominal;
        g_len_q8 = g_nominal_q8;
    } else {
        g_len_q8 += (int32_t)((elapsed << 8) - g_len_q8) / 16;
    }
    int32_t len = (int32_t)(g_len_q8 >> 8);
    len += (int32_t)(now - (g_win + (uint32_t)len)) / 8;
    if (len < (int32_t)nominal / 2) len = (int32_t)nominal / 2;
    if (len > 2 * (int32_t)nominal) len = 2 * (int32_t)nominal;
    g_win_len = (uint32_t)len;
}

static void window_close(void) {
    if (g_timed) g_win += g_win_len;
}

static inline bool write_due(uint32_t cmd, uint32_t t) {
    int32_t at = (int32_t)(((cmd >> AY_STAMP_SHIFT) - g_win) & AY_STAMP_MASK);
    if (at & 0x2000) at -= 0x4000;
    return at < (int32_t)(t - g_win);
}

#define DIGI_MAX 512
typedef struct { uint16_t at; uint8_t ch, reg, val; } digi_write;
static digi_write digi[DIGI_MAX];
static int        digi_n, digi_next;
static uint16_t   digi_regs[2];

static bool is_digi(int ch, uint8_t r, uint8_t v) {
    if (r < 8 || r > 10 || (v & 0x10)) return false;
    uint32_t off = 9u << (r - 8);
    return ((ch ? psg1 : psg0)->reg[7] & off) == off;
}

static int digi_sample(uint32_t cmd) {
    int32_t at = (int32_t)(((cmd >> AY_STAMP_SHIFT) - g_win) & AY_STAMP_MASK);
    if (at & 0x2000) at -= 0x4000;
    if (at <= 0) return 0;
    int i = (int)(((uint64_t)(uint32_t)at * SAMP_BUF) / g_win_len);
    if ((uint32_t)at >= (uint32_t)(((uint64_t)g_win_len * (uint32_t)(i + 1)) / SAMP_BUF)) i++;
    return i < SAMP_BUF ? i : SAMP_BUF - 1;
}

static void window_writes(void) {
    uint32_t cmd, end = g_win + g_win_len;
    int last = 0;
    digi_n = digi_next = 0;
    digi_regs[0] = digi_regs[1] = 0;
    while (ayq_peek(&cmd) && (!g_timed || write_due(cmd, end))) {
        int ch = (cmd >> 8) & 1;
        uint8_t r = ch ? psg1Reg : psg0Reg, v = cmd & 0xFF;
        bool timed = g_timed && ((cmd >> 16) & 3) == AY_OP_DATA && r < 16 &&
                     (((digi_regs[ch] >> r) & 1) || is_digi(ch, r, v));
        if (timed && digi_n == DIGI_MAX) break;
        ayq_pop();
        if (!timed) {
            ay_apply(cmd);
            continue;
        }
        if (r != 7) digi_regs[ch] |= (uint16_t)(1u << r | 1u << 7);
        int at = digi_sample(cmd);
        if (at < last) at = last;
        last = at;
        digi[digi_n++] = (digi_write){ (uint16_t)at, (uint8_t)ch, r, v };
    }
}

static inline bool digi_due(int i) {
    return digi_next < digi_n && digi[digi_next].at <= i;
}

static void digi_apply(int i) {
    while (digi_due(i)) {
        const digi_write *d = &digi[digi_next++];
        PSG_writeReg(d->ch ? psg1 : psg0, d->reg, d->val);
    }
}

#ifdef MB_HOST_SIM
static inline void ay_drain(void) {
    uint32_t cmd;
    while (ayq_peek(&cmd)) {
        ayq_pop();
        ay_apply(cmd);
    }
#ifdef MB_REVOICE
    switch_pending();
#endif
}
#endif

static PSG* createPSG(int psgClock, int sampleRate) {
    PSG* psg = PSG_new(psgClock, sampleRate);
    PSG_setVolumeMode(psg, EMU2149_VOL_AY_3_8910);
    PSG_reset(psg);
    return psg;
}

void audioInit(int psgClock, int sampleRate) {
    psg0 = createPSG(psgClock, sampleRate);
    psg1 = createPSG(psgClock, sampleRate);
    g_sampleUs = 1000000 / sampleRate;
    g_sampleRate = sampleRate;
    g_nominal_q8 = (uint32_t)(((uint64_t)psgClock * SAMP_BUF << 8) / (uint32_t)sampleRate);

    gpio_set_function(PIN_AUDIO_L, GPIO_FUNC_PWM);
    gpio_set_function(PIN_AUDIO_R, GPIO_FUNC_PWM);   // same slice, channel B
    audioSlice = pwm_gpio_to_slice_num(PIN_AUDIO_L);

    pwm_set_clkdiv_int_frac(audioSlice, 1, 0);       // carrier = clk_sys / PWM_WRAP (ultrasonic)
    pwm_set_wrap(audioSlice, PWM_WRAP);
    pwm_set_both_levels(audioSlice, 0, 0);
    pwm_set_enabled(audioSlice, true);

    speech_init(psgClock, sampleRate);
#ifdef MB_REVOICE
    g_psgClock = (uint32_t)psgClock;
    mb_voice_init(MB_VOICE_COUNT, mb_voice_store_load(mb_voice_flash_ops(), mb_voice_flash_sector(), MB_VOICE_LIST_ID),
                  MB_VOICE_NAMES);
    voice_load(mb_voice_active());
#endif

#ifdef MB_TONE_TEST
    // equal tone both channels: any L/R difference is analog HW, not firmware
    {
        const uint16_t TP = 145;                     // ~440 Hz at the 1,020,484 Hz PSG clock
        audioWritePsg0Reg(0); audioWritePsg0(TP & 0xFF);
        audioWritePsg0Reg(1); audioWritePsg0((TP >> 8) & 0x0F);
        audioWritePsg0Reg(7); audioWritePsg0(0xFE);  // mixer: tone A on (active low)
        audioWritePsg0Reg(8); audioWritePsg0(0x0F);
        audioWritePsg1Reg(0); audioWritePsg1(TP & 0xFF);
        audioWritePsg1Reg(1); audioWritePsg1((TP >> 8) & 0x0F);
        audioWritePsg1Reg(7); audioWritePsg1(0xFE);
        audioWritePsg1Reg(8); audioWritePsg1(0x0F);
    }
#endif
}

#ifdef MB_HOST_SIM
static uint32_t g_pwm_clamped;
#endif

static inline uint16_t clamp_pwm(int32_t v) {
#ifdef MB_HOST_SIM
    if (v < 0 || v > PWM_WRAP - 1) g_pwm_clamped++;
#endif
    if (v < 0) return 0;
    if (v > PWM_WRAP - 1) return PWM_WRAP - 1;
    return (uint16_t)v;
}

#ifdef MB_REVOICE
#define LIMIT_KNEE 64

#ifdef MB_HOST_SIM
static uint32_t g_pwm_limited;
#endif

static inline int32_t soft_limit(int32_t v, int32_t bias) {
    const int32_t hi = PWM_WRAP - 1 - LIMIT_KNEE;
    const int32_t lo = bias < LIMIT_KNEE ? bias : LIMIT_KNEE;
    if (v <= hi && (v >= lo || lo == 0)) return v;
#ifdef MB_HOST_SIM
    g_pwm_limited++;
#endif
    if (v > hi) {
        int32_t u = v - hi;
        return hi + LIMIT_KNEE * u / (u + LIMIT_KNEE);
    }
    int32_t u = lo - v;
    return lo - lo * u / (u + lo);
}
#endif


#ifdef MB_REVOICE
#define FADE_UNITY 32768
static int32_t fade_gain = FADE_UNITY, fade_step = 0;
#endif

static inline uint32_t mix_word(int32_t leftAudio, int32_t rightAudio) {
    int32_t sp0 = speech_sample(0);
    int32_t sp1 = speech_sample(1);
#ifdef SPEECH_SWAP_CH
    int32_t spL = sp1, spR = sp0;
    int     lvL = speech_live(1), lvR = speech_live(0);
#else
    int32_t spL = sp0, spR = sp1;            // hard-pan: chip0 -> L, chip1 -> R
    int     lvL = speech_live(0), lvR = speech_live(1);
#endif
    // live channel needs a slew-limited mid-rail bias (~5 ms): a hard step pops (DC transient)
    static int32_t bias_l = 0, bias_r = 0;
    const int32_t BIAS_TGT = PWM_WRAP / 2, BIAS_SLEW = 2;
#ifdef MB_REVOICE
    int32_t tL = (lvL || revoice_hold[0]) ? BIAS_TGT : 0, tR = (lvR || revoice_hold[1]) ? BIAS_TGT : 0;
#else
    int32_t tL = lvL ? BIAS_TGT : 0, tR = lvR ? BIAS_TGT : 0;
#endif
    int32_t dL = tL - bias_l, dR = tR - bias_r;
    bias_l += (dL > BIAS_SLEW) ? BIAS_SLEW : (dL < -BIAS_SLEW) ? -BIAS_SLEW : dL;
    bias_r += (dR > BIAS_SLEW) ? BIAS_SLEW : (dR < -BIAS_SLEW) ? -BIAS_SLEW : dR;
    int32_t Lv = leftAudio  + spL + bias_l;
    int32_t Rv = rightAudio + spR + bias_r;
#ifdef MB_REVOICE
    if (fade_step || fade_gain != FADE_UNITY) {
        fade_gain += fade_step;
        if (fade_gain <= 0 || fade_gain >= FADE_UNITY) {
            fade_gain = fade_gain <= 0 ? 0 : FADE_UNITY;
            fade_step = 0;
        }
        Lv = bias_l + ((Lv - bias_l) * fade_gain >> 15);
        Rv = bias_r + ((Rv - bias_r) * fade_gain >> 15);
    }
#endif
#ifdef MB_REVOICE
    if (revoice_on) {
        Lv = soft_limit(Lv, bias_l);
        Rv = soft_limit(Rv, bias_r);
    }
#endif
    uint16_t L = clamp_pwm(Lv);
    uint16_t R = clamp_pwm(Rv);
    return (uint32_t)L | ((uint32_t)R << 16);
}

static uint32_t __not_in_flash_func(next_sample_word)(void) {
    PSG_calc(psg0);
    PSG_calc(psg1);
    int32_t leftAudio  = ((int32_t)psg0->ch_out[0] + (int32_t)psg0->ch_out[1]
                         + (int32_t)psg0->ch_out[2]) * PWM_WRAP >> 14;
    int32_t rightAudio = ((int32_t)psg1->ch_out[0] + (int32_t)psg1->ch_out[1]
                         + (int32_t)psg1->ch_out[2]) * PWM_WRAP >> 14;
    return mix_word(leftAudio, rightAudio);
}

// DMA-paced: output holds 50 kHz through generation spikes (core1 fills two buffers ahead)
static uint32_t dmabuf[2][SAMP_BUF];
static volatile int need_fill[2] = { 0, 0 };
static int dma_a, dma_b;

static void fill_stock(int b) {
    for (int i = 0; i < SAMP_BUF; i++) {
        digi_apply(i);
        dmabuf[b][i] = next_sample_word();
    }
}

#ifdef MB_REVOICE
static void revoice_note_side(int side, int sounding, int n) {
    if (sounding) revoice_hold[side] = g_sampleRate / REVOICE_BLOCK * REVOICE_BLOCK;
    else revoice_hold[side] = revoice_hold[side] > n ? revoice_hold[side] - n : 0;
}

static void fill_buffer(int b) {
    window_open();
    window_writes();
    if (!revoice_on) {
        fill_stock(b);
        window_close();
        return;
    }
    int32_t l[REVOICE_BLOCK], r[REVOICE_BLOCK];
    for (int i = 0; i < SAMP_BUF;) {
        digi_apply(i);
        int n = 1;
        while (n < REVOICE_BLOCK && i + n < SAMP_BUF && !digi_due(i + n)) n++;
        revoice_note_side(0, revoice_block(psg0, 0, l, n), n);
        revoice_note_side(1, revoice_block(psg1, 1, r, n), n);
        for (int j = 0; j < n; j++)
            dmabuf[b][i + j] = mix_word(l[j] * PWM_WRAP >> 14, r[j] * PWM_WRAP >> 14);
        i += n;
    }
    window_close();
}
#else
static void fill_buffer(int b) {
    window_open();
    window_writes();
    fill_stock(b);
    window_close();
}
#endif


static void __not_in_flash_func(dma_irq)(void) {
    if (dma_hw->ints0 & (1u << dma_a)) {
        dma_hw->ints0 = 1u << dma_a;
        dma_channel_set_read_addr(dma_a, dmabuf[0], false);
        need_fill[0] = 1;
    }
    if (dma_hw->ints0 & (1u << dma_b)) {
        dma_hw->ints0 = 1u << dma_b;
        dma_channel_set_read_addr(dma_b, dmabuf[1], false);
        need_fill[1] = 1;
    }
}

static void dma_delivery_start(void) {
    fill_buffer(0);
    fill_buffer(1);

    dma_a = dma_claim_unused_channel(true);
    dma_b = dma_claim_unused_channel(true);
    int timer = dma_claim_unused_timer(true);
    // DREQ div from clk_sys keeps the sample rate exact at any system clock
    uint32_t dreq_div = clock_get_hz(clk_sys) / (uint32_t)g_sampleRate;
    dma_timer_set_fraction(timer, 1, (uint16_t)dreq_div);
    uint dreq = dma_get_timer_dreq(timer);
    volatile void *cc = &pwm_hw->slice[audioSlice].cc; // 32-bit: chan A | (chan B << 16)

    for (int i = 0; i < 2; i++) {
        int ch = i ? dma_b : dma_a, other = i ? dma_a : dma_b;
        dma_channel_config c = dma_channel_get_default_config(ch);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
        channel_config_set_read_increment(&c, true);
        channel_config_set_write_increment(&c, false);
        channel_config_set_dreq(&c, dreq);
        channel_config_set_chain_to(&c, other);        // ping-pong: each kicks the other
        dma_channel_configure(ch, &c, (void *)cc, dmabuf[i], SAMP_BUF, false);
    }
    dma_channel_set_irq0_enabled(dma_a, true);
    dma_channel_set_irq0_enabled(dma_b, true);
    irq_set_exclusive_handler(DMA_IRQ_0, dma_irq);
    irq_set_enabled(DMA_IRQ_0, true);

    dma_channel_start(dma_a);
}

#ifdef MB_REVOICE
static int wait_fill_request(int b) {
    while (!need_fill[b]) tight_loop_contents();
    need_fill[b] = 0;
    return b;
}

static void dma_set_running(bool on) {
    for (int i = 0; i < 2; i++) {
        io_rw_32 *ctrl = &dma_hw->ch[i ? dma_b : dma_a].al1_ctrl;
        if (on) hw_set_bits(ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
        else hw_clear_bits(ctrl, DMA_CH0_CTRL_TRIG_EN_BITS);
    }
}

// The DMA is paused across the load because a flash write blocks the DMA interrupt.
static void voice_switch(uint8_t voice, bool save) {
    while (!need_fill[0] && !need_fill[1]) tight_loop_contents();
    int b = need_fill[0] ? 0 : 1;
    need_fill[b] = 0;
    fade_step = -FADE_UNITY / SAMP_BUF;
    fill_buffer(b);
    uint32_t rest = dmabuf[b][SAMP_BUF - 1];
    int o = wait_fill_request(1 - b);
    for (int i = 0; i < SAMP_BUF; i++) dmabuf[o][i] = rest;
    wait_fill_request(b);
    dma_set_running(false);

    if (voice != mb_voice_active()) {
        voice_load(voice);
        mb_voice_set_active(voice);
    }
    if (save) {
        mb_voice_store_save(mb_voice_flash_ops(), mb_voice_flash_sector(), voice, MB_VOICE_LIST_ID);
        mb_voice_set_saved(voice);
    }

    fade_step = FADE_UNITY / SAMP_BUF;
    fill_buffer(b);
    dma_set_running(true);
}
#endif

void audioRun(void) {
    dma_delivery_start();
    while (true) {
#ifndef MB_TONE_TEST
        speech_drain();
#endif
        if (need_fill[0]) { need_fill[0] = 0; fill_buffer(0); }
        if (need_fill[1]) { need_fill[1] = 0; fill_buffer(1); }
#ifdef MB_REVOICE
        switch_pending();
#endif
    }
}

#ifdef MB_PHI2_SELFTEST
// PHI2 self-test tone: advancing -> ~1518 Hz beep, frozen -> ~180 Hz buzz
void audioSelfTestPhi2(bool advancing) {
    uint16_t tp = advancing ? 42u : 354u;
    audioWritePsg0Reg(0); audioWritePsg0(tp & 0xFF);
    audioWritePsg0Reg(1); audioWritePsg0((tp >> 8) & 0x0F);
    audioWritePsg0Reg(7); audioWritePsg0(0xFE);              // mixer: tone A on (active low)
    audioWritePsg0Reg(8); audioWritePsg0(0x0F);
    audioWritePsg1Reg(0); audioWritePsg1(tp & 0xFF);
    audioWritePsg1Reg(1); audioWritePsg1((tp >> 8) & 0x0F);
    audioWritePsg1Reg(7); audioWritePsg1(0xFE);
    audioWritePsg1Reg(8); audioWritePsg1(0x0F);

    uint32_t samples = 700000u / (uint32_t)g_sampleUs;
    for (uint32_t i = 0; i < samples; i++) {
        pwm_hw->slice[audioSlice].cc = next_sample_word();
        busy_wait_us((uint64_t)g_sampleUs);
    }

    audioResetPsg0();
    audioResetPsg1();
    pwm_set_both_levels(audioSlice, 0, 0);
}
#endif

void    audioWritePsg0Reg(uint8_t r) { psg0Reg = r; }
void    audioWritePsg1Reg(uint8_t r) { psg1Reg = r; }
void    audioWritePsg0(uint8_t v)    { PSG_writeReg(psg0, psg0Reg, v); }
void    audioWritePsg1(uint8_t v)    { PSG_writeReg(psg1, psg1Reg, v); }
void    audioResetPsg0(void)         { PSG_reset(psg0); }
void    audioResetPsg1(void)         { PSG_reset(psg1); }
