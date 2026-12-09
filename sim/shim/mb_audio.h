#pragma once
#include <stdint.h>
#define AY_OP_REG    0
#define AY_OP_DATA   1
#define AY_OP_RESET  2
static inline uint32_t ay_cmd(int op, int ch, uint8_t v) {
    return ((uint32_t)op << 16) | ((uint32_t)ch << 8) | (uint32_t)v;
}
#define AY_STAMP_SHIFT 18
#define AY_STAMP_MASK  0x3FFFu
static inline uint32_t ay_cmd_at(int op, int ch, uint8_t v, uint32_t phi2) {
    return ay_cmd(op, ch, v) | (phi2 & AY_STAMP_MASK) << AY_STAMP_SHIFT;
}
void mb_audio_post(uint32_t cmd);
