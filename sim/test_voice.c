#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "mb_voice.h"
#include "mb_version.h"
#include "mb_version_gen.h"

static const char NAMES[15][MB_VOICE_NAME_LEN + 1] = {
    "MOCKINGBOARD C", "YM2612", "SIXTEEN CHARS OK", "C", "D", "E", "F", "G", "H", "I", "J", "K", "L", "M", "N",
};
static const char PACK_FIRST[2][MB_VOICE_NAME_LEN + 1] = { "YM2612", "MOCKINGBOARD C" };

static int g_pass, g_fail;
#define CHECK(cond, msg) do { if (cond) g_pass++; else { g_fail++; printf("FAIL: %s\n", msg); } } while (0)

typedef struct { uint8_t reg, v; } wr;

static int feed(const wr *w, int n) {
    int got = -1;
    for (int i = 0; i < n; i++) {
        int r = mb_voice_note(w[i].reg, w[i].v);
        if (r >= 0) got = r;
    }
    return got;
}

static int knock(uint8_t voice) {
    const wr w[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'V' }, { 15, voice }, { 15, (uint8_t)~voice } };
    return feed(w, 5);
}

static void test_sequence(void) {
    mb_voice_init(3, 0, NAMES);
    CHECK(mb_voice_count() == 3 && mb_voice_active() == 0, "init: count and active voice");
    CHECK(knock(1) == 1, "the full sequence selects voice 1");
    CHECK(mb_voice_active() == 0, "the decoder reports the voice, the caller makes it active");
    mb_voice_set_active(1);
    CHECK(mb_voice_active() == 1, "set_active");
    CHECK(knock(1) == -1, "selecting the active voice is not a switch");
    CHECK(knock(2) == 2, "voice 2");
    CHECK(knock(0) == 0, "voice 0 (the stock sound)");
    CHECK(knock(3) == -1, "a voice past the count is ignored");
    CHECK(knock(0xFF) == -1, "voice 0xFF is ignored");
    mb_voice_set_active(7);
    CHECK(mb_voice_active() == 1, "set_active ignores a voice past the count");

    const wr steps[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'V' }, { 15, 2 }, { 15, 0xFD } };
    int prefix_ok = 1;
    for (int n = 1; n < 5; n++) if (feed(steps, n) != -1) prefix_ok = 0;
    CHECK(prefix_ok, "no prefix of the sequence switches");
}

static void test_rejections(void) {
    mb_voice_init(3, 0, NAMES);
    const wr wrong_reg[] = { { 14, 'M' }, { 14, 'B' }, { 14, 'V' }, { 15, 1 }, { 15, 0xFE } };
    CHECK(feed(wrong_reg, 5) == -1, "step 2 on the wrong register");
    const wr order[] = { { 15, 'B' }, { 14, 'M' }, { 14, 'V' }, { 15, 1 }, { 15, 0xFE } };
    CHECK(feed(order, 5) == -1, "knock steps out of order");
    const wr bad_check[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'V' }, { 15, 1 }, { 15, 0xFF } };
    CHECK(feed(bad_check, 5) == -1, "a wrong complement");
    const wr interleave[] = { { 14, 'M' }, { 15, 'B' }, { 7, 0x3F }, { 14, 'V' }, { 15, 1 }, { 15, 0xFE } };
    CHECK(feed(interleave, 6) == -1, "another chip-0 write in the middle");
    const wr voice_on_a[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'V' }, { 14, 1 }, { 15, 0xFE } };
    CHECK(feed(voice_on_a, 5) == -1, "the voice byte on R14");
    const wr check_on_a[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'V' }, { 15, 1 }, { 14, 0xFE } };
    CHECK(feed(check_on_a, 5) == -1, "the complement on R14");
    CHECK(knock(1) == 1, "a clean sequence after rejections still works");
}

static void test_restart(void) {
    mb_voice_init(3, 0, NAMES);
    const wr resync[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'M' }, { 15, 'B' }, { 14, 'V' }, { 15, 2 }, { 15, 0xFD } };
    CHECK(feed(resync, 7) == 2, "an 'M' mid-sequence starts it over");
    const wr resync_late[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'V' }, { 14, 'M' }, { 15, 'B' }, { 14, 'V' }, { 15, 1 }, { 15, 0xFE } };
    CHECK(feed(resync_late, 8) == 1, "an 'M' in the voice slot starts it over");
    const wr resync_check[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'V' }, { 15, 1 }, { 14, 'M' }, { 15, 'B' }, { 14, 'V' }, { 15, 2 }, { 15, 0xFD } };
    CHECK(feed(resync_check, 9) == 2, "an 'M' in the complement slot starts it over");
}

static int knock_save(uint8_t voice) {
    const wr w[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'S' }, { 15, voice }, { 15, (uint8_t)~voice } };
    return feed(w, 5);
}

