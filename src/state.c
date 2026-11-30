/* Stable, bounded VST chunk: explicit bytes, CRC32 and base64; never struct dumps. */
#include "tracker.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LEGACY_STEPS 64
#define RAW_V2 (3 + 5 + TB_TRACKS * (8 + LEGACY_STEPS * 10) + 4)
#define RAW_V3 (3 + 5 + TB_TRACKS * (8 + LEGACY_STEPS * 11) + 4)
#define RAW_V4 RAW_V3
#define B64_SIZE(n) ((((n) + 2) / 3) * 4)
static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static const char HEX[] = "0123456789abcdef";

static uint32_t crc32(const uint8_t *p, size_t n) {
    static const uint32_t table[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
    };
    uint32_t c = 0xffffffffu;
    for (size_t i = 0; i < n; ++i) {
        c ^= p[i];
        c = (c >> 4) ^ table[c & 15];
        c = (c >> 4) ^ table[c & 15];
    }
    return ~c;
}
static int un64(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static size_t save_pattern(const TbPattern *p, char *out, size_t cap) {
    if (!p || !out || cap < 4 + B64_SIZE(RAW_V4) + 1) return 0;
    int version = 3;
    for (int t = 0; t < TB_TRACKS; ++t) for (int i = 0; i < LEGACY_STEPS; ++i) {
        const TbStep *s = &p->track[t].step[i];
        if (s->key_anchor) version = 10;
        else if ((s->roll_length || s->roll_end_velocity) && version < 7) version = 7;
        else if (s->timing_set && version < 4) version = 4;
    }
    uint8_t *raw = malloc(RAW_V4);
    if (!raw) return 0;
    size_t k = 0;
    raw[k++] = 'T'; raw[k++] = 'B'; raw[k++] = (uint8_t)version;
    raw[k++] = p->selected_track; raw[k++] = p->selected_step; raw[k++] = p->page;
    raw[k++] = p->follow; raw[k++] = p->audition;
    for (int t = 0; t < TB_TRACKS; ++t) {
        const TbTrack *tr = &p->track[t];
        raw[k++] = tr->channel; raw[k++] = tr->muted; raw[k++] = tr->length; raw[k++] = tr->division;
        /* Keep TB3 readable by older versions, which stored this per track. */
        raw[k++] = p->advance; raw[k++] = tr->default_velocity; raw[k++] = tr->default_gate; raw[k++] = tr->bend_range;
        for (int i = 0; i < LEGACY_STEPS; ++i) {
            const TbStep *s = &tr->step[i];
            unsigned bend = (unsigned)(s->bend + 200);
            if (s->timing < -50 || s->timing > 50 || s->timing_set > 1 ||
                (!s->timing_set && s->timing) || s->roll_length > TB_ROLL_MAX_STEPS ||
                s->roll_end_velocity > 127 || (!s->roll_length && s->roll_end_velocity) || s->key_anchor > 12) { free(raw); return 0; }
            raw[k++] = s->note == TB_REST ? 0 : s->note == TB_NOTE_OFF ? 1 : (uint8_t)(s->note + 2);
            raw[k++] = s->velocity; raw[k++] = s->gate;
            raw[k++] = (uint8_t)bend;
            raw[k++] = version >= 4 ? (uint8_t)((bend >> 8) | ((unsigned)(s->timing + 50) << 1)) : (uint8_t)(bend >> 8);
            unsigned flags = version >= 4 ? (unsigned)(s->bend_set | (s->timing_set << 1)) : s->bend_set;
            if (version == 7 || version == 10) flags |= (unsigned)(s->roll_length & 63u) << 2;
            raw[k++] = (uint8_t)flags;
            raw[k++] = (uint8_t)(s->hits | (version >= 7 ? (s->roll_length & 64u) >> 2 : 0) |
                                 (version == 10 ? (s->key_anchor & 7u) << 5 : 0));
            raw[k++] = (uint8_t)(s->rate | (version >= 7 ? (s->roll_end_velocity & 31u) << 3 : 0));
            raw[k++] = (uint8_t)(s->period | (version >= 7 ? (s->roll_end_velocity >> 5) << 5 : 0));
            raw[k++] = (uint8_t)(s->offset | (version == 10 ? (s->key_anchor & 8u) << 2 : 0));
            raw[k++] = s->cycles;
        }
    }
    uint32_t crc = crc32(raw, k);
    for (int i = 0; i < 4; ++i) raw[k++] = (uint8_t)(crc >> (i * 8));
    if (k != RAW_V4) { free(raw); return 0; }
    memcpy(out, version == 10 ? "TBA:" : version == 7 ? "TB7:" : version >= 4 ? "TB4:" : "TB3:", 4); size_t n = 4;
    for (size_t i = 0; i < k; i += 3) {
        uint32_t v = (uint32_t)raw[i] << 16;
        if (i + 1 < k) v |= (uint32_t)raw[i + 1] << 8;
        if (i + 2 < k) v |= raw[i + 2];
        out[n++] = B64[(v >> 18) & 63]; out[n++] = B64[(v >> 12) & 63];
        out[n++] = i + 1 < k ? B64[(v >> 6) & 63] : '=';
        out[n++] = i + 2 < k ? B64[v & 63] : '=';
    }
    out[n] = 0;
    free(raw);
    return n;
}

static int load_pattern(TbPattern *result, const char *text) {
    if (!result || !text) return 0;
    int version = !strncmp(text, "TB2:", 4) ? 2 : !strncmp(text, "TB3:", 4) ? 3 :
                  !strncmp(text, "TB4:", 4) ? 4 : !strncmp(text, "TB7:", 4) ? 7 :
                  !strncmp(text, "TBA:", 4) ? 10 : 0;
    size_t raw_size = version == 2 ? RAW_V2 : RAW_V4;
    size_t b64_size = B64_SIZE(raw_size);
    if (!version || strlen(text) != 4 + b64_size) return 0;
    uint8_t *raw = malloc(RAW_V4);
    TbPattern *next = calloc(1, sizeof *next);
    if (!raw || !next) { free(raw); free(next); return 0; }
    size_t count = 0;
    for (size_t i = 0; i < b64_size; i += 4) {
        const char *p = text + 4 + i;
        int a = un64(p[0]), b = un64(p[1]);
        int c = p[2] == '=' ? 0 : un64(p[2]), d = p[3] == '=' ? 0 : un64(p[3]);
        int final = i + 4 == b64_size;
        if (a < 0 || b < 0 || c < 0 || d < 0 || (!final && (p[2] == '=' || p[3] == '=')) ||
            (p[2] == '=' && p[3] != '=')) { free(raw); free(next); return 0; }
        uint32_t v = ((uint32_t)a << 18) | ((uint32_t)b << 12) | ((uint32_t)c << 6) | (uint32_t)d;
        if (count >= raw_size) { free(raw); free(next); return 0; }
        raw[count++] = (uint8_t)(v >> 16);
        if (p[2] != '=') { if (count >= raw_size) { free(raw); free(next); return 0; } raw[count++] = (uint8_t)(v >> 8); }
        if (p[3] != '=') { if (count >= raw_size) { free(raw); free(next); return 0; } raw[count++] = (uint8_t)v; }
    }
    if (count != raw_size || raw[0] != 'T' || raw[1] != 'B' || raw[2] != version) { free(raw); free(next); return 0; }
    uint32_t saved = 0;
    for (int i = 0; i < 4; ++i) saved |= (uint32_t)raw[raw_size - 4 + i] << (i * 8);
    if (saved != crc32(raw, raw_size - 4)) { free(raw); free(next); return 0; }
    tb_pattern_init(next); size_t k = 3;
    next->selected_track = raw[k++]; next->selected_step = raw[k++]; next->page = raw[k++];
    next->follow = raw[k++]; next->audition = raw[k++];
    if (next->selected_track >= TB_TRACKS || next->selected_step >= LEGACY_STEPS || next->page >= LEGACY_STEPS / TB_PAGE_ROWS ||
        next->follow > 1 || next->audition > 1) { free(raw); free(next); return 0; }
    for (int t = 0; t < TB_TRACKS; ++t) {
        TbTrack *tr = &next->track[t];
        tr->channel = raw[k++]; tr->muted = raw[k++]; tr->length = raw[k++]; tr->division = raw[k++];
        uint8_t old_advance = raw[k++];
        if (t == next->selected_track) next->advance = old_advance;
        tr->default_velocity = raw[k++]; tr->default_gate = raw[k++]; tr->bend_range = raw[k++];
        /* Older pattern versions have no per-track velocity override. */
        tr->velocity_scale = 100; tr->velocity_fixed = 100;
        if (tr->channel > 15 || tr->muted > 1 || tr->length < 1 || tr->length > LEGACY_STEPS || tr->division >= TB_DIVISIONS ||
            old_advance > 16 || !tr->default_velocity || tr->default_velocity > 127 || !tr->default_gate ||
            tr->default_gate > 200 || !tr->bend_range || tr->bend_range > 24) { free(raw); free(next); return 0; }
        if (tr->default_gate > TB_GATE_MAX_CODE) tr->default_gate = (uint8_t)tb_gate_pct_to_code(tr->default_gate);
        for (int i = 0; i < LEGACY_STEPS; ++i) {
            TbStep *s = &tr->step[i]; unsigned code = raw[k++];
            s->note = code == 0 ? TB_REST : code == 1 ? TB_NOTE_OFF : (int16_t)(code - 2);
            s->velocity = raw[k++]; s->gate = raw[k++];
            unsigned bend = raw[k++], packed = raw[k++], flags = raw[k++];
            bend |= (version >= 4 ? packed & 1u : packed) << 8;
            s->bend = (int16_t)((int)bend - 200);
            if (version >= 4) {
                unsigned timing = packed >> 1;
                if (timing > 100 || (version != 7 && version != 10 && (flags & ~3u))) { free(raw); free(next); return 0; }
                s->timing = (int8_t)((int)timing - 50);
                s->timing_set = (uint8_t)((flags >> 1) & 1u);
                s->bend_set = (uint8_t)(flags & 1u);
            } else s->bend_set = (uint8_t)flags;
            unsigned hits = raw[k++], rate = raw[k++], period = raw[k++], offset = raw[k++];
            if (version == 7 || version == 10) {
                if ((period & 0x80u) || (version == 7 && ((hits & 0xe0u) || (offset & 0xe0u))) ||
                    (version == 10 && (offset & 0xc0u))) { free(raw); free(next); return 0; }
                s->roll_length = (uint8_t)((flags >> 2) | ((hits & 0x10u) << 2));
                s->roll_end_velocity = (uint8_t)((rate >> 3) | ((period & 0x60u)));
                if (version == 10) s->key_anchor = (uint8_t)((hits >> 5) | ((offset >> 2) & 8u));
                hits &= 0x0fu; rate &= 0x07u; period &= 0x1fu;
                offset &= 0x1fu;
            }
            s->hits = (uint8_t)hits; s->rate = (uint8_t)rate; s->period = (uint8_t)period; s->offset = (uint8_t)offset;
            s->cycles = version >= 3 ? raw[k++] : 0;
            if (code > 129 || s->velocity > 127 || s->gate > 200 || bend > 400 || s->bend_set > 1 ||
                (!s->bend_set && s->bend != 0) || (!s->timing_set && s->timing != 0) ||
                s->hits > 8 || s->rate >= TB_RATES || s->roll_length > TB_ROLL_MAX_STEPS || s->key_anchor > 12 ||
                (!s->roll_length && s->roll_end_velocity) ||
                s->period > 16 || (s->cycles & ~0x1f) || (!(s->cycles & 0x10) && s->cycles) ||
                (!s->period && s->cycles) ||
                (s->period == 0 ? s->offset != 0 : (s->offset < 1 || s->offset > s->period))) { free(raw); free(next); return 0; }
            if (s->gate > TB_GATE_MAX_CODE) s->gate = (uint8_t)tb_gate_pct_to_code(s->gate);
        }
    }
    int ok = (k == raw_size - 4);
    if (ok) *result = *next;
    free(raw);
    free(next);
    return ok;
}

/* Embedded patterns retain their own version and checksum. TB7 adds roll
 * duration and velocity; TB8 is a bank with rolls. TB9 adds the shared scale
 * and root and input scaling in unused bits of the first two scale pairs.
 * TBA is an anchored pattern; TBB is a bank with anchored notes. TBC adds
 * three bytes of non-destructive velocity settings for every track and slot. */
#define PATTERN_TEXT_SIZE (4 + B64_SIZE(RAW_V4))
#define BANK_HEADER_SIZE 8
#define BANK_ROUTE_TEXT_SIZE (TB_PATTERNS * TB_TRACKS * 16)
#define BANK_TEXT_SIZE (BANK_HEADER_SIZE + TB_PATTERNS * PATTERN_TEXT_SIZE + BANK_ROUTE_TEXT_SIZE + 8)
#define BANK_EXTRA_TEXT_SIZE (2 + TB_PATTERNS * TB_TRACKS * 4)
#define BANK_VELOCITY_TEXT_SIZE (TB_PATTERNS * TB_TRACKS * 6)
#define BANK_LAUNCH_TEXT_SIZE 8

static size_t save_legacy(const TbEngine *e, char *out, size_t cap, int force_bank) {
    if (!e || !out) return 0;
    int has_route = 0, has_music = e->pattern.swing != 50, has_roll = 0, has_anchors = 0;
    int has_global = e->pattern.global_key_initialized || e->pattern.input_scale, has_velocity = 0;
    uint8_t extra4[4] = {0, 0, 1, 1};
    int has_launch = (e->ext_hooks && e->ext_hooks->save_extra)
        ? e->ext_hooks->save_extra(e, extra4) : 0;
    if (has_launch < 0) return 0;
    if (e->pattern.global_key > 1 || e->pattern.global_key_initialized > 1 ||
        e->pattern.input_scale > 1 ||
        e->pattern.global_scale >= TB_SCALES || e->pattern.global_root >= 12 || e->pattern.global_origin >= 12 ||
        (e->pattern.global_key && !e->pattern.global_key_initialized) ||
        (!e->pattern.global_key_initialized && (e->pattern.global_scale || e->pattern.global_root || e->pattern.global_origin))) return 0;
    for (int i = 0; i < TB_PATTERNS; ++i) {
        const TbPattern *p = i == e->active_slot ? &e->pattern : &e->slots[i];
        for (int t = 0; t < TB_TRACKS; ++t) {
            const TbTrack *tr = &p->track[t];
            if (tr->velocity_mode > 2 || !tr->velocity_scale || tr->velocity_scale > 200 ||
                !tr->velocity_fixed || tr->velocity_fixed > 127) return 0;
            if (tr->velocity_mode || tr->velocity_scale != 100 || tr->velocity_fixed != 100) has_velocity = 1;
            if (p->track[t].destination) has_route = 1;
            if (p->track[t].scale || p->track[t].root) has_music = 1;
            for (int step = 0; step < LEGACY_STEPS; ++step) {
                if (p->track[t].step[step].roll_length || p->track[t].step[step].roll_end_velocity) has_roll = 1;
                if (p->track[t].step[step].key_anchor) has_anchors = 1;
            }
        }
    }
    if (e->pattern.swing < 50 || e->pattern.swing > 75) return 0;
    if (!force_bank && e->active_slot == 0 && e->slot_used == 1 && !has_route && !has_music && !has_global && !has_velocity && !has_launch)
        return save_pattern(&e->pattern, out, cap);
    int velocity_section = has_velocity || has_launch;
    int extras = has_music || has_roll || has_global || has_anchors || velocity_section;
    size_t needed = BANK_TEXT_SIZE + (extras ? BANK_EXTRA_TEXT_SIZE : 0) +
                    (velocity_section ? BANK_VELOCITY_TEXT_SIZE : 0) + (has_launch ? BANK_LAUNCH_TEXT_SIZE : 0);
    if (cap < needed + 1 || e->active_slot >= TB_PATTERNS ||
        !(e->slot_used & (1u << e->active_slot))) return 0;
    memcpy(out, has_launch ? "TBD:" : has_velocity ? "TBC:" : has_anchors ? "TBB:" : has_global ? "TB9:" : has_roll ? "TB8:" : has_music ? "TB6:" : "TB5:", 4);
    out[4] = (char)('0' + e->active_slot);
    out[5] = HEX[e->slot_used >> 4]; out[6] = HEX[e->slot_used & 15]; out[7] = ':';
    size_t n = BANK_HEADER_SIZE;
    TbPattern *slot_buf = malloc(sizeof *slot_buf);
    if (!slot_buf) return 0;
    for (int i = 0; i < TB_PATTERNS; ++i) {
        *slot_buf = i == e->active_slot ? e->pattern : e->slots[i];
        slot_buf->advance = e->pattern.advance; slot_buf->follow = e->pattern.follow; slot_buf->audition = e->pattern.audition;
        if (save_pattern(slot_buf, out + n, cap - n) != PATTERN_TEXT_SIZE) { free(slot_buf); return 0; }
        n += PATTERN_TEXT_SIZE;
    }
    free(slot_buf);
    for (int i = 0; i < TB_PATTERNS; ++i) {
        const TbPattern *slot = i == e->active_slot ? &e->pattern : &e->slots[i];
        for (int t = 0; t < TB_TRACKS; ++t) {
            uint64_t id = slot->track[t].destination;
            for (int digit = 15; digit >= 0; --digit) out[n++] = HEX[(id >> (digit * 4)) & 15];
        }
    }
    if (extras) {
        out[n++] = HEX[e->pattern.swing >> 4]; out[n++] = HEX[e->pattern.swing & 15];
        for (int i = 0; i < TB_PATTERNS; ++i) {
            const TbPattern *slot = i == e->active_slot ? &e->pattern : &e->slots[i];
            for (int t = 0; t < TB_TRACKS; ++t) {
                unsigned scale = slot->track[t].scale, root = slot->track[t].root;
                if (scale >= TB_SCALES || root >= 12) return 0;
                if ((has_global || has_anchors) && i == 0 && t == 0) {
                    scale |= (unsigned)e->pattern.global_scale << 3;
                    scale |= (unsigned)e->pattern.global_key << 6;
                    scale |= (unsigned)e->pattern.global_key_initialized << 7;
                    root |= (unsigned)e->pattern.global_root << 4;
                }
                if ((has_global || has_anchors) && i == 0 && t == 1) {
                    scale |= (unsigned)e->pattern.input_scale << 7;
                    root |= (unsigned)e->pattern.global_origin << 4;
                }
                out[n++] = HEX[scale >> 4]; out[n++] = HEX[scale & 15];
                out[n++] = HEX[root >> 4]; out[n++] = HEX[root & 15];
            }
        }
    }
    if (velocity_section) {
        for (int i = 0; i < TB_PATTERNS; ++i) {
            const TbPattern *slot = i == e->active_slot ? &e->pattern : &e->slots[i];
            for (int t = 0; t < TB_TRACKS; ++t) {
                const TbTrack *tr = &slot->track[t];
                unsigned values[3] = {tr->velocity_mode, tr->velocity_scale, tr->velocity_fixed};
                for (int j = 0; j < 3; ++j) { out[n++] = HEX[values[j] >> 4]; out[n++] = HEX[values[j] & 15]; }
            }
        }
    }
    if (has_launch) {
        for (int i = 0; i < 4; ++i) { out[n++] = HEX[extra4[i] >> 4]; out[n++] = HEX[extra4[i] & 15]; }
    }
    uint32_t crc = crc32((const uint8_t *)out, n);
    for (int i = 7; i >= 0; --i) out[n++] = HEX[(crc >> (i * 4)) & 15];
    out[n] = 0;
    return n;
}

static int step_is_blank(const TbStep *s) {
    return s->note == TB_REST && !s->velocity && !s->gate && !s->bend_set && !s->bend &&
           !s->timing_set && !s->timing && !s->hits && !s->rate && !s->period &&
           !s->offset && !s->cycles && !s->roll_length && !s->roll_end_velocity && !s->key_anchor;
}

static int needs_128_steps(const TbEngine *e) {
    for (int i = 0; i < TB_PATTERNS; ++i) {
        const TbPattern *p = (i == e->active_slot) ? &e->pattern : &e->slots[i];
        if (p->selected_step >= LEGACY_STEPS || p->page >= LEGACY_STEPS / TB_PAGE_ROWS) return 1;
        for (int t = 0; t < TB_TRACKS; ++t) {
            const TbTrack *tr = &p->track[t];
            if (tr->length > LEGACY_STEPS) return 1;
            for (int st = LEGACY_STEPS; st < TB_STEPS; ++st) {
                if (!step_is_blank(&tr->step[st])) return 1;
            }
        }
    }
    return 0;
}

/* Sparse 128-step bank format ("TBF:<base64>"): emits only used slots and
 * non-blank steps via a 16-byte bitmap per track, with trailing CRC32. */
static size_t save_tbf(const TbEngine *e, char *out, size_t cap) {
    if (!e || !out || cap < 24 || e->active_slot >= TB_PATTERNS ||
        !(e->slot_used & (1u << e->active_slot))) return 0;
    if (e->pattern.swing < 50 || e->pattern.swing > 75 ||
        e->pattern.global_key > 1 || e->pattern.global_key_initialized > 1 ||
        e->pattern.input_scale > 1 || e->pattern.global_scale >= TB_SCALES ||
        e->pattern.global_root >= 12 || e->pattern.global_origin >= 12 ||
        (e->pattern.global_key && !e->pattern.global_key_initialized) ||
        (!e->pattern.global_key_initialized && (e->pattern.global_scale || e->pattern.global_root || e->pattern.global_origin)))
        return 0;
    uint8_t extra4[4] = {0, 0, 1, 1};
    int has_launch = (e->ext_hooks && e->ext_hooks->save_extra)
        ? e->ext_hooks->save_extra(e, extra4) : 0;
    if (has_launch < 0) return 0;

    size_t max_raw = ((cap - 5) / 4) * 3;
    uint8_t *raw = malloc(max_raw);
    if (!raw) return 0;
    size_t k = 0;
    if (max_raw < 18) { free(raw); return 0; }
    raw[k++] = 'T'; raw[k++] = 'B'; raw[k++] = 15;
    raw[k++] = e->active_slot;
    raw[k++] = e->slot_used;
    raw[k++] = e->pattern.swing;
    raw[k++] = (uint8_t)((e->pattern.global_key & 1u) |
                         ((e->pattern.global_key_initialized & 1u) << 1) |
                         ((e->pattern.input_scale & 1u) << 2) |
                         ((e->pattern.global_scale & 7u) << 3));
    raw[k++] = (uint8_t)((e->pattern.global_root & 0x0fu) |
                         ((e->pattern.global_origin & 0x0fu) << 4));
    raw[k++] = (uint8_t)(has_launch ? 1 : 0);
    if (has_launch) {
        for (int i = 0; i < 4; ++i) raw[k++] = extra4[i];
    }

    for (int sl = 0; sl < TB_PATTERNS; ++sl) {
        if (!(e->slot_used & (1u << sl))) continue;
        const TbPattern *p = (sl == e->active_slot) ? &e->pattern : &e->slots[sl];
        if (k + 6 > max_raw - 4) { free(raw); return 0; }
        raw[k++] = p->selected_track; raw[k++] = p->selected_step; raw[k++] = p->page;
        raw[k++] = e->pattern.advance; raw[k++] = e->pattern.follow; raw[k++] = e->pattern.audition;
        for (int t = 0; t < TB_TRACKS; ++t) {
            const TbTrack *tr = &p->track[t];
            if (tr->channel > 15 || tr->muted > 1 || tr->length < 1 || tr->length > TB_STEPS ||
                tr->division >= TB_DIVISIONS || !tr->default_velocity || tr->default_velocity > 127 ||
                !tr->default_gate || tr->default_gate > 200 || !tr->bend_range || tr->bend_range > 24 ||
                tr->scale >= TB_SCALES || tr->root >= 12 || tr->velocity_mode > 2 ||
                !tr->velocity_scale || tr->velocity_scale > 200 || !tr->velocity_fixed || tr->velocity_fixed > 127) {
                free(raw); return 0;
            }
            if (k + 12 + 8 + 16 > max_raw - 4) { free(raw); return 0; }
            raw[k++] = tr->channel; raw[k++] = tr->muted; raw[k++] = tr->length; raw[k++] = tr->division;
            raw[k++] = tr->default_velocity; raw[k++] = tr->default_gate; raw[k++] = tr->bend_range;
            raw[k++] = tr->scale; raw[k++] = tr->root;
            raw[k++] = tr->velocity_mode; raw[k++] = tr->velocity_scale; raw[k++] = tr->velocity_fixed;
            uint64_t dest = tr->destination;
            for (int b = 0; b < 8; ++b) raw[k++] = (uint8_t)(dest >> (b * 8));
            uint8_t *bm = &raw[k];
            memset(bm, 0, 16);
            k += 16;
            for (int st = 0; st < TB_STEPS; ++st) {
                const TbStep *s = &tr->step[st];
                if (step_is_blank(s)) continue;
                bm[st >> 3] |= (uint8_t)(1u << (st & 7));
                if (k + 11 > max_raw - 4) { free(raw); return 0; }
                unsigned bend = (unsigned)(s->bend + 200);
                if (s->timing < -50 || s->timing > 50 || s->timing_set > 1 ||
                    (!s->timing_set && s->timing) || s->roll_length > TB_ROLL_MAX_STEPS ||
                    s->roll_end_velocity > 127 || (!s->roll_length && s->roll_end_velocity) || s->key_anchor > 12) {
                    free(raw); return 0;
                }
                raw[k++] = s->note == TB_REST ? 0 : s->note == TB_NOTE_OFF ? 1 : (uint8_t)(s->note + 2);
                raw[k++] = s->velocity; raw[k++] = s->gate;
                raw[k++] = (uint8_t)bend;
                raw[k++] = (uint8_t)((bend >> 8) | ((unsigned)(s->timing + 50) << 1));
                unsigned flags = (unsigned)(s->bend_set | (s->timing_set << 1) | ((s->roll_length & 63u) << 2));
                raw[k++] = (uint8_t)flags;
                raw[k++] = (uint8_t)(s->hits | ((s->roll_length & 64u) >> 2) | ((s->key_anchor & 7u) << 5));
                raw[k++] = (uint8_t)(s->rate | ((s->roll_end_velocity & 31u) << 3));
                raw[k++] = (uint8_t)(s->period | ((s->roll_end_velocity >> 5) << 5));
                raw[k++] = (uint8_t)(s->offset | ((s->key_anchor & 8u) << 2));
                raw[k++] = s->cycles;
            }
        }
    }
    if (k + 4 > max_raw) { free(raw); return 0; }
    uint32_t crc = crc32(raw, k);
    for (int i = 0; i < 4; ++i) raw[k++] = (uint8_t)(crc >> (i * 8));
    size_t b64_len = B64_SIZE(k);
    if (4 + b64_len + 1 > cap) { free(raw); return 0; }
    memcpy(out, "TBF:", 4);
    size_t n = 4;
    for (size_t i = 0; i < k; i += 3) {
        uint32_t v = (uint32_t)raw[i] << 16;
        if (i + 1 < k) v |= (uint32_t)raw[i + 1] << 8;
        if (i + 2 < k) v |= raw[i + 2];
        out[n++] = B64[(v >> 18) & 63]; out[n++] = B64[(v >> 12) & 63];
        out[n++] = i + 1 < k ? B64[(v >> 6) & 63] : '=';
        out[n++] = i + 2 < k ? B64[v & 63] : '=';
    }
    out[n] = '\0';
    free(raw);
    return n;
}

static int load_tbf(TbEngine *e, const char *text, size_t text_len) {
    if (!e || !text || text_len < 16 || strncmp(text, "TBF:", 4) != 0) return 0;
    size_t b64_len = text_len - 4;
    if (b64_len % 4 != 0) return 0;
    size_t raw_cap = (b64_len / 4) * 3;
    uint8_t *raw = malloc(raw_cap);
    TbPattern *patterns = calloc(TB_PATTERNS, sizeof *patterns);
    if (!raw || !patterns) { free(raw); free(patterns); return 0; }
    size_t raw_len = 0;
    for (size_t i = 0; i < b64_len; i += 4) {
        const char *p = text + 4 + i;
        int a = un64(p[0]), b = un64(p[1]);
        int c = p[2] == '=' ? -2 : un64(p[2]);
        int d = p[3] == '=' ? -2 : un64(p[3]);
        if (a < 0 || b < 0 || c == -1 || d == -1 || (c == -2 && d != -2) ||
            ((c == -2 || d == -2) && i + 4 != b64_len)) { free(raw); free(patterns); return 0; }
        uint32_t v = ((uint32_t)a << 18) | ((uint32_t)b << 12) |
                     ((uint32_t)(c < 0 ? 0 : c) << 6) | (uint32_t)(d < 0 ? 0 : d);
        raw[raw_len++] = (uint8_t)(v >> 16);
        if (c >= 0) raw[raw_len++] = (uint8_t)(v >> 8);
        if (d >= 0) raw[raw_len++] = (uint8_t)v;
    }
    if (raw_len < 13 || raw[0] != 'T' || raw[1] != 'B' || raw[2] != 15) { free(raw); free(patterns); return 0; }
    uint32_t want = 0;
    for (int i = 0; i < 4; ++i) want |= (uint32_t)raw[raw_len - 4 + i] << (i * 8);
    if (want != crc32(raw, raw_len - 4)) { free(raw); free(patterns); return 0; }

    size_t end = raw_len - 4, k = 3;
    int active = raw[k++], used = raw[k++], swing = raw[k++];
    uint8_t gf = raw[k++], gr = raw[k++], has_launch = raw[k++];
    uint8_t extra4[4] = {0, 0, 1, 1};
    if (has_launch) {
        if (k + 4 > end) { free(raw); free(patterns); return 0; }
        for (int i = 0; i < 4; ++i) extra4[i] = raw[k++];
        if (extra4[0] > 2 || extra4[1] > 3 || extra4[2] < 1 || extra4[3] >= TB_PATTERNS) { free(raw); free(patterns); return 0; }
    }
    int global_key = gf & 1, global_init = (gf >> 1) & 1, input_scale = (gf >> 2) & 1, global_scale = (gf >> 3) & 7;
    int global_root = gr & 15, global_origin = (gr >> 4) & 15;
    if (active >= TB_PATTERNS || !(used & (1 << active)) || swing < 50 || swing > 75 ||
        global_scale >= TB_SCALES || global_root >= 12 || global_origin >= 12 ||
        (global_key && !global_init) || (!global_init && (global_scale || global_root || global_origin))) {
        free(raw); free(patterns); return 0;
    }

    for (int sl = 0; sl < TB_PATTERNS; ++sl) {
        tb_pattern_init(&patterns[sl]);
        patterns[sl].swing = (uint8_t)swing;
        patterns[sl].global_key = (uint8_t)global_key;
        patterns[sl].global_key_initialized = (uint8_t)global_init;
        patterns[sl].global_scale = (uint8_t)global_scale;
        patterns[sl].global_root = (uint8_t)global_root;
        patterns[sl].global_origin = (uint8_t)global_origin;
        patterns[sl].input_scale = (uint8_t)input_scale;
        if (!(used & (1 << sl))) continue;
        if (k + 6 > end) { free(raw); free(patterns); return 0; }
        TbPattern *p = &patterns[sl];
        p->selected_track = raw[k++]; p->selected_step = raw[k++]; p->page = raw[k++];
        p->advance = raw[k++]; p->follow = raw[k++]; p->audition = raw[k++];
        if (p->selected_track >= TB_TRACKS || p->selected_step >= TB_STEPS ||
            p->page >= TB_STEPS / TB_PAGE_ROWS || p->advance > 16 || p->follow > 1 || p->audition > 1) {
            free(raw); free(patterns); return 0;
        }
        for (int t = 0; t < TB_TRACKS; ++t) {
            if (k + 12 + 8 + 16 > end) { free(raw); free(patterns); return 0; }
            TbTrack *tr = &p->track[t];
            tr->channel = raw[k++]; tr->muted = raw[k++]; tr->length = raw[k++]; tr->division = raw[k++];
            tr->default_velocity = raw[k++]; tr->default_gate = raw[k++]; tr->bend_range = raw[k++];
            tr->scale = raw[k++]; tr->root = raw[k++];
            tr->velocity_mode = raw[k++]; tr->velocity_scale = raw[k++]; tr->velocity_fixed = raw[k++];
            uint64_t dest = 0;
            for (int b = 0; b < 8; ++b) dest |= (uint64_t)raw[k++] << (b * 8);
            tr->destination = dest;
            if (tr->channel > 15 || tr->muted > 1 || tr->length < 1 || tr->length > TB_STEPS ||
                tr->division >= TB_DIVISIONS || !tr->default_velocity || tr->default_velocity > 127 ||
                !tr->default_gate || tr->default_gate > 200 || !tr->bend_range || tr->bend_range > 24 ||
                tr->scale >= TB_SCALES || tr->root >= 12 || tr->velocity_mode > 2 ||
                !tr->velocity_scale || tr->velocity_scale > 200 || !tr->velocity_fixed || tr->velocity_fixed > 127) {
                free(raw); free(patterns); return 0;
            }
            if (tr->default_gate > TB_GATE_MAX_CODE) tr->default_gate = (uint8_t)tb_gate_pct_to_code(tr->default_gate);
            const uint8_t *bm = &raw[k];
            k += 16;
            for (int st = 0; st < TB_STEPS; ++st) {
                if (!(bm[st >> 3] & (1u << (st & 7)))) continue;
                if (k + 11 > end) { free(raw); free(patterns); return 0; }
                TbStep *s = &tr->step[st];
                unsigned code = raw[k++];
                s->note = code == 0 ? TB_REST : code == 1 ? TB_NOTE_OFF : (int16_t)(code - 2);
                s->velocity = raw[k++]; s->gate = raw[k++];
                unsigned bend = raw[k++], packed = raw[k++], flags = raw[k++];
                bend |= (packed & 1u) << 8;
                s->bend = (int16_t)((int)bend - 200);
                unsigned timing = packed >> 1;
                if (timing > 100) { free(raw); free(patterns); return 0; }
                s->timing = (int8_t)((int)timing - 50);
                s->timing_set = (uint8_t)((flags >> 1) & 1u);
                s->bend_set = (uint8_t)(flags & 1u);
                unsigned hits = raw[k++], rate = raw[k++], period = raw[k++], offset = raw[k++];
                if ((period & 0x80u) || (offset & 0xc0u)) { free(raw); free(patterns); return 0; }
                s->roll_length = (uint8_t)((flags >> 2) | ((hits & 0x10u) << 2));
                s->roll_end_velocity = (uint8_t)((rate >> 3) | ((period & 0x60u)));
                s->key_anchor = (uint8_t)((hits >> 5) | ((offset >> 2) & 8u));
                s->hits = (uint8_t)(hits & 0x0fu); s->rate = (uint8_t)(rate & 0x07u);
                s->period = (uint8_t)(period & 0x1fu); s->offset = (uint8_t)(offset & 0x1fu);
                s->cycles = raw[k++];
                if (code > 129 || s->velocity > 127 || s->gate > 200 || bend > 400 || s->bend_set > 1 ||
                    (!s->bend_set && s->bend != 0) || (!s->timing_set && s->timing != 0) ||
                    s->hits > 8 || s->rate >= TB_RATES || s->roll_length > TB_ROLL_MAX_STEPS || s->key_anchor > 12 ||
                    (!s->roll_length && s->roll_end_velocity) || s->period > 16 ||
                    (s->cycles & ~0x1f) || (!(s->cycles & 0x10) && s->cycles) || (!s->period && s->cycles) ||
                    (s->period == 0 ? s->offset != 0 : (s->offset < 1 || s->offset > s->period))) {
                    free(raw); free(patterns); return 0;
                }
                if (s->gate > TB_GATE_MAX_CODE) s->gate = (uint8_t)tb_gate_pct_to_code(s->gate);
            }
        }
    }
    if (k != end) { free(raw); free(patterns); return 0; }
    tb_stop(e);
    memcpy(e->slots, patterns, sizeof(TbPattern) * TB_PATTERNS);
    e->pattern = patterns[active]; e->active_slot = (uint8_t)active; e->slot_used = (uint8_t)used;
    e->suspended = 1;
    e->undo_head = e->undo_count = e->redo_head = e->redo_count = 0;
    e->have_step = e->have_track = e->have_pattern = e->copied_range_count = 0;
    if (e->ext_hooks && e->ext_hooks->on_load_legacy)
        e->ext_hooks->on_load_legacy(e, has_launch != 0, extra4);
    free(raw);
    free(patterns);
    return 1;
}

size_t tb_save(const TbEngine *e, char *out, size_t cap) {
    if (!e || !out) return 0;
    if (needs_128_steps(e)) return save_tbf(e, out, cap);
    if (e->ext_hooks && e->ext_hooks->save_ext) {
        size_t ext_len = e->ext_hooks->save_ext(e, out, cap, save_legacy);
        if (ext_len > 0) return ext_len;
    }
    return save_legacy(e, out, cap, 0);
}

static int unhex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static int load_legacy(TbEngine *e, const char *text, size_t text_len) {
    if (!e || !text) return 0;
    TbPattern *patterns = calloc(TB_PATTERNS, sizeof *patterns);
    if (!patterns) return 0;
    int active = 0, used = 1;
    int launch_mode = 0, launch_bars = 0, launch_seed = 1, launch_target = 1;
    int version = !strncmp(text, "TB5:", 4) ? 5 : !strncmp(text, "TB6:", 4) ? 6 :
                  !strncmp(text, "TB8:", 4) ? 8 : !strncmp(text, "TB9:", 4) ? 9 :
                  !strncmp(text, "TBB:", 4) ? 11 : !strncmp(text, "TBC:", 4) ? 12 :
                  !strncmp(text, "TBD:", 4) ? 13 : 0;
    if (version) {
        size_t bank_size = BANK_TEXT_SIZE + (version >= 6 ? BANK_EXTRA_TEXT_SIZE : 0) +
                           (version >= 12 ? BANK_VELOCITY_TEXT_SIZE : 0) + (version == 13 ? BANK_LAUNCH_TEXT_SIZE : 0);
        if (text_len != bank_size || text[4] < '0' || text[4] >= '0' + TB_PATTERNS || text[7] != ':') { free(patterns); return 0; }
        active = text[4] - '0';
        int hi = unhex(text[5]), lo = unhex(text[6]);
        if (hi < 0 || lo < 0) { free(patterns); return 0; }
        used = hi * 16 + lo;
        if (!(used & (1 << active))) { free(patterns); return 0; }
        uint32_t saved = 0;
        for (size_t i = bank_size - 8; i < bank_size; ++i) {
            int v = unhex(text[i]); if (v < 0) { free(patterns); return 0; }
            saved = (saved << 4) | (uint32_t)v;
        }
        if (saved != crc32((const uint8_t *)text, bank_size - 8)) { free(patterns); return 0; }
        char *part = malloc(PATTERN_TEXT_SIZE + 1);
        if (!part) { free(patterns); return 0; }
        for (int i = 0; i < TB_PATTERNS; ++i) {
            memcpy(part, text + BANK_HEADER_SIZE + (size_t)i * PATTERN_TEXT_SIZE, PATTERN_TEXT_SIZE);
            part[PATTERN_TEXT_SIZE] = 0;
            if (!load_pattern(&patterns[i], part)) { free(part); free(patterns); return 0; }
        }
        free(part);
        size_t route = BANK_HEADER_SIZE + TB_PATTERNS * PATTERN_TEXT_SIZE;
        for (int i = 0; i < TB_PATTERNS; ++i) for (int t = 0; t < TB_TRACKS; ++t) {
            uint64_t id = 0;
            for (int digit = 0; digit < 16; ++digit) {
                int v = unhex(text[route++]); if (v < 0) { free(patterns); return 0; }
                id = (id << 4) | (unsigned)v;
            }
            patterns[i].track[t].destination = id;
        }
        if (version >= 6) {
            int hi = unhex(text[route++]), lo = unhex(text[route++]);
            if (hi < 0 || lo < 0 || hi * 16 + lo < 50 || hi * 16 + lo > 75) { free(patterns); return 0; }
            int swing = hi * 16 + lo;
            int global_key = 0, global_scale = 0, global_root = 0, global_initialized = 0, global_origin = 0, input_scale = 0;
            for (int i = 0; i < TB_PATTERNS; ++i) {
                patterns[i].swing = (uint8_t)swing;
                for (int t = 0; t < TB_TRACKS; ++t) {
                    int a = unhex(text[route++]), b = unhex(text[route++]);
                    int c = unhex(text[route++]), d = unhex(text[route++]);
                    if (a < 0 || b < 0 || c < 0 || d < 0) { free(patterns); return 0; }
                    int scale = a * 16 + b, root = c * 16 + d;
                    if ((version == 9 || version >= 11) && i == 0 && t == 0) {
                        global_scale = (scale >> 3) & 7; global_key = (scale >> 6) & 1;
                        global_initialized = (scale >> 7) & 1; global_root = root >> 4;
                        scale &= 7; root &= 15;
                        if (global_scale >= TB_SCALES || global_root >= 12 || (global_key && !global_initialized) ||
                            (!global_initialized && (global_scale || global_root))) { free(patterns); return 0; }
                    } else if ((version == 9 || version >= 11) && i == 0 && t == 1) {
                        input_scale = (scale >> 7) & 1; scale &= 0x7f;
                        global_origin = root >> 4; root &= 15;
                        if (global_origin >= 12 || (!global_initialized && global_origin)) { free(patterns); return 0; }
                    }
                    if (scale >= TB_SCALES || root >= 12) { free(patterns); return 0; }
                    patterns[i].track[t].scale = (uint8_t)scale;
                    patterns[i].track[t].root = (uint8_t)root;
                }
            }
            for (int i = 0; i < TB_PATTERNS; ++i) {
                patterns[i].global_key = (uint8_t)global_key; patterns[i].global_scale = (uint8_t)global_scale;
                patterns[i].global_root = (uint8_t)global_root; patterns[i].global_key_initialized = (uint8_t)global_initialized;
                patterns[i].global_origin = (uint8_t)global_origin;
                patterns[i].input_scale = (uint8_t)input_scale;
            }
        }
        if (version >= 12) {
            for (int i = 0; i < TB_PATTERNS; ++i) for (int t = 0; t < TB_TRACKS; ++t) {
                int values[3];
                for (int j = 0; j < 3; ++j) {
                    int a = unhex(text[route++]), b = unhex(text[route++]);
                    if (a < 0 || b < 0) { free(patterns); return 0; }
                    values[j] = a * 16 + b;
                }
                if (values[0] > 2 || values[1] < 1 || values[1] > 200 || values[2] < 1 || values[2] > 127) { free(patterns); return 0; }
                TbTrack *tr = &patterns[i].track[t];
                tr->velocity_mode = (uint8_t)values[0];
                tr->velocity_scale = (uint8_t)values[1];
                tr->velocity_fixed = (uint8_t)values[2];
            }
        }
        if (version == 13) {
            int values[4];
            for (int i = 0; i < 4; ++i) {
                int a = unhex(text[route++]), b = unhex(text[route++]);
                if (a < 0 || b < 0) { free(patterns); return 0; }
                values[i] = a * 16 + b;
            }
            if (values[0] > 2 || values[1] > 3 || values[2] < 1 || values[3] >= TB_PATTERNS) { free(patterns); return 0; }
            launch_mode = values[0]; launch_bars = values[1]; launch_seed = values[2]; launch_target = values[3];
        }
    } else {
        if (strlen(text) != text_len || !load_pattern(&patterns[0], text)) { free(patterns); return 0; }
        for (int i = 1; i < TB_PATTERNS; ++i) tb_pattern_init(&patterns[i]);
    }
    /* Validate the entire bank before touching a live pattern. */
    tb_stop(e);
    memcpy(e->slots, patterns, sizeof(TbPattern) * TB_PATTERNS);
    e->pattern = patterns[active]; e->active_slot = (uint8_t)active; e->slot_used = (uint8_t)used;
    e->suspended = 1;
    e->undo_head = e->undo_count = e->redo_head = e->redo_count = 0;
    e->have_step = e->have_track = e->have_pattern = e->copied_range_count = 0;
    if (e->ext_hooks && e->ext_hooks->on_load_legacy) {
        uint8_t extra4[4] = {(uint8_t)launch_mode, (uint8_t)launch_bars, (uint8_t)launch_seed, (uint8_t)launch_target};
        e->ext_hooks->on_load_legacy(e, version == 13, extra4);
    }
    free(patterns);
    return 1;
}

int tb_load(TbEngine *e, const char *text) {
    if (!e || !text) return 0;
    size_t len = strlen(text);
    if (!strncmp(text, "TBF:", 4)) return load_tbf(e, text, len);
    if (e->ext_hooks && e->ext_hooks->load_ext) {
        int handled = e->ext_hooks->load_ext(e, text, len, load_legacy);
        if (handled >= 0) return handled;
    }
    if (!strncmp(text, "TBE:", 4)) {
        if (len < 9 || text[8] != ':') return 0;
        size_t legacy_len = 0;
        for (int i = 0; i < 4; ++i) {
            int v = unhex(text[4 + i]); if (v < 0) return 0;
            legacy_len = (legacy_len << 4) | (unsigned)v;
        }
        if (9 + legacy_len > len || legacy_len < 4) return 0;
        return load_legacy(e, text + 9, legacy_len);
    }
    return load_legacy(e, text, len);
}
