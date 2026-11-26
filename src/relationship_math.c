#include "relationship_math.h"

#include <math.h>

static uint32_t mix(uint32_t x) {
    x ^= x >> 16; x *= UINT32_C(0x7feb352d);
    x ^= x >> 15; x *= UINT32_C(0x846ca68b);
    return x ^ (x >> 16);
}

size_t tb_rel_merge_attacks(const TbRelAttack *const tracks[TB_TRACKS],
                            const size_t counts[TB_TRACKS], TbRelAttack *out, size_t capacity) {
    if (!tracks || !counts) return SIZE_MAX;
    size_t total = 0, cursor[TB_TRACKS] = {0};
    for (int t = 0; t < TB_TRACKS; ++t) {
        if (counts[t] > capacity - total || (counts[t] && !tracks[t])) return SIZE_MAX;
        total += counts[t];
        for (size_t i = 0; i < counts[t]; ++i) {
            const TbRelAttack *a = &tracks[t][i];
            if (!isfinite(a->note.beat) || a->note.track != t || a->note.step.note < 0 || a->played > 1 ||
                (i && (a->note.beat < tracks[t][i-1].note.beat ||
                       (a->note.beat == tracks[t][i-1].note.beat && a->note.row < tracks[t][i-1].note.row))))
                return SIZE_MAX;
        }
    }
    if (total > capacity || (total && !out)) return SIZE_MAX;
    for (size_t i = 0; i < total; ++i) {
        int best = -1;
        for (int t = 0; t < TB_TRACKS; ++t) if (cursor[t] < counts[t]) {
            const TbRelAttack *a = &tracks[t][cursor[t]];
            if (best < 0 || a->note.beat < tracks[best][cursor[best]].note.beat ||
                (a->note.beat == tracks[best][cursor[best]].note.beat && t < best)) best = t;
        }
        out[i] = tracks[best][cursor[best]++];
    }
    return total;
}

int tb_rel_selected(uint32_t seed, uint32_t epoch, uint8_t track, uint8_t row,
                    unsigned amount_percent) {
    if (!amount_percent) return 0;
    if (amount_percent >= 100) return 1;
    uint32_t x = mix(seed ^ mix(epoch + UINT32_C(0x9e3779b9)) ^
                     ((uint32_t)track << 8) ^ (uint32_t)row);
    return (uint64_t)x * 100 < (uint64_t)amount_percent * (UINT64_C(1) << 32);
}

int tb_rel_nearest(const TbRelNote *notes, size_t count, double beat) {
    if (!notes || !isfinite(beat)) return -1;
    int best = -1; double best_distance = HUGE_VAL;
    for (size_t i = 0; i < count; ++i) {
        if (!isfinite(notes[i].beat) || notes[i].step.note < 0) continue;
        double distance = fabs(notes[i].beat - beat);
        if (distance < best_distance - 1e-10 ||
            (fabs(distance - best_distance) <= 1e-10 && best >= 0 && notes[i].beat < notes[best].beat)) {
            best = (int)i; best_distance = distance;
        }
    }
    return best;
}

int tb_rel_previous(const TbRelNote *notes, size_t count, double beat) {
    if (!notes || !isfinite(beat)) return -1;
    int best = -1;
    for (size_t i = 0; i < count; ++i) {
        if (!isfinite(notes[i].beat) || notes[i].beat > beat + 1e-10 || notes[i].step.note < 0) continue;
        if (best < 0 || notes[i].beat > notes[best].beat + 1e-10 ||
            (fabs(notes[i].beat - notes[best].beat) <= 1e-10 && notes[i].row > notes[best].row)) best = (int)i;
    }
    return best;
}

int tb_rel_contour(const TbRelNote *notes, size_t count, double beat) {
    int last = tb_rel_previous(notes, count, beat);
    if (last < 0) return 0;
    int before = -1;
    for (size_t i = 0; i < count; ++i) {
        if (!isfinite(notes[i].beat) || notes[i].step.note < 0 || notes[i].beat >= notes[last].beat - 1e-10) continue;
        if (before < 0 || notes[i].beat > notes[before].beat + 1e-10 ||
            (fabs(notes[i].beat - notes[before].beat) <= 1e-10 && notes[i].row > notes[before].row)) before = (int)i;
    }
    if (before < 0) return 0;
    return (notes[last].sounding_note > notes[before].sounding_note) - (notes[last].sounding_note < notes[before].sounding_note);
}

int tb_rel_scale_interval(const TbPattern *pattern, int track, int note, int degrees) {
    if (!pattern || track < 0 || track >= TB_TRACKS || note < 0 || note > 127 ||
        degrees < -127 || degrees > 127) return -1;
    int scale=pattern->global_key ? pattern->global_scale : pattern->track[track].scale;
    if (scale==TB_SCALE_RYTM) return tb_rytm_wrap(tb_rytm_wrap(note)+degrees);
    if (scale==TB_SCALE_MPC_DRUMS) return tb_mpc_drum_wrap(tb_mpc_drum_wrap(note)+degrees);
    int result = tb_pattern_scale_pitch(pattern, track, note, -1);
    int direction = degrees < 0 ? -1 : 1;
    int remaining = degrees < 0 ? -degrees : degrees;
    while (remaining-- > 0) {
        int candidate = result + direction;
        if (candidate < 0 || candidate > 127) break;
        int next = tb_pattern_scale_pitch(pattern, track, candidate, direction);
        if (next == result) break; /* e.g. the RYTM trigger range boundary */
        result = next;
    }
    return result;
}

int tb_rel_semitone_interval(int note, int semitones) {
    if (note < 0 || note > 127 || semitones < -127 || semitones > 127) return -1;
    int result = note + semitones;
    return result < 0 ? 0 : result > 127 ? 127 : result;
}

