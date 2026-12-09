/* Chip-0 AY data writes R14 'M', R15 'B', R14 'V', R15 n, R15 n ^ 0xFF select voice n. 'S' in place of 'V' also saves it. */
#pragma once

#include <stdint.h>

#define MB_VOICE_NAME_LEN 16
#define MB_VOICE_SAVE     0x100

void    mb_voice_init(uint8_t count, uint8_t active, const char (*names)[MB_VOICE_NAME_LEN + 1]);
int     mb_voice_note(uint8_t reg, uint8_t v);
void    mb_voice_set_active(uint8_t voice);
uint8_t mb_voice_active(void);
void    mb_voice_set_saved(uint8_t voice);
uint8_t mb_voice_saved(void);
uint8_t mb_voice_count(void);
const char *mb_voice_name(uint8_t voice);
