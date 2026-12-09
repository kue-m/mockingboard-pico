#include "mb_voice_flash.h"

#include "hardware/flash.h"
#include "hardware/sync.h"
#include "pico/platform.h"

static void flash_read(uint32_t off, uint8_t *dst, uint32_t n) {
    const uint8_t *src = (const uint8_t *)(XIP_BASE + off);
    for (uint32_t i = 0; i < n; i++) dst[i] = src[i];
}

static void flash_program(uint32_t off, const uint8_t *src) {
    uint32_t ints = save_and_disable_interrupts();
    flash_range_program(off, src, MB_VOICE_STORE_PAGE);
    restore_interrupts(ints);
}

static void flash_erase(uint32_t off) {
    uint32_t ints = save_and_disable_interrupts();
    flash_range_erase(off, MB_VOICE_STORE_SECTOR);
    restore_interrupts(ints);
}

static const mb_flash_ops OPS = { flash_read, flash_program, flash_erase };

const mb_flash_ops *mb_voice_flash_ops(void) {
    return &OPS;
}

uint32_t mb_voice_flash_sector(void) {
    return PICO_FLASH_SIZE_BYTES - MB_VOICE_STORE_SECTOR;
}
