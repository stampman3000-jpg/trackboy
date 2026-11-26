#include "relationship_rules.h"
#include <string.h>

static const char HEX[] = "0123456789abcdef";
_Static_assert(TB_REL_RULE_BYTES == 4 + 5 * 2 + 2 + 21, "rule record size mismatch");

static uint32_t crc32(const uint8_t *p, size_t n) {
    uint32_t c = UINT32_C(0xffffffff);
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        for (int bit = 0; bit < 8; ++bit)
            c = (c >> 1) ^ (UINT32_C(0xedb88320) & (uint32_t)-(int32_t)(c & 1));
    }
    return ~c;
}

static int unhex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

void tb_rel_bank_init(TbRelBank *bank) {
    if (!bank) return;
    memset(bank, 0, sizeof *bank);
    for (int i = 0; i < TB_REL_RULES; ++i) {
        TbRelRule *r = &bank->rule[i];
        r->seed = 1; r->every = r->duration = r->variation_every = 1;
        r->reach = 1; r->chance = 100; r->note_high = 127;
        r->apply_boundary = TB_REL_APPLY_BAR;
    }
}

int tb_rel_rule_valid(const TbRelRule *r) {
    return r && r->enabled <= 1 && r->behaviour <= 6 && (!r->enabled || r->behaviour != TB_REL_NONE) &&
        r->source_track < 8 && r->target_track < 8 && r->source_mode <= 1 && r->clock_track < 8 &&
        r->period_unit <= TB_REL_TARGET_EVENTS && r->duration_unit <= TB_REL_TARGET_EVENTS &&
        r->offset_unit <= TB_REL_TARGET_EVENTS && r->variation_unit <= TB_REL_TARGET_EVENTS &&
        r->reach_unit <= TB_REL_BARS && r->apply_boundary <= 2 && r->direction <= 2 &&
        r->pitch_mode <= 1 && r->interval_unit <= 1 && r->chance <= 100 && r->variation_mode <= 1 &&
        r->contour_mode <= 1 && r->match_mode <= 1 && r->note_low <= r->note_high && r->note_high <= 127 &&
        r->amount >= -100 && r->amount <= 100 && r->interval >= -127 && r->interval <= 127 &&
        r->every && r->duration && r->variation_every;
}

int tb_rel_rule_needs_history(const TbRelRule *r) {
    if (!r) return 0;
    if (r->period_unit<TB_REL_SOURCE_EVENTS)
        return r->duration_unit>=TB_REL_SOURCE_EVENTS || (r->offset && r->offset_unit>=TB_REL_SOURCE_EVENTS);
    return r->duration_unit!=r->period_unit;
}

int tb_rel_rule_equal(const TbRelRule *a, const TbRelRule *b) {
    return a && b && a->seed == b->seed && a->every == b->every && a->duration == b->duration &&
        a->offset == b->offset && a->variation_every == b->variation_every && a->reach == b->reach &&
        a->interval == b->interval && a->amount == b->amount && a->enabled == b->enabled &&
        a->behaviour == b->behaviour && a->source_track == b->source_track && a->target_track == b->target_track &&
        a->source_mode == b->source_mode && a->clock_track == b->clock_track && a->period_unit == b->period_unit &&
        a->duration_unit == b->duration_unit && a->offset_unit == b->offset_unit && a->variation_unit == b->variation_unit &&
        a->apply_boundary == b->apply_boundary && a->direction == b->direction && a->pitch_mode == b->pitch_mode &&
        a->interval_unit == b->interval_unit && a->chance == b->chance && a->note_low == b->note_low &&
        a->note_high == b->note_high && a->variation_mode == b->variation_mode && a->contour_mode == b->contour_mode &&
        a->reach_unit == b->reach_unit && a->match_mode == b->match_mode;
}

static void put16(uint8_t *raw, size_t *at, uint16_t value) {
    raw[(*at)++] = (uint8_t)(value >> 8); raw[(*at)++] = (uint8_t)value;
}
static uint16_t get16(const uint8_t *raw, size_t *at) {
    uint16_t hi = raw[(*at)++]; return (uint16_t)((hi << 8) | raw[(*at)++]);
}