static int bounded_pitch(const TbPattern *p, int track, int pitch, int mode, int low, int high) {
    int scale=p->global_key ? p->global_scale : p->track[track].scale;
    if (mode==TB_REL_SCALE && scale==TB_SCALE_RYTM) {
        int lo=low>16 ? low : 16, hi=high<27 ? high : 27;
        if (lo>hi) return -1;
        pitch=tb_rytm_wrap(pitch);
        return pitch<lo ? lo : pitch>hi ? hi : pitch;
    }
    if (mode==TB_REL_SCALE && scale==TB_SCALE_MPC_DRUMS) {
        int lo=low>36 ? low : 36, hi=high<51 ? high : 51;
        if (lo>hi) return -1;
        pitch=tb_mpc_drum_wrap(pitch);
        return pitch<lo ? lo : pitch>hi ? hi : pitch;
    }
    if (pitch < low) pitch = low;
    if (pitch > high) pitch = high;
    if (mode == TB_REL_SCALE) {
        int in_scale = tb_pattern_scale_pitch(p, track, pitch, -1);
        if (in_scale < low) in_scale = tb_pattern_scale_pitch(p, track, low, 1);
        if (in_scale < low || in_scale > high) return -1;
        pitch = in_scale;
    }
    return pitch;
}

size_t tb_rel_follow_interval(const TbPattern *p, int track,
                              const TbRelNote *source, size_t source_count,
                              const TbRelNote *target, size_t target_count,
                              TbRelNote *out, size_t capacity,
                              int interval, int unit, int pitch_mode,
                              int low, int high, unsigned amount,
                              uint32_t seed, uint32_t epoch) {
    if (!p || track < 0 || track >= TB_TRACKS || (!source && source_count) || (!target && target_count) ||
        (!out && target_count) || target_count > capacity || interval < -127 || interval > 127 ||
        (unit != TB_REL_DEGREES && unit != TB_REL_SEMITONES) ||
        (pitch_mode != TB_REL_SCALE && pitch_mode != TB_REL_CHROMATIC) ||
        low < 0 || high > 127 || low > high || amount > 100) return SIZE_MAX;
    for (size_t i = 0; i < source_count; ++i)
        if (!isfinite(source[i].beat) || source[i].sounding_note < 0 || source[i].sounding_note > 127) return SIZE_MAX;
    for (size_t i = 0; i < target_count; ++i)
        if (!isfinite(target[i].beat)) return SIZE_MAX;
    for (size_t i = 0; i < target_count; ++i) {
        out[i] = target[i];
        if (!tb_rel_selected(seed, epoch, target[i].track, target[i].row, amount)) continue;
        int last = tb_rel_previous(source, source_count, target[i].beat);
        if (last < 0) continue;
        int pitch = unit == TB_REL_DEGREES ? tb_rel_scale_interval(p, track, source[last].sounding_note, interval) :
                                             tb_rel_semitone_interval(source[last].sounding_note, interval);
        pitch = bounded_pitch(p, track, pitch, pitch_mode, low, high);
        if (pitch < 0) continue; /* no allowed pitch in range */
        out[i].sounding_note = (int16_t)pitch;
        out[i].pitch_override = 1;
    }
    return target_count;
}

size_t tb_rel_route(const TbRelNote *input, size_t count, TbRelNote *out, size_t capacity,
                    uint64_t destination, uint8_t channel) {
    if ((!input && count) || (!out && count) || count > capacity || channel > 15) return SIZE_MAX;
    for (size_t i = 0; i < count; ++i) {
        out[i] = input[i]; out[i].destination = destination; out[i].channel = channel;
    }
    return count;
}

size_t tb_rel_swap_pitch(const TbPattern *p, int track,
                         const TbRelNote *source, size_t source_count,
                         const TbRelNote *target, size_t target_count,
                         TbRelNote *out, size_t capacity, int match_mode, int pitch_mode,
                         int low, int high, unsigned amount, uint32_t seed, uint32_t epoch) {
    if (!p || track < 0 || track >= TB_TRACKS || (!source && source_count) || (!target && target_count) ||
        (!out && target_count) || target_count > capacity ||
        (match_mode != TB_REL_MATCH_NEAREST && match_mode != TB_REL_MATCH_SEQUENCE) ||
        (pitch_mode != TB_REL_SCALE && pitch_mode != TB_REL_CHROMATIC) ||
        low < 0 || high > 127 || low > high || amount > 100) return SIZE_MAX;
    for (size_t i = 0; i < source_count; ++i)
        if (!isfinite(source[i].beat) || source[i].step.note < 0 ||
            source[i].sounding_note < 0 || source[i].sounding_note > 127) return SIZE_MAX;
    for (size_t i = 0; i < target_count; ++i) if (!isfinite(target[i].beat)) return SIZE_MAX;
    for (size_t i = 0; i < target_count; ++i) {
        out[i] = target[i];
        if (!source_count || !tb_rel_selected(seed, epoch, target[i].track, target[i].row, amount)) continue;
        int which = match_mode == TB_REL_MATCH_NEAREST ? tb_rel_nearest(source, source_count, target[i].beat) :
                                                         (int)(i % source_count);
        if (which < 0) continue;
        int pitch = bounded_pitch(p, track, source[which].sounding_note, pitch_mode, low, high);
        if (pitch < 0) continue;
        out[i].sounding_note = (int16_t)pitch; out[i].pitch_override = 1;
    }
    return target_count;
}

size_t tb_rel_apply_pitch(const TbRelRule *r, const TbPattern *p,
                          const TbRelNote *source, size_t source_count,
                          const TbRelNote *target, size_t target_count,
                          const uint8_t *schedule, TbRelNote *out, size_t capacity,
                          uint32_t epoch) {
    if (!tb_rel_rule_valid(r) || !p || (!source && source_count) || (!target && target_count) ||
        (!out && target_count) || target_count > capacity ||
        (r->behaviour != TB_REL_INTERVAL && r->behaviour != TB_REL_CONTOUR && r->behaviour != TB_REL_SWAP_PITCH)) return SIZE_MAX;
    for (size_t i = 0; i < source_count; ++i)
        if (!isfinite(source[i].beat) || source[i].step.note < 0 ||
            source[i].sounding_note < 0 || source[i].sounding_note > 127) return SIZE_MAX;
    for (size_t i = 0; i < target_count; ++i)
        if (!isfinite(target[i].beat) || target[i].sounding_note < 0 || target[i].sounding_note > 127) return SIZE_MAX;
    for (size_t i = 0; i < target_count; ++i) {
        out[i] = target[i];
        unsigned amount = (unsigned)(r->amount < 0 ? -r->amount : r->amount);
        if (!r->enabled || !source_count || (schedule && !schedule[i]) ||
            !tb_rel_selected(r->seed, epoch, target[i].track, target[i].row, amount) ||
            !tb_rel_selected(r->seed ^ UINT32_C(0xa5a56c3d), epoch, target[i].track, target[i].row, r->chance)) continue;
        int source_index = r->behaviour == TB_REL_SWAP_PITCH ?
            (r->match_mode == TB_REL_MATCH_NEAREST ? tb_rel_nearest(source, source_count, target[i].beat) : (int)(i % source_count)) :
            tb_rel_previous(source, source_count, target[i].beat);
        if (source_index < 0) continue;
        int base = source[source_index].sounding_note, move = r->interval;
        if (r->behaviour == TB_REL_CONTOUR) {
            int contour = tb_rel_contour(source, source_count, target[i].beat);
            if (!contour) continue;
            if (r->contour_mode == TB_REL_OPPOSE) contour = -contour;
            move = (move < 0 ? -move : move) * contour;
            base = target[i].sounding_note;
        } else if (r->behaviour == TB_REL_SWAP_PITCH) move = 0;
        int pitch = r->behaviour == TB_REL_SWAP_PITCH ? base :
                    r->interval_unit == TB_REL_DEGREES ? tb_rel_scale_interval(p, r->target_track, base, move) :
                                                         tb_rel_semitone_interval(base, move);
        pitch = bounded_pitch(p, r->target_track, pitch, r->pitch_mode, r->note_low, r->note_high);
        if (pitch < 0) continue;
        out[i].sounding_note = (int16_t)pitch; out[i].pitch_override = 1;
    }
    return target_count;
}

