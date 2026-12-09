#pragma once

#include <stdint.h>

#define MB_VOICE_STORE_SECTOR 4096u
#define MB_VOICE_STORE_PAGE   256u
#define MB_VOICE_STORE_RECORD 16u
#define MB_VOICE_STORE_NONE   0xFF

typedef struct {
    void (*read)(uint32_t off, uint8_t *dst, uint32_t n);
    void (*program)(uint32_t off, const uint8_t *src);
    void (*erase)(uint32_t off);
} mb_flash_ops;

uint8_t mb_voice_store_load(const mb_flash_ops *f, uint32_t sector, uint32_t list_id);
void    mb_voice_store_save(const mb_flash_ops *f, uint32_t sector, uint8_t voice, uint32_t list_id);
