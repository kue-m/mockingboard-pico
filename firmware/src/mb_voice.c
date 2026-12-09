#include "mb_voice.h"

#include <stdbool.h>

#define REG_A 14
#define REG_B 15

static const struct { uint8_t reg, val; } KNOCK[] = { { REG_A, 'M' }, { REG_B, 'B' } };
#define KNOCK_LEN 2
#define STEP_KIND KNOCK_LEN
#define STEP_VOICE  (KNOCK_LEN + 1)
#define STEP_VERIFY (KNOCK_LEN + 2)

static uint8_t step;
static uint8_t pending;
static bool    save;
static uint8_t count = 1;
static volatile uint8_t active;
static volatile uint8_t saved;
static const char (*voice_names)[MB_VOICE_NAME_LEN + 1];

void mb_voice_init(uint8_t n, uint8_t voice, const char (*names)[MB_VOICE_NAME_LEN + 1]) {
    count = n;
    voice_names = names;
    active = voice < n ? voice : 0;
    saved = active;
    step = 0;
}

static uint8_t restart(uint8_t reg, uint8_t v) {
    return (reg == KNOCK[0].reg && v == KNOCK[0].val) ? 1 : 0;
}

int mb_voice_note(uint8_t reg, uint8_t v) {
    if (step < KNOCK_LEN) {
        step = (reg == KNOCK[step].reg && v == KNOCK[step].val) ? step + 1 : restart(reg, v);
        return -1;
    }
    if (step == STEP_KIND && reg == REG_A && (v == 'V' || v == 'S')) {
        save = v == 'S';
        step = STEP_VOICE;
        return -1;
    }
    if (step == STEP_VOICE && reg == REG_B) {
        pending = v;
        step = STEP_VERIFY;
        return -1;
    }
    if (step == STEP_VERIFY && reg == REG_B && v == (uint8_t)~pending) {
        step = 0;
        if (pending >= count) return -1;
        if (save) return MB_VOICE_SAVE | pending;
        return pending != active ? pending : -1;
    }
    step = restart(reg, v);
    return -1;
}

void mb_voice_set_active(uint8_t voice) {
    if (voice < count) active = voice;
}

uint8_t mb_voice_active(void) {
    return active;
}

void mb_voice_set_saved(uint8_t voice) {
    if (voice < count) saved = voice;
}

uint8_t mb_voice_saved(void) {
    return saved;
}

uint8_t mb_voice_count(void) {
    return count;
}

const char *mb_voice_name(uint8_t voice) {
    return voice < count ? voice_names[voice] : "";
}
