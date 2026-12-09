#include "mb_voice_store.h"

#define SLOTS (MB_VOICE_STORE_SECTOR / MB_VOICE_STORE_RECORD)

static const uint8_t MAGIC[4] = { 'M', 'B', 'V', '2' };

typedef struct {
    uint8_t voice;
    uint32_t list_id;
    uint32_t next;
} scan_result;

static int blank(const uint8_t *r) {
    for (uint32_t i = 0; i < MB_VOICE_STORE_RECORD; i++) if (r[i] != 0xFF) return 0;
    return 1;
}

static int valid(const uint8_t *r) {
    for (int i = 0; i < 4; i++) if (r[i] != MAGIC[i]) return 0;
    return r[5] == (uint8_t)~r[4];
}

static uint32_t get_id(const uint8_t *r) {
    return (uint32_t)r[6] | (uint32_t)r[7] << 8 | (uint32_t)r[8] << 16 | (uint32_t)r[9] << 24;
}

static scan_result scan(const mb_flash_ops *f, uint32_t sector) {
    scan_result s = { MB_VOICE_STORE_NONE, 0, 0 };
    uint8_t r[MB_VOICE_STORE_RECORD];
    for (uint32_t slot = 0; slot < SLOTS; slot++) {
        f->read(sector + slot * MB_VOICE_STORE_RECORD, r, MB_VOICE_STORE_RECORD);
        if (blank(r)) continue;
        s.next = slot + 1;
        if (valid(r)) {
            s.voice = r[4];
            s.list_id = get_id(r);
        }
    }
    return s;
}

uint8_t mb_voice_store_load(const mb_flash_ops *f, uint32_t sector, uint32_t list_id) {
    scan_result s = scan(f, sector);
    return s.list_id == list_id ? s.voice : MB_VOICE_STORE_NONE;
}

void mb_voice_store_save(const mb_flash_ops *f, uint32_t sector, uint8_t voice, uint32_t list_id) {
    scan_result s = scan(f, sector);
    if (s.voice == voice && s.list_id == list_id) return;
    if (s.next == SLOTS) {
        f->erase(sector);
        s.next = 0;
    }
    uint32_t off = s.next * MB_VOICE_STORE_RECORD;
    uint32_t page = off & ~(MB_VOICE_STORE_PAGE - 1);
    uint8_t buf[MB_VOICE_STORE_PAGE];
    for (uint32_t i = 0; i < MB_VOICE_STORE_PAGE; i++) buf[i] = 0xFF;
    uint8_t *r = buf + (off - page);
    for (int i = 0; i < 4; i++) r[i] = MAGIC[i];
    r[4] = voice;
    r[5] = (uint8_t)~voice;
    for (int i = 0; i < 4; i++) r[6 + i] = (uint8_t)(list_id >> (8 * i));
    f->program(sector + page, buf);
}
