#include <stdint.h>
#include <stdio.h>

#include "mb_voice_store.h"
#include "voice_flash_fake.h"

static int g_pass, g_fail;
#define CHECK(cond, msg) do { if (cond) g_pass++; else { g_fail++; printf("FAIL: %s\n", msg); } } while (0)

#define SLOTS (MB_VOICE_STORE_SECTOR / MB_VOICE_STORE_RECORD)

static const mb_flash_ops *F;
static uint32_t SEC;

#define LIST 0xA1B2C3D4u

static uint8_t load(void) { return mb_voice_store_load(F, SEC, LIST); }
static void save(uint8_t v) { mb_voice_store_save(F, SEC, v, LIST); }

static void test_blank_and_basic(void) {
    fake_flash_reset();
    CHECK(load() == MB_VOICE_STORE_NONE, "blank sector: nothing saved");
    save(1);
    CHECK(load() == 1 && g_fake_programs == 1 && g_fake_erases == 0, "first save programs once, no erase");
    save(1);
    CHECK(g_fake_programs == 1, "saving the saved voice writes nothing");
    save(2);
    save(0);
    CHECK(load() == 0 && g_fake_programs == 3, "the last record wins");
    CHECK(g_fake_violations == 0, "programs only clear bits, page-aligned");
    int outside = 0;
    for (uint32_t i = 0; i < SEC; i++) if (g_fake_flash[i] != 0xFF) outside = 1;
    CHECK(!outside, "nothing written outside the voice sector");
}

static void test_wrap(void) {
    fake_flash_reset();
    for (uint32_t i = 0; i < SLOTS; i++) save((uint8_t)(i & 1));
    CHECK(g_fake_erases == 0 && g_fake_programs == (int)SLOTS, "a full sector without an erase");
    CHECK(load() == ((SLOTS - 1) & 1), "the last of a full sector wins");
    save(5);
    CHECK(g_fake_erases == 1 && load() == 5, "a full sector is erased and restarts at slot 0");
    CHECK(g_fake_flash[SEC + MB_VOICE_STORE_RECORD] == 0xFF, "after the erase only slot 0 is written");
    for (uint32_t i = 0; i < 3 * SLOTS; i++) save((uint8_t)(i % 3));
    CHECK(g_fake_erases == 4, "one erase per 256 changes");
    CHECK(g_fake_violations == 0, "no rule broken across wraps");
}

static void test_torn(void) {
    fake_flash_reset();
    save(3);
    g_fake_tear_after = MB_VOICE_STORE_RECORD + 4;
    save(4);
    CHECK(load() == 3 && g_fake_flash[SEC + MB_VOICE_STORE_RECORD] == 'M', "a torn record is skipped, the previous one wins");
    save(4);
    CHECK(load() == 4, "the next save goes after the torn slot");
    CHECK(g_fake_flash[SEC + 2 * MB_VOICE_STORE_RECORD] == 'M', "it lands in slot 2");
    fake_flash_reset();
    g_fake_tear_after = 5;
    save(7);
    CHECK(load() == MB_VOICE_STORE_NONE, "a torn first record reads as nothing saved");
    fake_flash_reset();
    for (int i = 0; i < 4; i++) g_fake_flash[SEC + i] = "MBV2"[i];
    g_fake_flash[SEC + 4] = 2;
    g_fake_flash[SEC + 5] = 0x00;
    CHECK(load() == MB_VOICE_STORE_NONE, "a record whose complement is wrong is invalid");
    g_fake_flash[SEC + 1] = 'X';
    g_fake_flash[SEC + 5] = (uint8_t)~2;
    CHECK(load() == MB_VOICE_STORE_NONE, "a record with the wrong magic is invalid");
    fake_flash_reset();
    save(3);
    g_fake_tear_after = MB_VOICE_STORE_RECORD + 8;
    save(4);
    CHECK(load() == MB_VOICE_STORE_NONE, "a record torn inside its list id reads as another list");
}

static void test_list_id(void) {
    fake_flash_reset();
    save(2);
    CHECK(mb_voice_store_load(F, SEC, LIST ^ 1u) == MB_VOICE_STORE_NONE, "a voice saved under another list reads as NONE");
    CHECK(load() == 2, "the same list reads it back");
    int programs = g_fake_programs;
    mb_voice_store_save(F, SEC, 2, LIST ^ 1u);
    CHECK(g_fake_programs == programs + 1, "the same voice under a new list is written");
    CHECK(mb_voice_store_load(F, SEC, LIST ^ 1u) == 2 && load() == MB_VOICE_STORE_NONE, "the new list's record wins");
    for (int i = 0; i < 4; i++) CHECK(g_fake_flash[SEC + MB_VOICE_STORE_RECORD + 6 + i] == (uint8_t)((LIST ^ 1u) >> (8 * i)),
                                      "the list id is stored little-endian after the voice");
    fake_flash_reset();
    for (int i = 0; i < 4; i++) g_fake_flash[SEC + i] = "MBV1"[i];
    g_fake_flash[SEC + 4] = 1;
    g_fake_flash[SEC + 5] = (uint8_t)~1;
    CHECK(load() == MB_VOICE_STORE_NONE, "a record from the previous format reads as nothing saved");
    CHECK(g_fake_violations == 0, "no rule broken");
}

int main(void) {
    F = mb_voice_flash_ops();
    SEC = mb_voice_flash_sector();
    test_blank_and_basic();
    test_wrap();
    test_torn();
    test_list_id();
    printf("%s: %d/%d checks passed\n", g_fail ? "FAIL" : "PASS", g_pass, g_pass + g_fail);
    return g_fail ? 1 : 0;
}
