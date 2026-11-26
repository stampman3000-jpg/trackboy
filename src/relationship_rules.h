#ifndef TRACKERBOY_RELATIONSHIP_RULES_H
#define TRACKERBOY_RELATIONSHIP_RULES_H

#include <stddef.h>
#include <stdint.h>

#define TB_REL_RULES 16
#define TB_REL_TRACKS 8
#define TB_REL_RULE_BYTES 37
/* "R1:" + 16 fixed-width hex records + eight hex CRC characters + NUL. */
#define TB_REL_BANK_CAP (3 + TB_REL_RULES * TB_REL_RULE_BYTES * 2 + 8 + 1)

enum { TB_REL_NONE, TB_REL_GROOVE, TB_REL_BORROW, TB_REL_SWAP_DESTINATION,
       TB_REL_SWAP_PITCH, TB_REL_INTERVAL, TB_REL_CONTOUR };
enum { TB_REL_PLAYED, TB_REL_WRITTEN };
enum { TB_REL_STEPS, TB_REL_BEATS, TB_REL_BARS, TB_REL_SOURCE_LOOPS, TB_REL_TARGET_LOOPS,
       TB_REL_SOURCE_EVENTS, TB_REL_TARGET_EVENTS };
enum { TB_REL_APPLY_STEP, TB_REL_APPLY_BEAT, TB_REL_APPLY_BAR };
enum { TB_REL_SCALE, TB_REL_CHROMATIC };
enum { TB_REL_DEGREES, TB_REL_SEMITONES };
enum { TB_REL_HOLD, TB_REL_EVOLVE };
enum { TB_REL_FOLLOW, TB_REL_OPPOSE };

typedef struct {
    uint32_t seed;
    uint16_t every, duration, offset, variation_every, reach;
    int16_t interval;
    int8_t amount;
    uint8_t enabled, behaviour, source_track, target_track, source_mode;
    uint8_t clock_track, period_unit, duration_unit, offset_unit, variation_unit;
    uint8_t apply_boundary, direction, pitch_mode, interval_unit, chance;
    uint8_t note_low, note_high, variation_mode, contour_mode, reach_unit, match_mode;
} TbRelRule;

typedef struct { TbRelRule rule[TB_REL_RULES]; } TbRelBank;

void tb_rel_bank_init(TbRelBank *bank);
int tb_rel_rule_valid(const TbRelRule *rule);
int tb_rel_rule_equal(const TbRelRule *a, const TbRelRule *b);
int tb_rel_rule_needs_history(const TbRelRule *rule);
size_t tb_rel_bank_save(const TbRelBank *bank, char *out, size_t capacity);
int tb_rel_bank_load(TbRelBank *bank, const char *text);

#endif