static void test_save(void) {
    mb_voice_init(3, 1, NAMES);
    CHECK(mb_voice_saved() == 1, "init: the voice the card starts with is the saved voice");
    CHECK(knock_save(1) == (MB_VOICE_SAVE | 1), "a save of the playing voice is reported");
    CHECK(knock_save(2) == (MB_VOICE_SAVE | 2), "a save of another voice is reported");
    CHECK(knock_save(3) == -1 && knock_save(0xFF) == -1, "a save past the count is ignored");
    const wr bad_check[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'S' }, { 15, 1 }, { 15, 0xFF } };
    CHECK(feed(bad_check, 5) == -1, "a save with a wrong complement");
    const wr interleave[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'S' }, { 7, 0x3F }, { 15, 1 }, { 15, 0xFE } };
    CHECK(feed(interleave, 6) == -1, "a save with another chip-0 write in the middle");
    const wr kind_on_b[] = { { 14, 'M' }, { 15, 'B' }, { 15, 'S' }, { 15, 1 }, { 15, 0xFE } };
    CHECK(feed(kind_on_b, 5) == -1, "the 'S' on R15");
    const wr other_kind[] = { { 14, 'M' }, { 15, 'B' }, { 14, 'X' }, { 15, 1 }, { 15, 0xFE } };
    CHECK(feed(other_kind, 5) == -1, "a third byte other than 'V' or 'S'");
    CHECK(knock(2) == 2, "a switch after a save is a switch, not a save");
    mb_voice_set_saved(2);
    CHECK(mb_voice_saved() == 2 && mb_voice_active() == 1, "set_saved changes the saved voice only");
    mb_voice_set_saved(7);
    CHECK(mb_voice_saved() == 2, "set_saved ignores a voice past the count");
}

static void test_init_clamps(void) {
    mb_voice_init(2, 5, NAMES);
    CHECK(mb_voice_active() == 0 && mb_voice_saved() == 0, "a saved voice past the count falls back to voice 0");
    mb_voice_init(2, 1, NAMES);
    CHECK(mb_voice_active() == 1 && mb_voice_saved() == 1, "a saved voice in range is kept");
}

static uint32_t rng = 0x12345678u;
static uint32_t next(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

static void test_fuzz(void) {
    mb_voice_init(15, 0, NAMES);
    long switches = 0;
    for (long i = 0; i < 20000000; i++) {
        uint32_t r = next();
        if (mb_voice_note((uint8_t)(r & 0x0F), (uint8_t)(r >> 8)) >= 0) switches++;
    }
    CHECK(switches == 0, "20M random chip-0 writes to any register never switch");
    switches = 0;
    for (long i = 0; i < 20000000; i++) {
        uint32_t r = next();
        if (mb_voice_note((uint8_t)(14 + (r & 1)), (uint8_t)(r >> 8)) >= 0) switches++;
    }
    CHECK(switches == 0, "20M random R14/R15 writes never switch");
}

static int page_byte(uint8_t i) {
    mb_info_select_page(MB_INFO_PAGE_VOICES);
    return mb_info_stage(i);
}

static void read_name(uint8_t voice, char *out) {
    for (int k = 0; k < MB_VOICE_NAME_LEN; k++) out[k] = (char)page_byte((uint8_t)(2 + voice * MB_VOICE_NAME_LEN + k));
    out[MB_VOICE_NAME_LEN] = 0;
}

static void test_page(void) {
    char name[MB_VOICE_NAME_LEN + 1];
    mb_voice_init(3, 2, NAMES);
    CHECK(page_byte(0) == '3' && page_byte(1) == '2', "page 3: voice count and active voice as digits");
    read_name(0, name);
    CHECK(!strcmp(name, "MOCKINGBOARD C  "), "page 3: voice 0's name, space-padded");
    read_name(1, name);
    CHECK(!strcmp(name, "YM2612          "), "page 3: voice 1's name");
    read_name(2, name);
    CHECK(!strcmp(name, "SIXTEEN CHARS OK"), "page 3: a 16-character name fills its field");
    CHECK(page_byte(2 + 3 * MB_VOICE_NAME_LEN) == '2', "page 3: the saved voice follows the last name");
    CHECK(page_byte(3 + 3 * MB_VOICE_NAME_LEN) == MB_INFO_NONE, "page 3: past the saved voice stages 0xFF");
    mb_voice_set_active(1);
    CHECK(page_byte(1) == '1' && page_byte(2 + 3 * MB_VOICE_NAME_LEN) == '2',
          "page 3: the active voice is read live, apart from the saved one");
    mb_voice_set_saved(0);
    CHECK(page_byte(2 + 3 * MB_VOICE_NAME_LEN) == '0', "page 3: the saved voice is read live");
    mb_voice_init(15, 14, NAMES);
    read_name(14, name);
    CHECK(page_byte(0) == '0' + 15 && !strcmp(name, "N               "), "page 3: fifteen voices fit the page");
    int nonzero = 1;
    for (int i = 0; i < 256; i++) if (page_byte((uint8_t)i) == 0) nonzero = 0;
    CHECK(nonzero, "page 3: no staged byte is ever 0");
    CHECK(!strcmp(mb_voice_name(15), ""), "a voice past the count has no name");
    mb_voice_init(2, 0, PACK_FIRST);
    read_name(0, name);
    char second[MB_VOICE_NAME_LEN + 1];
    read_name(1, second);
    CHECK(page_byte(0) == '2' && !strcmp(name, "YM2612          ") && !strcmp(second, "MOCKINGBOARD C  "),
          "page 3: the voices in the build's order, the stock voice anywhere in it");
    mb_info_select_page(MB_INFO_PAGE_VERSION);
    CHECK(mb_info_stage(0) == (uint8_t)MB_VERSION_STR[0], "the version page is unaffected");
}

int main(void) {
    test_sequence();
    test_rejections();
    test_save();
    test_restart();
    test_init_clamps();
    test_fuzz();
    test_page();
    printf("%s: %d/%d checks passed\n", g_fail ? "FAIL" : "PASS", g_pass, g_pass + g_fail);
    return g_fail ? 1 : 0;
}