size_t tb_rel_borrow(const TbRelNote *source, size_t source_count,
                     const TbRelNote *target, size_t target_count,
                     TbRelNote *out, size_t capacity) {
    if ((!source && source_count) || (!target && target_count)) return SIZE_MAX;
    size_t required = source_count ? (target_count ? source_count : 0) : target_count;
    if (required > capacity || (!out && required)) return SIZE_MAX;
    if (!source_count) {
        for (size_t i = 0; i < required; ++i) out[i] = target[i];
        return required;
    }
    /* Validate all matches before writing so malformed input is atomic too. */
    for (size_t i = 0; i < required; ++i)
        if (tb_rel_nearest(target, target_count, source[i].beat) < 0) return SIZE_MAX;
    for (size_t i = 0; i < required; ++i) {
        int closest = tb_rel_nearest(target, target_count, source[i].beat);
        out[i] = target[closest];
        out[i].beat = source[i].beat;
    }
    return required;
}

static int occupied(const TbRelNote *notes, size_t count, size_t skip, double beat) {
    for (size_t i = 0; i < count; ++i)
        if (i != skip && fabs(notes[i].beat - beat) <= 1e-10) return 1;
    return 0;
}

static int source_at(const TbRelNote *source, size_t count, double beat) {
    for (size_t i = 0; i < count; ++i)
        if (fabs(source[i].beat - beat) <= 1e-10) return 1;
    return 0;
}

static size_t groove(const TbRelNote *source, size_t source_count,
                     const TbRelNote *target, size_t target_count,
                     TbRelNote *out, size_t capacity, double step_beats,
                     unsigned reach_steps, int amount, TbRelDirection direction,
                     uint32_t seed, uint32_t epoch, const uint8_t *schedule,
                     unsigned chance) {
    if ((!source && source_count) || (!target && target_count) || (!out && target_count) ||
        target_count > capacity || !isfinite(step_beats) || step_beats <= 0 ||
        reach_steps > 64 || !isfinite(reach_steps * step_beats) || amount < -100 || amount > 100 ||
        direction < TB_REL_EITHER || direction > TB_REL_AFTER) return SIZE_MAX;
    for (size_t i = 0; i < source_count; ++i) if (!isfinite(source[i].beat)) return SIZE_MAX;
    for (size_t i = 0; i < target_count; ++i) if (!isfinite(target[i].beat)) return SIZE_MAX;
    for (size_t i = 0; i < target_count; ++i) out[i] = target[i];
    unsigned strength = (unsigned)(amount < 0 ? -amount : amount);
    if (!strength || !reach_steps || !source_count) return target_count;
    for (size_t i = 0; i < target_count; ++i) {
        const TbRelNote *n = &target[i];
        if ((schedule && !schedule[i]) ||
            !tb_rel_selected(seed, epoch, n->track, n->row, strength) ||
            !tb_rel_selected(seed ^ UINT32_C(0xa5a56c3d), epoch, n->track, n->row, chance)) continue;
        if (amount > 0) {
            double best = HUGE_VAL, chosen = n->beat;
            for (size_t j = 0; j < source_count; ++j) {
                double delta = source[j].beat - n->beat, dist = fabs(delta);
                if (dist > reach_steps * step_beats + 1e-10 ||
                    (direction == TB_REL_BEFORE && delta > 1e-10) ||
                    (direction == TB_REL_AFTER && delta < -1e-10) ||
                    occupied(out, target_count, i, source[j].beat)) continue;
                if (dist < best - 1e-10 || (fabs(dist-best) <= 1e-10 && source[j].beat < chosen)) {
                    best = dist; chosen = source[j].beat;
                }
            }
            out[i].beat = chosen;
        } else if (source_at(source, source_count, n->beat)) {
            int first = direction == TB_REL_BEFORE ? -1 : 1;
            if (direction == TB_REL_EITHER)
                first = (mix(seed ^ epoch ^ ((uint32_t)n->track << 8) ^ n->row) & 1) ? 1 : -1;
            int sides = direction == TB_REL_EITHER ? 2 : 1;
            int moved = 0;
            for (unsigned distance = 1; distance <= reach_steps && !moved; ++distance) {
                for (int side = 0; side < sides; ++side) {
                    double candidate = n->beat + (double)(side ? -first : first) * distance * step_beats;
                    if (isfinite(candidate) && candidate >= 0 &&
                        !source_at(source, source_count, candidate) && !occupied(out, target_count, i, candidate)) {
                        out[i].beat = candidate; moved = 1; break;
                    }
                }
            }
        }
    }
    return target_count;
}

size_t tb_rel_groove(const TbRelNote *source, size_t source_count,
                     const TbRelNote *target, size_t target_count,
                     TbRelNote *out, size_t capacity, double step_beats,
                     unsigned reach_steps, int amount, TbRelDirection direction,
                     uint32_t seed, uint32_t epoch) {
    return groove(source, source_count, target, target_count, out, capacity, step_beats,
                  reach_steps, amount, direction, seed, epoch, NULL, 100);
}

