#pragma once

#include <stdint.h>

#include "mb_voice_flash.h"

#define FAKE_FLASH_SIZE (2u * MB_VOICE_STORE_SECTOR)

extern uint8_t  g_fake_flash[FAKE_FLASH_SIZE];
extern int      g_fake_programs, g_fake_erases, g_fake_violations;
extern int      g_fake_tear_after;
extern void   (*g_fake_flash_busy)(int erase);

void fake_flash_reset(void);
