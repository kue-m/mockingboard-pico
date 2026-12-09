#pragma once

#include <stdint.h>

#define REVOICE_OPS    4
#define REVOICE_VOICES 6   /* AY0 A, B, C then AY1 A, B, C */
#define REVOICE_ZONES  4

enum { REVOICE_FM = 0, REVOICE_WAVE = 1, REVOICE_SAMPLE = 2 };
enum { REVOICE_PULSE = 0, REVOICE_SAW = 1, REVOICE_TRIANGLE = 2, REVOICE_2A03_TRIANGLE = 3 };

typedef struct {
    const int8_t *data;
    uint32_t loop_start, loop_end;
    uint32_t rate;
    float    root;
} revoice_zone;

typedef struct {
    uint8_t  algorithm;
    uint8_t  feedback;
    uint8_t  mul[REVOICE_OPS];
    uint16_t level[REVOICE_OPS];
    uint16_t brightness;
    uint8_t  type;
    uint8_t  shape;
    uint16_t duty;
    float    cutoff;
    uint16_t duty_span;
    float    pwm_hz;
    const revoice_zone *zones;
    uint8_t  n_zones;
} revoice_patch;

typedef struct {
    const revoice_patch *patches;
    uint8_t  n_patches;
    uint8_t  voice_patch[REVOICE_VOICES];
    uint16_t ladder_unit;
    uint16_t lpf_alpha;
} revoice_pack;