size_t tb_rel_apply_groove(const TbRelRule *r,
                           const TbRelNote *source, size_t source_count,
                           const TbRelNote *target, size_t target_count,
                           const uint8_t *schedule, TbRelNote *out, size_t capacity,
                           double step_beats, unsigned reach_steps, uint32_t epoch) {
    if (!tb_rel_rule_valid(r) || r->behaviour != TB_REL_GROOVE) return SIZE_MAX;
    return groove(source, source_count, target, target_count, out, capacity, step_beats,
                  reach_steps, r->enabled ? r->amount : 0, (TbRelDirection)r->direction,
                  r->seed, epoch, schedule, r->chance);
}

static size_t canonical_groove(const TbRelRule *r,
                               const TbRelNote *source, size_t source_count,
                               const TbRelNote *target, size_t target_count,
                               const uint8_t *schedule, TbRelNote *out, size_t capacity,
                               double step_beats, unsigned reach_steps, uint32_t epoch,
                               const uint32_t *epochs) {
    if (!tb_rel_rule_valid(r) || r->behaviour != TB_REL_GROOVE ||
        (!source && source_count) || (!target && target_count) || (!out && target_count) ||
        target_count > capacity || !isfinite(step_beats) || step_beats <= 0 || reach_steps > 64 ||
        !isfinite(reach_steps * step_beats)) return SIZE_MAX;
    for (size_t i=0; i<source_count; ++i) if (!isfinite(source[i].beat)) return SIZE_MAX;
    for (size_t i=0; i<target_count; ++i) if (!isfinite(target[i].beat)) return SIZE_MAX;
    for (size_t i=0; i<target_count; ++i) out[i]=target[i];
    unsigned strength=(unsigned)(r->amount < 0 ? -r->amount : r->amount);
    if (!r->enabled || !strength || !reach_steps || !source_count) return target_count;
    for (size_t i=0; i<target_count; ++i) {
        const TbRelNote *note=&target[i];
        uint32_t event_epoch=epochs ? epochs[i] : epoch;
        if ((schedule && !schedule[i]) ||
            !tb_rel_selected(r->seed,event_epoch,note->track,note->row,strength) ||
            !tb_rel_selected(r->seed ^ UINT32_C(0xa5a56c3d),event_epoch,note->track,note->row,r->chance)) continue;
        if (r->amount>0) {
            double best=HUGE_VAL, chosen=note->beat;
            for (size_t j=0; j<source_count; ++j) {
                double delta=source[j].beat-note->beat, distance=fabs(delta);
                if (distance > reach_steps * step_beats + 1e-10 ||
                    (r->direction==TB_REL_BEFORE && delta>1e-10) ||
                    (r->direction==TB_REL_AFTER && delta< -1e-10) ||
                    occupied(target,target_count,i,source[j].beat)) continue;
                if (distance<best-1e-10 || (fabs(distance-best)<=1e-10 && source[j].beat<chosen)) {
                    best=distance; chosen=source[j].beat;
                }
            }
            out[i].beat=chosen;
        } else if (source_at(source,source_count,note->beat)) {
            int first=r->direction==TB_REL_BEFORE ? -1 : 1;
            if (r->direction==TB_REL_EITHER)
                first=(mix(r->seed ^ event_epoch ^ ((uint32_t)note->track<<8) ^ note->row)&1) ? 1 : -1;
            int sides=r->direction==TB_REL_EITHER ? 2 : 1, moved=0;
            for (unsigned distance=1; distance<=reach_steps && !moved; ++distance) for (int side=0; side<sides; ++side) {
                double candidate=note->beat+(double)(side ? -first : first)*distance*step_beats;
                if (isfinite(candidate) && candidate>=0 && !source_at(source,source_count,candidate) &&
                    !occupied(target,target_count,i,candidate)) { out[i].beat=candidate; moved=1; break; }
            }
        }
    }
    /* Stable, local collision resolution. Since candidates never take an
     * original attack position, reverting a loser cannot create a new clash. */
    for (size_t i=0; i<target_count; ++i) if (fabs(out[i].beat-target[i].beat)>1e-10) {
        double distance=fabs(out[i].beat-target[i].beat);
        for (size_t j=0; j<target_count; ++j) if (j!=i && fabs(out[i].beat-out[j].beat)<=1e-10) {
            double other=fabs(out[j].beat-target[j].beat);
            if (other<distance-1e-10 || (fabs(other-distance)<=1e-10 &&
                (target[j].beat<target[i].beat-1e-10 ||
                 (fabs(target[j].beat-target[i].beat)<=1e-10 && j<i)))) {
                out[i].beat=target[i].beat; break;
            }
        }
    }
    return target_count;
}

size_t tb_rel_canonical_groove(const TbRelRule *r,
                               const TbRelNote *source, size_t source_count,
                               const TbRelNote *target, size_t target_count,
                               const uint8_t *schedule, TbRelNote *out, size_t capacity,
                               double step_beats, unsigned reach_steps, uint32_t epoch) {
    return canonical_groove(r,source,source_count,target,target_count,schedule,out,capacity,
                            step_beats,reach_steps,epoch,NULL);
}

size_t tb_rel_canonical_groove_epochs(const TbRelRule *r,
                                      const TbRelNote *source, size_t source_count,
                                      const TbRelNote *target, size_t target_count,
                                      const uint8_t *schedule, const uint32_t *epochs,
                                      TbRelNote *out, size_t capacity,
                                      double step_beats, unsigned reach_steps) {
    if (!epochs && target_count) return SIZE_MAX;
    return canonical_groove(r,source,source_count,target,target_count,schedule,out,capacity,
                            step_beats,reach_steps,0,epochs);
}

int tb_rel_reconcile_move(double old_time, double new_time, double boundary,
                          int already_fired, double *chosen) {
    if (!chosen || !isfinite(old_time) || !isfinite(new_time) || !isfinite(boundary) ||
        old_time<0 || new_time<0 || boundary<0) return TB_REL_MOVE_ERROR;
    if (already_fired || old_time<boundary-1e-10) return TB_REL_MOVE_EXPIRED;
    if (new_time>=boundary-1e-10) { *chosen=new_time; return TB_REL_MOVE_NEW; }
    if (old_time>=boundary-1e-10) { *chosen=old_time; return TB_REL_MOVE_KEEP_OLD; }
    return TB_REL_MOVE_EXPIRED;
}

