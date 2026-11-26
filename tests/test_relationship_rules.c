#include "relationship_rules.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static void rewrite_crc(char *text) {
    uint32_t c = UINT32_C(0xffffffff); size_t data = TB_REL_RULES * TB_REL_RULE_BYTES;
    for (size_t i = 0; i < data; ++i) {
        char pair[] = {text[3+i*2], text[4+i*2], 0};
        c ^= (uint32_t)strtoul(pair, NULL, 16);
        for (int bit = 0; bit < 8; ++bit)
            c = (c >> 1) ^ (UINT32_C(0xedb88320) & (uint32_t)-(int32_t)(c & 1));
    }
    snprintf(text + 3 + data*2, 9, "%08x", ~c);
}

int main(void) {
    TbRelBank bank, restored; tb_rel_bank_init(&bank); tb_rel_bank_init(&restored);
    for (int i = 0; i < TB_REL_RULES; ++i) {
        TbRelRule *r = &bank.rule[i];
        r->enabled = 1; r->behaviour = (uint8_t)(1 + i % 6);
        r->source_track = (uint8_t)(i % 8); r->target_track = (uint8_t)((i+1) % 8);
        r->source_mode = (uint8_t)(i % 2); r->clock_track = (uint8_t)((i+2) % 8);
        r->every = (uint16_t)(1+i*3); r->duration = (uint16_t)(1+i*5); r->offset = (uint16_t)(i*7);
        r->variation_every = (uint16_t)(1+i*11); r->reach = (uint16_t)(i*13);
        r->period_unit = (uint8_t)(i%7); r->duration_unit = (uint8_t)((i+1)%7);
        r->offset_unit = (uint8_t)((i+2)%7); r->variation_unit = (uint8_t)((i+3)%7);
        r->reach_unit = (uint8_t)(i%3); r->match_mode = (uint8_t)(i%2);
        r->apply_boundary = (uint8_t)(i%3); r->direction = (uint8_t)(i%3);
        r->pitch_mode = (uint8_t)(i%2); r->interval_unit = (uint8_t)((i+1)%2);
        r->interval = (int16_t)(i*10-75); r->amount = (int8_t)(i*10-75);
        r->chance = (uint8_t)(i*6); r->note_low = (uint8_t)i; r->note_high = (uint8_t)(127-i);
        r->variation_mode = (uint8_t)(i%2); r->contour_mode = (uint8_t)((i+1)%2);
        r->seed = UINT32_C(0xfedc0000) + (uint32_t)i;
        CHECK(tb_rel_rule_valid(r));
    }
    char saved[TB_REL_BANK_CAP], again[TB_REL_BANK_CAP], bad[TB_REL_BANK_CAP];
    size_t n = tb_rel_bank_save(&bank, saved, sizeof saved);
    CHECK(n == sizeof saved - 1 && n < 2901);
    CHECK(!tb_rel_bank_save(&bank, again, n));
    CHECK(tb_rel_bank_load(&restored, saved));
    CHECK(tb_rel_bank_save(&restored, again, sizeof again) == n && !strcmp(saved, again));
    CHECK(restored.rule[15].seed == UINT32_C(0xfedc000f) && restored.rule[15].interval == 75);
    memcpy(bad, saved, sizeof bad); bad[20] = bad[20] == '0' ? '1' : '0';
    CHECK(!tb_rel_bank_load(&restored, bad));
    CHECK(tb_rel_bank_save(&restored, again, sizeof again) == n && !strcmp(saved, again));
    memcpy(bad, saved, sizeof bad); bad[33] = 'f'; bad[34] = 'f'; /* invalid signed amount */
    rewrite_crc(bad); CHECK(!tb_rel_bank_load(&restored, bad));
    CHECK(tb_rel_bank_save(&restored, again, sizeof again) == n && !strcmp(saved, again));
    bad[n-1] = 0; CHECK(!tb_rel_bank_load(&restored, bad));
    bank.rule[0].chance = 101; CHECK(!tb_rel_bank_save(&bank, again, sizeof again));
    puts("Relationship rule-bank codec passed");
    return 0;
}
