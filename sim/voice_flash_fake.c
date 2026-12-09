#include "voice_flash_fake.h"

uint8_t g_fake_flash[FAKE_FLASH_SIZE];
int g_fake_programs, g_fake_erases, g_fake_violations;
int g_fake_tear_after = -1;
void (*g_fake_flash_busy)(int erase);

void fake_flash_reset(void) {
    for (uint32_t i = 0; i < FAKE_FLASH_SIZE; i++) g_fake_flash[i] = 0xFF;
    g_fake_programs = g_fake_erases = g_fake_violations = 0;
    g_fake_tear_after = -1;
}

static void fake_read(uint32_t off, uint8_t *dst, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) dst[i] = g_fake_flash[off + i];
}

static void fake_program(uint32_t off, const uint8_t *src) {
    g_fake_programs++;
    if (g_fake_flash_busy) g_fake_flash_busy(0);
    if (off % MB_VOICE_STORE_PAGE || off + MB_VOICE_STORE_PAGE > FAKE_FLASH_SIZE) { g_fake_violations++; return; }
    uint32_t n = MB_VOICE_STORE_PAGE;
    if (g_fake_tear_after >= 0) { n = (uint32_t)g_fake_tear_after; g_fake_tear_after = -1; }
    for (uint32_t i = 0; i < n; i++) {
        uint8_t now = g_fake_flash[off + i];
        if ((now & src[i]) != src[i] && src[i] != 0xFF) g_fake_violations++;
        g_fake_flash[off + i] = now & src[i];
    }
}

static void fake_erase(uint32_t off) {
    g_fake_erases++;
    if (g_fake_flash_busy) g_fake_flash_busy(1);
    if (off % MB_VOICE_STORE_SECTOR || off + MB_VOICE_STORE_SECTOR > FAKE_FLASH_SIZE) { g_fake_violations++; return; }
    for (uint32_t i = 0; i < MB_VOICE_STORE_SECTOR; i++) g_fake_flash[off + i] = 0xFF;
}

static const mb_flash_ops FAKE = { fake_read, fake_program, fake_erase };

const mb_flash_ops *mb_voice_flash_ops(void) {
    return &FAKE;
}

uint32_t mb_voice_flash_sector(void) {
    return MB_VOICE_STORE_SECTOR;
}