size_t tb_rel_reconcile_plan(const TbRelNote *old_plan, const TbRelNote *new_plan,
                             const uint8_t *fired, size_t count, double boundary,
                             TbRelNote *out, uint8_t *pending, size_t capacity) {
    if ((!old_plan && count) || (!new_plan && count) || (!out && count) || (!pending && count) ||
        count>capacity || !isfinite(boundary) || boundary<0) return SIZE_MAX;
    for (size_t i=0; i<count; ++i) {
        if (!isfinite(old_plan[i].beat) || !isfinite(new_plan[i].beat) || old_plan[i].beat<0 || new_plan[i].beat<0 ||
            (i && old_plan[i].track!=old_plan[0].track) ||
            old_plan[i].track!=new_plan[i].track || old_plan[i].row!=new_plan[i].row || old_plan[i].cycle!=new_plan[i].cycle)
            return SIZE_MAX;
        for (size_t j=0; j<i; ++j)
            if (fabs(old_plan[i].beat-old_plan[j].beat)<=1e-10) return SIZE_MAX;
    }
    for (size_t i=0; i<count; ++i) {
        out[i]=new_plan[i]; out[i].beat=old_plan[i].beat;
        /* Reconstruct the same complete future plan on every block. Removing
         * a fired event before resolving collisions would free its old slot
         * and change another pending event's time on the next block. */
        pending[i]=(uint8_t)(old_plan[i].beat>=boundary-1e-10);
    }
    for (size_t i=0; i<count; ++i) {
        if (!pending[i] || new_plan[i].beat<boundary-1e-10) continue;
        int occupied_by_other=0;
        for (size_t j=0; j<count; ++j)
            if (i!=j && pending[j] && fabs(out[j].beat-new_plan[i].beat)<=1e-10) { occupied_by_other=1; break; }
        if (!occupied_by_other) out[i].beat=new_plan[i].beat;
    }
    for (size_t i=0; i<count; ++i) if (fired && fired[i]) pending[i]=0;
    return count;
}

static int64_t relationship_note_id(const TbRelNote *note, int length) {
    if (!note || length<1 || length>TB_STEPS || note->track>=TB_TRACKS || note->row>=length ||
        note->cycle<0 || note->cycle>(INT64_MAX-note->row)/length) return -1;
    return note->cycle*length+note->row;
}

int tb_rel_reconcile_edit(const TbRelNote *old, size_t old_count,
                          const TbRelNote *next, size_t next_count, int length,
                          double boundary, const TbRelLedger *ledger, TbRelEditScratch *scratch,
                          TbRelNote *out, size_t capacity, size_t *written) {
    if ((!old && old_count) || (!next && next_count) || old_count>TB_REL_LEDGER_SIZE ||
        next_count>TB_REL_LEDGER_SIZE || !ledger || !scratch || !written ||
        !isfinite(boundary) || boundary<0 || length<1 || length>TB_STEPS) return TB_REL_EDIT_ERROR;
    int track=-1; int64_t lowest=INT64_MAX, highest=-1;
    for (int which=0;which<2;++which) {
        const TbRelNote *notes=which ? next : old; size_t count=which ? next_count : old_count;
        int64_t previous=-1;
        for (size_t i=0;i<count;++i) {
            int64_t id=relationship_note_id(&notes[i],length);
            if (id<0 || id<=previous || !isfinite(notes[i].beat) || notes[i].beat<0 || notes[i].step.note<0 || notes[i].step.note>127 ||
                (track>=0 && notes[i].track!=track)) return TB_REL_EDIT_ERROR;
            track=notes[i].track; previous=id;
            if (id<lowest) lowest=id;
            if (id>highest) highest=id;
        }
    }
    if (highest>=0 && highest-lowest>=TB_REL_LEDGER_SIZE) return TB_REL_EDIT_ERROR;
    for (size_t i=0;i<old_count;++i) for (size_t j=0;j<i;++j)
        if (fabs(old[i].beat-old[j].beat)<=1e-10) return TB_REL_EDIT_ERROR;
    size_t old_at=0, used=0;
    for (size_t i=0;i<next_count;++i) {
        int64_t id=relationship_note_id(&next[i],length);
        while (old_at<old_count && relationship_note_id(&old[old_at],length)<id) ++old_at;
        int exists=old_at<old_count && relationship_note_id(&old[old_at],length)==id;
        double initial=exists ? old[old_at].beat : next[i].beat;
        if (initial<boundary-1e-10) continue;
        scratch->plan[used]=next[i]; scratch->plan[used].beat=initial;
        scratch->new_index[used]=i; scratch->added[used]=(uint8_t)!exists;
        scratch->emit[used]=(uint8_t)!tb_rel_ledger_seen(ledger,track,id);
        ++used;
    }
    /* Resolve common events against every common old position, including
     * already-fired events. New identities are placed afterwards. */
    for (size_t i=0;i<used;++i) if (!scratch->added[i]) {
        double candidate=next[scratch->new_index[i]].beat;
        if (candidate<boundary-1e-10) continue;
        int occupied=0;
        for (size_t j=0;j<used;++j)
            if (i!=j && !scratch->added[j] && fabs(scratch->plan[j].beat-candidate)<=1e-10) { occupied=1; break; }
        if (!occupied) scratch->plan[i].beat=candidate;
    }
    for (size_t i=0;i<used;++i) if (scratch->added[i])
        for (size_t j=0;j<used;++j) if (i!=j && fabs(scratch->plan[i].beat-scratch->plan[j].beat)<=1e-10)
            return TB_REL_EDIT_CONFLICT;
    size_t needed=0;
    for (size_t i=0;i<used;++i) if (scratch->emit[i]) ++needed;
    if (needed>capacity || (needed && !out)) return TB_REL_EDIT_ERROR;
    size_t n=0;
    for (size_t i=0;i<used;++i) if (scratch->emit[i]) out[n++]=scratch->plan[i];
    *written=n;
    return TB_REL_EDIT_OK;
}

int tb_rel_ack_note(TbRelLedger *ledger, const TbRelNote *note, int length) {
    int64_t id=relationship_note_id(note,length);
    return id<0 ? 0 : tb_rel_ledger_mark(ledger,note->track,id);
}

static int timeline_same_id(const TbRelNote *a, const TbRelNote *b) {
    return a->track==b->track && a->row==b->row && a->cycle==b->cycle;
}