size_t tb_rel_bank_save(const TbRelBank *bank, char *out, size_t cap) {
    if (!bank || !out || cap < TB_REL_BANK_CAP) return 0;
    uint8_t raw[TB_REL_RULES * TB_REL_RULE_BYTES]; size_t at = 0;
    for (int i = 0; i < TB_REL_RULES; ++i) {
        const TbRelRule *r = &bank->rule[i];
        if (!tb_rel_rule_valid(r)) return 0;
        raw[at++] = (uint8_t)(r->seed >> 24); raw[at++] = (uint8_t)(r->seed >> 16);
        raw[at++] = (uint8_t)(r->seed >> 8); raw[at++] = (uint8_t)r->seed;
        put16(raw,&at,r->every); put16(raw,&at,r->duration); put16(raw,&at,r->offset);
        put16(raw,&at,r->variation_every); put16(raw,&at,r->reach);
        raw[at++] = (uint8_t)(r->interval + 127);
        raw[at++] = (uint8_t)(r->amount + 100);
        raw[at++] = r->enabled; raw[at++] = r->behaviour; raw[at++] = r->source_track;
        raw[at++] = r->target_track; raw[at++] = r->source_mode; raw[at++] = r->clock_track;
        raw[at++] = r->period_unit; raw[at++] = r->duration_unit; raw[at++] = r->offset_unit;
        raw[at++] = r->variation_unit; raw[at++] = r->apply_boundary; raw[at++] = r->direction;
        raw[at++] = r->pitch_mode; raw[at++] = r->interval_unit; raw[at++] = r->chance;
        raw[at++] = r->note_low; raw[at++] = r->note_high; raw[at++] = r->variation_mode;
        raw[at++] = r->contour_mode; raw[at++] = r->reach_unit; raw[at++] = r->match_mode;
    }
    if (at != sizeof raw) return 0;
    memcpy(out, "R1:", 3); size_t n = 3;
    for (size_t i = 0; i < sizeof raw; ++i) { out[n++] = HEX[raw[i] >> 4]; out[n++] = HEX[raw[i] & 15]; }
    uint32_t crc = crc32(raw, sizeof raw);
    for (int i = 7; i >= 0; --i) out[n++] = HEX[(crc >> (i * 4)) & 15];
    out[n] = 0; return n;
}

int tb_rel_bank_load(TbRelBank *bank, const char *text) {
    if (!bank || !text || strlen(text) != TB_REL_BANK_CAP - 1 || strncmp(text, "R1:", 3)) return 0;
    uint8_t raw[TB_REL_RULES * TB_REL_RULE_BYTES]; size_t n = 3;
    for (size_t i = 0; i < sizeof raw; ++i) {
        int hi = unhex(text[n++]), lo = unhex(text[n++]);
        if (hi < 0 || lo < 0) return 0;
        raw[i] = (uint8_t)((hi << 4) | lo);
    }
    uint32_t expected = 0;
    for (int i = 0; i < 8; ++i) { int v = unhex(text[n++]); if (v < 0) return 0; expected = (expected << 4) | (unsigned)v; }
    if (expected != crc32(raw, sizeof raw)) return 0;
    TbRelBank next; memset(&next, 0, sizeof next); size_t at = 0;
    for (int i = 0; i < TB_REL_RULES; ++i) {
        TbRelRule *r = &next.rule[i];
        r->seed = (uint32_t)raw[at] << 24 | (uint32_t)raw[at+1] << 16 | (uint32_t)raw[at+2] << 8 | raw[at+3]; at += 4;
        r->every=get16(raw,&at); r->duration=get16(raw,&at); r->offset=get16(raw,&at);
        r->variation_every=get16(raw,&at); r->reach=get16(raw,&at);
        if (raw[at] > 254 || raw[at+1] > 200) return 0;
        r->interval=(int16_t)raw[at++]-127; r->amount=(int8_t)((int)raw[at++]-100);
        r->enabled=raw[at++]; r->behaviour=raw[at++]; r->source_track=raw[at++];
        r->target_track=raw[at++]; r->source_mode=raw[at++]; r->clock_track=raw[at++];
        r->period_unit=raw[at++]; r->duration_unit=raw[at++]; r->offset_unit=raw[at++];
        r->variation_unit=raw[at++]; r->apply_boundary=raw[at++]; r->direction=raw[at++];
        r->pitch_mode=raw[at++]; r->interval_unit=raw[at++]; r->chance=raw[at++];
        r->note_low=raw[at++]; r->note_high=raw[at++]; r->variation_mode=raw[at++];
        r->contour_mode=raw[at++]; r->reach_unit=raw[at++]; r->match_mode=raw[at++];
        if (!tb_rel_rule_valid(r)) return 0;
    }
    if (at != sizeof raw) return 0;
    *bank = next; return 1;
}
