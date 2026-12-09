#include "mb_version.h"

#include "mb_version_gen.h"   // generated at build time

#ifndef MB_VERSION_STR
#define MB_VERSION_STR "unknown"
#endif

#ifndef MB_HOST_SIM
#include "pico/binary_info.h"
bi_decl(bi_program_version_string(MB_VERSION_STR));   // so `picotool info` reports it
#endif

static const char VERSION[] = MB_VERSION_STR;
#define VLEN (sizeof(VERSION) - 1)

static uint8_t page;



#ifdef MB_REVOICE
#include "mb_voice.h"

static uint8_t voice_byte(uint8_t i) {
    if (i == 0) return (uint8_t)('0' + mb_voice_count());
    if (i == 1) return (uint8_t)('0' + mb_voice_active());
    uint8_t voice = (uint8_t)((i - 2) / MB_VOICE_NAME_LEN), at = (uint8_t)((i - 2) % MB_VOICE_NAME_LEN);
    if (voice == mb_voice_count() && at == 0) return (uint8_t)('0' + mb_voice_saved());
    if (voice >= mb_voice_count()) return MB_INFO_NONE;
    const char *name = mb_voice_name(voice);
    for (uint8_t k = 0; k < at; k++) if (!name[k]) return ' ';
    return name[at] ? (uint8_t)name[at] : ' ';
}
#endif

void mb_info_select_page(uint8_t p) {
    page = p;
}

uint8_t mb_info_stage(uint8_t i) {
    if (page == MB_INFO_PAGE_VERSION) {
        if (i >= MB_VERSION_STR_LEN) return MB_INFO_NONE;
        return (uint8_t)(i < VLEN ? VERSION[i] : ' ');
    }
#ifdef MB_REVOICE
    if (page == MB_INFO_PAGE_VOICES) return voice_byte(i);
#endif
    return MB_INFO_NONE;
}