/* Compare fields explicitly: struct padding is not a stable snapshot key. */
static int timeline_same_step(const TbStep *a, const TbStep *b) {
    return a->note==b->note && a->bend==b->bend && a->timing==b->timing &&
        a->velocity==b->velocity && a->gate==b->gate && a->bend_set==b->bend_set &&
        a->timing_set==b->timing_set && a->hits==b->hits && a->rate==b->rate &&
        a->period==b->period && a->offset==b->offset && a->cycles==b->cycles &&
        a->roll_length==b->roll_length && a->roll_end_velocity==b->roll_end_velocity && a->key_anchor==b->key_anchor;
}

static int timeline_before(const TbRelTimelineEvent *a, const TbRelTimelineEvent *b) {
    if (a->note.beat != b->note.beat) return a->note.beat < b->note.beat;
    if (a->kind != b->kind) return a->kind < b->kind;
    if (a->note.track != b->note.track) return a->note.track < b->note.track;
    if (a->note.cycle != b->note.cycle) return a->note.cycle < b->note.cycle;
    return a->note.row < b->note.row;
}

static void timeline_insert(TbRelTimelineEvent *out, size_t *used, TbRelTimelineEvent event) {
    size_t at=(*used)++;
    while (at && timeline_before(&event, &out[at-1])) { out[at]=out[at-1]; --at; }
    out[at]=event;
}

size_t tb_rel_merge_timeline(const TbRelAttack *original, size_t original_count,
                             const TbRelNote *planned, size_t planned_count,
                             TbRelTimelineEvent *out, size_t capacity) {
    if ((!original && original_count) || (!planned && planned_count) ||
        original_count>TB_REL_LEDGER_SIZE || planned_count>TB_REL_LEDGER_SIZE) return SIZE_MAX;
    size_t needed=planned_count;
    for (size_t i=0;i<original_count;++i) {
        const TbRelNote *note=&original[i].note;
        if (!isfinite(note->beat) || note->beat<0 || note->track>=TB_TRACKS ||
            note->row>=TB_STEPS || note->cycle<0 || note->step.note<TB_NOTE_OFF ||
            note->step.note>127 || original[i].played>1 ||
            (i && note->track!=original[0].note.track)) return SIZE_MAX;
        for (size_t j=0;j<i;++j) if (timeline_same_id(note,&original[j].note)) return SIZE_MAX;
        if (note->step.note>=0) ++needed; /* original pre-rule source history */
        if (note->step.note<0 || !original[i].played) ++needed; /* rest/off/suppression */
        if (note->step.note>=0 && original[i].played) {
            size_t matches=0;
            for (size_t j=0;j<planned_count;++j) if (timeline_same_id(note,&planned[j])) ++matches;
            if (matches!=1) return SIZE_MAX;
        }
    }
    for (size_t i=0;i<planned_count;++i) {
        const TbRelNote *note=&planned[i]; size_t matches=0;
        if (!isfinite(note->beat) || note->beat<0 || note->track>=TB_TRACKS || note->row>=TB_STEPS ||
            note->cycle<0 || note->step.note<0 || note->step.note>127) return SIZE_MAX;
        for (size_t j=0;j<i;++j)
            if (timeline_same_id(note,&planned[j]) || fabs(note->beat-planned[j].beat)<=1e-10) return SIZE_MAX;
        for (size_t j=0;j<original_count;++j)
            if (timeline_same_id(note,&original[j].note) && original[j].played &&
                timeline_same_step(&note->step,&original[j].note.step) &&
                note->sounding_note==original[j].note.sounding_note && note->pitch_override==original[j].note.pitch_override &&
                note->channel==original[j].note.channel && note->destination==original[j].note.destination) ++matches;
        if (matches!=1) return SIZE_MAX;
    }
    if (needed>capacity || (needed && !out)) return SIZE_MAX;
    size_t used=0;
    for (size_t i=0;i<original_count;++i) {
        const TbRelAttack *item=&original[i];
        if (item->note.step.note>=0)
            timeline_insert(out,&used,(TbRelTimelineEvent){.note=item->note,.kind=TB_REL_TIMELINE_SOURCE,.played=item->played});
        if (item->note.step.note<0 || !item->played)
            timeline_insert(out,&used,(TbRelTimelineEvent){.note=item->note,.kind=TB_REL_TIMELINE_GRID,.played=item->played});
    }
    for (size_t i=0;i<planned_count;++i)
        timeline_insert(out,&used,(TbRelTimelineEvent){.note=planned[i],.kind=TB_REL_TIMELINE_MOVED,.played=1});
    return used;
}

size_t tb_rel_plan_block_scratch(const TbRelNote *old_plan, const TbRelNote *new_plan,
                                 size_t count, int length, double boundary,
                                 double start, double end, const TbRelLedger *ledger,
                                 TbRelNote *out, size_t capacity, TbRelPlanScratch *scratch) {
    if ((!old_plan && count) || (!new_plan && count) || !ledger || !scratch || count>TB_REL_LEDGER_SIZE ||
        !isfinite(boundary) || !isfinite(start) || !isfinite(end) || boundary<0 ||
        start<boundary-1e-10 || end<start) return SIZE_MAX;
    TbRelNote *plan=scratch->plan;
    uint8_t *fired=scratch->fired, *pending=scratch->pending;
    int64_t first=-1, last=-1;
    for (size_t i=0; i<count; ++i) {
        int64_t id=relationship_note_id(&old_plan[i],length);
        if (id<0 || (i && id<=last)) return SIZE_MAX;
        if (!i) first=id;
        last=id;
        if (last-first>=TB_REL_LEDGER_SIZE) return SIZE_MAX;
        fired[i]=(uint8_t)tb_rel_ledger_seen(ledger,old_plan[i].track,id);
    }
    if (tb_rel_reconcile_plan(old_plan,new_plan,fired,count,boundary,plan,pending,TB_REL_LEDGER_SIZE)==SIZE_MAX)
        return SIZE_MAX;
    size_t needed=0;
    for (size_t i=0; i<count; ++i)
        if (pending[i] && plan[i].beat>=start-1e-10 && plan[i].beat<end-1e-10) ++needed;
    if (needed>capacity || (needed && !out)) return SIZE_MAX;
    size_t used=0;
    for (size_t i=0; i<count; ++i) if (pending[i] && plan[i].beat>=start-1e-10 && plan[i].beat<end-1e-10) {
        size_t pos=used;
        while (pos && out[pos-1].beat>plan[i].beat+1e-10) { out[pos]=out[pos-1]; --pos; }
        out[pos]=plan[i]; ++used;
    }
    return used;
}

size_t tb_rel_plan_block(const TbRelNote *old_plan, const TbRelNote *new_plan,
                         size_t count, int length, double boundary, double start, double end,
                         const TbRelLedger *ledger, TbRelNote *out, size_t capacity) {
    TbRelPlanScratch scratch;
    return tb_rel_plan_block_scratch(old_plan,new_plan,count,length,boundary,start,end,ledger,out,capacity,&scratch);
}

double tb_rel_sound_time(const TbRelNote *note, double step_beats, int swing) {
    if (!note || !isfinite(note->beat) || note->beat<0 || !isfinite(step_beats) || step_beats<=0 ||
        swing<50 || swing>75 || note->step.timing< -50 || note->step.timing>50) return NAN;
    double position=note->beat/step_beats;
    if (!isfinite(position) || position>9e15) return NAN;
    double whole=floor(position), fraction=position-whole;
    long long index=(long long)whole;
    double swing_shift=(swing-50)/50.0;
    double first=(index&1) ? swing_shift : 0;
    double next=(index&1) ? 0 : swing_shift;
    double sounded=(whole+first+fraction*(1+next-first))*step_beats + note->step.timing*step_beats/100.0;
    if (!isfinite(sounded)) return NAN;
    return sounded<0 ? 0 : sounded;
}

static int relationship_sounded_pair(const TbRelNote *old_grid, const TbRelNote *new_grid,
                                     size_t count, double step_beats, int swing,
                                     TbRelNote *old_sound, TbRelNote *new_sound) {
    if ((!old_grid && count) || (!new_grid && count) || count>TB_REL_LEDGER_SIZE ||
        !isfinite(step_beats) || step_beats<=0 || swing<50 || swing>75) return TB_REL_SOUND_ERROR;
    for (size_t i=0; i<count; ++i) {
        if ((i && old_grid[i].track!=old_grid[0].track) || old_grid[i].track!=new_grid[i].track ||
            old_grid[i].row!=new_grid[i].row || old_grid[i].cycle!=new_grid[i].cycle ||
            old_grid[i].step.note<0 || new_grid[i].step.note<0) return TB_REL_SOUND_ERROR;
        old_sound[i]=old_grid[i]; new_sound[i]=new_grid[i];
        old_sound[i].beat=tb_rel_sound_time(&old_grid[i],step_beats,swing);
        new_sound[i].beat=tb_rel_sound_time(&new_grid[i],step_beats,swing);
        if (!isfinite(old_sound[i].beat) || !isfinite(new_sound[i].beat)) return TB_REL_SOUND_ERROR;
        for (size_t j=0; j<i; ++j)
            if (fabs(old_sound[i].beat-old_sound[j].beat)<=1e-10) return TB_REL_SOUND_BASE_COLLISION;
    }
    return TB_REL_SOUND_OK;
}

int tb_rel_sound_reconcile(const TbRelNote *old_grid, const TbRelNote *new_grid,
                           const uint8_t *fired, size_t count, double step_beats,
                           int swing, double boundary, TbRelNote *out,
                           uint8_t *pending, size_t capacity) {
    if ((!out && count) || (!pending && count) || count>capacity || !isfinite(boundary) || boundary<0) return TB_REL_SOUND_ERROR;
    TbRelNote old_sound[TB_REL_LEDGER_SIZE], new_sound[TB_REL_LEDGER_SIZE];
    int status=relationship_sounded_pair(old_grid,new_grid,count,step_beats,swing,old_sound,new_sound);
    if (status!=TB_REL_SOUND_OK) return status;
    return tb_rel_reconcile_plan(old_sound,new_sound,fired,count,boundary,out,pending,capacity)==SIZE_MAX ?
        TB_REL_SOUND_ERROR : TB_REL_SOUND_OK;
}

int tb_rel_plan_sounded_block_scratch(const TbRelNote *old_grid, const TbRelNote *new_grid,
                                      size_t count, int track_length, double step_beats, int swing,
                                      double boundary, double start, double end, const TbRelLedger *ledger,
                                      TbRelNote *out, size_t capacity, size_t *written, TbRelPlanScratch *scratch) {
    if (!written || !scratch) return TB_REL_SOUND_ERROR;
    int status=relationship_sounded_pair(old_grid,new_grid,count,step_beats,swing,scratch->old_sound,scratch->new_sound);
    if (status!=TB_REL_SOUND_OK) return status;
    size_t n=tb_rel_plan_block_scratch(scratch->old_sound,scratch->new_sound,count,track_length,boundary,
                                       start,end,ledger,out,capacity,scratch);
    if (n==SIZE_MAX) return TB_REL_SOUND_ERROR;
    *written=n;
    return TB_REL_SOUND_OK;
}

int tb_rel_plan_sounded_block(const TbRelNote *old_grid, const TbRelNote *new_grid,
                              size_t count, int track_length, double step_beats, int swing,
                              double boundary, double start, double end, const TbRelLedger *ledger,
                              TbRelNote *out, size_t capacity, size_t *written) {
    TbRelPlanScratch scratch;
    return tb_rel_plan_sounded_block_scratch(old_grid,new_grid,count,track_length,step_beats,swing,
                                             boundary,start,end,ledger,out,capacity,written,&scratch);
}

int tb_rel_window(int64_t position, int64_t origin, uint32_t period, uint32_t duration) {
    if (!period || !duration || position < origin) return 0;
    /* Unsigned subtraction is defined even across the signed range. */
    uint64_t elapsed = (uint64_t)position - (uint64_t)origin;
    return duration >= period || elapsed % period < duration;
}

int tb_rel_beat_window(double position, double origin, double period, double duration) {
    if (!isfinite(position) || !isfinite(origin) || !isfinite(period) || !isfinite(duration) ||
        period <= 0 || duration <= 0 || position < origin - 1e-10) return 0;
    if (duration >= period) return 1;
    double elapsed = position - origin;
    if (elapsed < 0) elapsed = 0;
    double phase = fmod(elapsed, period);
    if (period - phase <= 1e-10) phase = 0;
    return phase < duration - 1e-10;
}

static double time_unit(const TbRelTimeUnits *units, uint8_t unit) {
    switch (unit) {
    case TB_REL_STEPS: return units->step;
    case TB_REL_BEATS: return units->beat;
    case TB_REL_BARS: return units->bar;
    case TB_REL_SOURCE_LOOPS: return units->source_loop;
    case TB_REL_TARGET_LOOPS: return units->target_loop;
    default: return NAN; /* note counts are not interchangeable with beats */
    }
}

int tb_rel_time_schedule(const TbRelRule *r, const TbRelTimeUnits *units, double position) {
    if (!tb_rel_rule_valid(r) || !units || !isfinite(position) || !isfinite(units->origin)) return -1;
    double period_unit = time_unit(units, r->period_unit);
    double duration_unit = time_unit(units, r->duration_unit);
    double offset_unit = time_unit(units, r->offset_unit);
    if (!isfinite(period_unit) || period_unit <= 0 || !isfinite(duration_unit) || duration_unit <= 0 ||
        !isfinite(offset_unit) || offset_unit <= 0) return -1;
    double period = period_unit * r->every, duration = duration_unit * r->duration;
    double origin = units->origin + offset_unit * r->offset;
    if (!isfinite(period) || !isfinite(duration) || !isfinite(origin)) return -1;
    return tb_rel_beat_window(position, origin, period, duration);
}

int tb_rel_groove_window(const TbEngine *e, const TbRelRule *r,
                         const TbRelTimeUnits *units, double variation_origin, double start, double end,
                         TbRelGrooveScratch *scratch, TbRelNote *out, size_t capacity, size_t *written) {
    if (!e || !tb_rel_rule_valid(r) || r->behaviour != TB_REL_GROOVE || !units || !scratch || !written ||
        !isfinite(variation_origin) || !isfinite(start) || !isfinite(end) || start < 0 || end < start)
        return TB_REL_WINDOW_ERROR;
    const TbTrack *target = &e->pattern.track[r->target_track];
    const TbTrack *source = &e->pattern.track[r->source_track];
    if (!target->length || target->length > TB_STEPS || !source->length || source->length > TB_STEPS)
        return TB_REL_WINDOW_ERROR;
    if (r->period_unit >= TB_REL_SOURCE_EVENTS || r->duration_unit >= TB_REL_SOURCE_EVENTS ||
        (r->offset && r->offset_unit >= TB_REL_SOURCE_EVENTS) ||
        (r->variation_mode == TB_REL_EVOLVE && r->variation_unit >= TB_REL_SOURCE_EVENTS))
        return TB_REL_WINDOW_UNSUPPORTED;
    double step = tb_division_beats(target->division);
    double reach_unit = r->reach_unit == TB_REL_STEPS ? step : time_unit(units, r->reach_unit);
    if (!isfinite(step) || step <= 0 || !isfinite(reach_unit) || reach_unit <= 0 ||
        !isfinite(units->origin)) return TB_REL_WINDOW_ERROR;
    double reach_steps = floor((double)r->reach * reach_unit / step + 1e-10);
    if (!isfinite(reach_steps) || reach_steps > 64) return TB_REL_WINDOW_UNSUPPORTED;
    double reach = reach_steps * step;
    double target_start = fmax(0, start - 2 * reach), target_end = end + 2 * reach;
    double source_start = fmax(0, start - 3 * reach), source_end = end + 3 * reach;
    if (!isfinite(target_end) || !isfinite(source_end)) return TB_REL_WINDOW_ERROR;
    /* Swing plus late microtiming can defer the last nominal boundary by a
     * full source/target step. Do not read an uncommitted future pattern. */
    if (e->morph_state == 2 && (target_end + step > e->morph_end + 1e-10 ||
        source_end + tb_division_beats(source->division) > e->morph_end + 1e-10))
        return TB_REL_WINDOW_TRANSITION;
    TbRelRule timed = *r;
    if (!timed.offset) timed.offset_unit = TB_REL_STEPS;
    if (tb_rel_time_schedule(&timed, units, start) < 0) return TB_REL_WINDOW_ERROR;
    double variation_duration = 1;
    if (r->variation_mode == TB_REL_EVOLVE) {
        variation_duration = time_unit(units, r->variation_unit) * r->variation_every;
        if (!isfinite(variation_duration) || variation_duration <= 0) return TB_REL_WINDOW_ERROR;
    }
    size_t ns = tb_rel_collect(e, r->source_track, source_start, source_end, r->source_mode,
                               scratch->source, TB_REL_WINDOW_SOURCE_MAX);
    size_t nt = tb_rel_collect(e, r->target_track, target_start, target_end, TB_REL_PLAYED,
                               scratch->target, TB_REL_WINDOW_TARGET_MAX);
    if (ns == SIZE_MAX || nt == SIZE_MAX || nt > capacity) return TB_REL_WINDOW_CAPACITY;
    if (nt && !out) return TB_REL_WINDOW_ERROR;
    for (size_t i = 0; i < nt; ++i) {
        double at = scratch->target[i].beat;
        int active = tb_rel_time_schedule(&timed, units, at);
        if (active < 0) return TB_REL_WINDOW_ERROR;
        scratch->schedule[i] = (uint8_t)active;
        double epoch = r->variation_mode == TB_REL_EVOLVE ? floor(fmax(0, at - variation_origin) / variation_duration) : 0;
        if (!isfinite(epoch)) return TB_REL_WINDOW_ERROR;
        scratch->epoch[i] = (uint32_t)fmod(epoch, 4294967296.0);
    }
    size_t n = tb_rel_canonical_groove_epochs(r, scratch->source, ns, scratch->target, nt,
                                             scratch->schedule, scratch->epoch, out, capacity,
                                             step, (unsigned)reach_steps);
    if (n == SIZE_MAX) return TB_REL_WINDOW_ERROR;
    *written = n;
    return TB_REL_WINDOW_OK;
}

double tb_rel_next_boundary(double beat, double origin, double interval) {
    if (!isfinite(beat) || !isfinite(origin) || !isfinite(interval) || interval <= 0) return NAN;
    double phase = (beat - origin) / interval;
    double nearest = round(phase);
    if (fabs(phase - nearest) <= 1e-9) phase = nearest;
    double steps = floor(phase) + 1;
    double result = origin + steps * interval;
    if (!isfinite(result) || result <= beat) return NAN;
    return result;
}
