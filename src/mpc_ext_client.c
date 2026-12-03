#define _POSIX_C_SOURCE 200809L
#include "mpc_ext_client.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MPC_TICKS_PER_STEP 240 /* 960 PPQ / 4 (16th note) */
#define MPC_GRID_TICKS (TB_MPC_EXT_MAX_STEPS * MPC_TICKS_PER_STEP)

static void lane_clear(TbMpcLane *l) {
    memset(l, 0, sizeof *l);
    l->length = 16;
    for (int s = 0; s < TB_MPC_EXT_MAX_STEPS; ++s) {
        l->step[s].count = 0;
        for (int v = 0; v < TB_MPC_EXT_MAX_VOICES; ++v) l->step[s].voice[v].note = -1;
    }
}

static int clamp_i(int v, int lo, int hi) {
    return v < lo ? lo : v > hi ? hi : v;
}

static int contains_ci(const char *haystack, const char *needle) {
    if (!haystack || !needle || !*needle) return 0;
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

void tb_mpc_ext_pack_clip(uint32_t mpc_col, int has_clip, uint32_t state,
                          int64_t len_ticks, const TbMpcRawNote *notes,
                          uint32_t note_count, TbMpcLane *out_lane) {
    lane_clear(out_lane);
    out_lane->valid = 1;
    out_lane->mpc_col = mpc_col;
    out_lane->has_clip = (uint8_t)(has_clip ? 1 : 0);
    out_lane->state = state;
    out_lane->note_count = note_count;

    int steps = 16;
    if (len_ticks > 0) {
        if (len_ticks > MPC_GRID_TICKS) {
            out_lane->view_only |= TB_MPC_VIEW_ONLY_LEN;
            len_ticks = MPC_GRID_TICKS;
        }
        int64_t rounded = (len_ticks + (MPC_TICKS_PER_STEP / 2)) / MPC_TICKS_PER_STEP;
        if (rounded < 1) rounded = 1;
        if (rounded > TB_MPC_EXT_MAX_STEPS) rounded = TB_MPC_EXT_MAX_STEPS;
        steps = (int)rounded;
    }
    out_lane->length = (uint8_t)steps;

    uint32_t overflow = 0;
    for (uint32_t i = 0; i < note_count; ++i) {
        const TbMpcRawNote *rn = &notes[i];
        if (rn->tick >= MPC_GRID_TICKS - MPC_TICKS_PER_STEP / 2) {
            out_lane->view_only |= TB_MPC_VIEW_ONLY_LEN;
            continue;
        }
        int s = rn->tick >= 0 ? (int)(rn->tick + MPC_TICKS_PER_STEP / 2) / MPC_TICKS_PER_STEP : 0;

        TbMpcCell *cell = &out_lane->step[s];
        if (cell->count >= TB_MPC_EXT_MAX_VOICES) {
            if (cell->overflow < 255) cell->overflow++;
            overflow++;
            continue;
        }

        int64_t off_ticks = rn->tick - (int64_t)s * MPC_TICKS_PER_STEP;
        int tick_off = clamp_i((int)off_ticks, -120, 119);
        int timing_pct = clamp_i((int)lround((double)tick_off * 100.0 / (double)MPC_TICKS_PER_STEP), -50, 50);
        int gate_pct = rn->length > 0
            ? clamp_i((int)lround((double)rn->length * 100.0 / (double)MPC_TICKS_PER_STEP), 1, 3200)
            : 100;

        TbMpcVoice v;
        memset(&v, 0, sizeof v);
        v.note = (int16_t)(rn->note & 0x7fu);
        v.velocity = rn->vel ? rn->vel : 1;
        v.gate = (uint16_t)gate_pct;
        v.prob = rn->prob <= 100 ? rn->prob : 100;
        v.timing = (int8_t)timing_pct;
        v.timing_set = (uint8_t)(tick_off != 0 ? 1 : 0);
        v.tick_off = (int16_t)tick_off;
        v.len_ticks = (uint16_t)clamp_i((int)(rn->length > 0 ? rn->length : MPC_TICKS_PER_STEP), 1, 65535);

        /* Insert sorted ascending by pitch so voice[0] is always the lowest/root note. */
        unsigned pos = cell->count;
        while (pos > 0 && cell->voice[pos - 1].note > v.note) {
            cell->voice[pos] = cell->voice[pos - 1];
            pos--;
        }
        cell->voice[pos] = v;
        cell->count++;
    }
    out_lane->overflow = overflow;
}

unsigned tb_mpc_euclid_fill(TbMpcLane *lane, int length, int pulses, int rotate, int note,
                            int velocity, int gate_pct, int layer, unsigned *added) {
    unsigned skipped = 0, wrote = 0;
    length = clamp_i(length, 1, TB_MPC_EXT_MAX_STEPS);
    pulses = clamp_i(pulses, 0, length);
    rotate %= length; if (rotate < 0) rotate += length;
    for (int i = 0; i < length; ++i) {
        int pos = (i - rotate + length) % length;
        int on = pulses && ((pos * pulses) % length < pulses);
        TbMpcCell *mc = &lane->step[i];
        if (!layer) {
            memset(mc, 0, sizeof *mc);
            for (int k = 0; k < TB_MPC_EXT_MAX_VOICES; ++k) mc->voice[k].note = -1;
        }
        if (!on) continue;
        int present = 0;
        for (unsigned k = 0; k < mc->count; ++k) if (mc->voice[k].note == note) present = 1;
        if (present) continue;
        if (mc->count >= TB_MPC_EXT_MAX_VOICES) { ++skipped; continue; }
        TbMpcVoice v;
        memset(&v, 0, sizeof v);
        v.note = (int16_t)clamp_i(note, 0, 127);
        v.velocity = (uint8_t)clamp_i(velocity, 1, 127);
        v.gate = (uint16_t)clamp_i(gate_pct, 1, 3200);
        v.prob = 100;
        unsigned pos2 = mc->count;
        while (pos2 > 0 && mc->voice[pos2 - 1].note > v.note) { mc->voice[pos2] = mc->voice[pos2 - 1]; --pos2; }
        mc->voice[pos2] = v;
        mc->count++;
        ++wrote;
    }
    if (added) *added = wrote;
    return skipped;
}

/* --------------------------------------------------------------------------
 * Unix domain socket client I/O (runs ONLY on the low-priority poller thread)
 * -------------------------------------------------------------------------- */
static void close_sock(TbMpcExt *c) {
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
}

static int ensure_connected(TbMpcExt *c) {
    if (c->fd >= 0) return 1;
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return 0;

    struct timeval tv = { 0, 500000 }; /* 500 ms timeout */
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
#ifdef SO_NOSIGPIPE
    { int one = 1; setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one); }
#endif

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", c->sock_path);

    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(fd);
        return 0;
    }
    c->fd = fd;
    return 1;
}

static int send_line(int fd, const char *s) {
    size_t len = strlen(s), sent = 0;
#ifdef MSG_NOSIGNAL
    int flags = MSG_NOSIGNAL;
#else
    int flags = 0;
#endif
    while (sent < len) {
        ssize_t n = send(fd, s + sent, len - sent, flags);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 0;
        }
        if (n == 0) return 0;
        sent += (size_t)n;
    }
    return 1;
}

static int recv_line(int fd, char *buf, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap) {
        char ch = 0;
        ssize_t r = recv(fd, &ch, 1, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return n > 0 ? (int)n : -1;
        if (ch == '\n') break;
        if (ch != '\r') buf[n++] = ch;
    }
    buf[n] = '\0';
    return (int)n;
}

static int parse_u32_kv(const char *line, const char *key, uint32_t *out) {
    const char *p = strstr(line, key);
    if (!p) return 0;
    p += strlen(key);
    char *end = NULL;
    unsigned long v = strtoul(p, &end, 10);
    if (end == p) return 0;
    *out = (uint32_t)v;
    return 1;
}

static int parse_i32_kv(const char *line, const char *key, int32_t *out) {
    const char *p = strstr(line, key);
    if (!p) return 0;
    p += strlen(key);
    char *end = NULL;
    long v = strtol(p, &end, 10);
    if (end == p) return 0;
    *out = (int32_t)v;
    return 1;
}

static int parse_i64_kv(const char *line, const char *key, int64_t *out) {
    const char *p = strstr(line, key);
    if (!p) return 0;
    p += strlen(key);
    char *end = NULL;
    long long v = strtoll(p, &end, 10);
    if (end == p) return 0;
    *out = (int64_t)v;
    return 1;
}

static void parse_str_kv(const char *line, const char *key, char *out, size_t cap) {
    const char *p = strstr(line, key);
    if (!p || cap < 2) return;
    p += strlen(key);
    size_t i = 0;
    while (p[i] && p[i] != ' ' && p[i] != '\t' && i + 1 < cap) {
        out[i] = p[i];
        i++;
    }
    out[i] = '\0';
}

static void parse_quoted_kv(const char *line, const char *key, char *out, size_t cap) {
    if (!out || cap < 2) return;
    out[0] = '\0';
    const char *p = strstr(line, key);
    if (!p) return;
    p += strlen(key);
    if (*p != '"') return;
    p++;
    size_t i = 0;
    while (p[i] && p[i] != '"' && i + 1 < cap) {
        out[i] = p[i];
        i++;
    }
    out[i] = '\0';
}

typedef struct {
    int  present;
    int  skip;    /* 1 for audio tracks and TrackBoy's own host track */
    int  is_self; /* 1 for TrackBoy's own host track */
    char type[12];
    char name[32];
    char plugin[32];
} TrackMeta;

typedef struct {
    int      present;
    uint32_t state;
    uint32_t notes;
    int64_t  len_ticks;
    int64_t  loop_len_ticks; /* -1 with older bridges */
} ListedSlot;

static int64_t unlooped_clip_length(int64_t sequence_ticks, const TbMpcRawNote *notes,
                                    uint32_t count) {
    if (sequence_ticks <= MPC_GRID_TICKS) return sequence_ticks;
    const int64_t bar_ticks = 16 * MPC_TICKS_PER_STEP;
    int64_t end = bar_ticks;
    for (uint32_t i = 0; i < count; ++i) {
        const TbMpcRawNote *note = &notes[i];
        int64_t tick = note->tick > 0 ? note->tick : 0;
        /* Include the rounded step and the note's full duration. */
        int64_t duration = note->length > MPC_TICKS_PER_STEP / 2
            ? note->length : MPC_TICKS_PER_STEP / 2 + 1;
        if (tick >= MPC_GRID_TICKS || duration > MPC_GRID_TICKS - tick) return MPC_GRID_TICKS + 1;
        if (tick + duration > end) end = tick + duration;
    }
    return (end + bar_ticks - 1) / bar_ticks * bar_ticks;
}

static int read_clip_notes(int fd, uint32_t col, uint32_t row,
                           TbMpcRawNote *out, uint32_t cap, uint32_t *out_count) {
    char cmd[64], line[256];
    snprintf(cmd, sizeof cmd, "READ %u %u\n", col, row);
    if (!send_line(fd, cmd)) return 0;

    uint32_t n = 0;
    while (1) {
        if (recv_line(fd, line, sizeof line) < 0) return 0;
        if (!strncmp(line, "END", 3)) break;
        if (!strncmp(line, "ERR", 3)) return 1;
        if (!strncmp(line, "NOTE ", 5) && n < cap) {
            int64_t tick = 0, len = 240;
            uint32_t note = 0, vel = 100, prob = 100;
            if (parse_i64_kv(line, "tick=", &tick) &&
                parse_u32_kv(line, "note=", &note)) {
                (void)parse_u32_kv(line, "vel=", &vel);
                (void)parse_i64_kv(line, "len=", &len);
                (void)parse_u32_kv(line, "prob=", &prob);
                out[n].tick = tick;
                out[n].length = len;
                out[n].note = (uint8_t)(note & 0x7fu);
                out[n].vel = (uint8_t)(vel > 127 ? 127 : vel);
                out[n].prob = (uint8_t)(prob > 100 ? 100 : prob);
                n++;
            }
        }
    }
    *out_count = n;
    return 1;
}

typedef struct {
    int      valid;
    uint32_t epoch;
    uint32_t rev;
    uint32_t row;
} PollCache;

static uint64_t ext_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int caps_has_token(const char *line, const char *token) {
    char caps[192];
    parse_str_kv(line, "caps=", caps, sizeof caps);
    if (!caps[0]) return 0;
    size_t tlen = strlen(token);
    const char *p = caps;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == tlen && strncmp(p, token, tlen) == 0) return 1;
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

static int parse_hex_u32_kv(const char *line, const char *key, uint32_t *out) {
    const char *p = strstr(line, key);
    if (!p) return 0;
    p += strlen(key);
    char *end = NULL;
    unsigned long v = strtoul(p, &end, 0);
    if (end == p) return 0;
    *out = (uint32_t)v;
    return 1;
}

static void poll_focus_cmd(TbMpcExt *c) {
    char line[512];
    if (!send_line(c->fd, "FOCUS\n") || recv_line(c->fd, line, sizeof line) < 0) {
        return;
    }
    if (strncmp(line, "OK ", 3) != 0) return;
    TbMpcFocus f;
    memset(&f, 0, sizeof f);
    f.col = -1;
    (void)parse_hex_u32_kv(line, "mode=", &f.mode);
    (void)parse_i32_kv(line, "modal=", &f.modal);
    (void)parse_i32_kv(line, "col=", &f.col);
    (void)parse_u32_kv(line, "epoch=", &f.epoch);
    parse_quoted_kv(line, "plugin=", f.plugin, sizeof f.plugin);
    f.ts_ms = ext_monotonic_ms();
    f.valid = 1;
    pthread_mutex_lock(&c->lock);
    c->focus = f;
    pthread_mutex_unlock(&c->lock);
}

/* Returns: 1 = refreshed *next, 2 = unchanged (keep existing snap), 0 = offline/error */
static int poll_once(TbMpcExt *c, PollCache *cache, TbMpcExtSnap *next) {
    if (!ensure_connected(c)) return 0;

    char line[512];
    if (!send_line(c->fd, "HELLO\n") || recv_line(c->fd, line, sizeof line) < 0) {
        close_sock(c);
        if (!ensure_connected(c)) return 0;
        if (!send_line(c->fd, "HELLO\n") || recv_line(c->fd, line, sizeof line) < 0) {
            close_sock(c);
            return 0;
        }
    }
    if (strncmp(line, "OK ", 3) != 0) return 0;

    uint32_t proto = 1, epoch = 0, rev = 0, ready = 0, mpc_cols = 0, mpc_rows = 0;
    int32_t sel_col = -1, sel_row = -1;
    char fw[24] = "";
    char project_name[48] = "";
    (void)parse_u32_kv(line, "proto=", &proto);
    (void)parse_u32_kv(line, "epoch=", &epoch);
    (void)parse_u32_kv(line, "rev=", &rev);
    (void)parse_u32_kv(line, "ready=", &ready);
    (void)parse_u32_kv(line, "cols=", &mpc_cols);
    (void)parse_u32_kv(line, "rows=", &mpc_rows);
    (void)parse_i32_kv(line, "sel_col=", &sel_col);
    (void)parse_i32_kv(line, "sel_row=", &sel_row);
    parse_str_kv(line, "fw=", fw, sizeof fw);
    parse_quoted_kv(line, "project=", project_name, sizeof project_name);
    if (!project_name[0]) parse_str_kv(line, "project=", project_name, sizeof project_name);
    int has_focus = caps_has_token(line, "focus");
    atomic_store_explicit(&c->has_focus, has_focus, memory_order_release);
    if (!ready) return 0;

    if (has_focus) {
        poll_focus_cmd(c);
    } else {
        pthread_mutex_lock(&c->lock);
        c->focus.valid = 0;
        pthread_mutex_unlock(&c->lock);
    }

    unsigned target_row = atomic_load_explicit(&c->target_row, memory_order_relaxed);
    if (target_row > 7u) target_row = 7u;

    /* Fast path on v2 bridge: single change counter check -> zero TRACKS/LIST/READ! */
    if (proto >= 2u && rev > 0u && cache->valid &&
        cache->epoch == epoch && cache->rev == rev && cache->row == target_row) {
        return 2;
    }

    memset(next, 0, sizeof *next);
    next->proto = proto;
    next->epoch = epoch;
    next->rev = rev;
    next->mpc_cols = mpc_cols;
    next->mpc_rows = mpc_rows;
    next->sel_col = sel_col;
    next->sel_row = sel_row;
    next->row = target_row;
    snprintf(next->fw, sizeof next->fw, "%s", fw);
    snprintf(next->project_name, sizeof next->project_name, "%s", project_name);
    for (int i = 0; i < TB_MPC_EXT_MAX_COLS; ++i) lane_clear(&next->lane[i]);

    TrackMeta meta[TB_MPC_EXT_MAX_TRACKS];
    memset(meta, 0, sizeof meta);
    uint32_t tracks_seen = 0;

    if (proto >= 2u) {
        if (!send_line(c->fd, "TRACKS\n")) { close_sock(c); return 0; }
        while (1) {
            if (recv_line(c->fd, line, sizeof line) < 0) { close_sock(c); return 0; }
            if (!strncmp(line, "END", 3)) break;
            if (!strncmp(line, "ERR", 3)) break;
            if (!strncmp(line, "TRACK ", 6)) {
                uint32_t col = 0;
                if (!parse_u32_kv(line, "col=", &col) || col >= TB_MPC_EXT_MAX_TRACKS) continue;
                meta[col].present = 1;
                if (col + 1u > tracks_seen) tracks_seen = col + 1u;
                parse_str_kv(line, "type=", meta[col].type, sizeof meta[col].type);
                parse_quoted_kv(line, "name=", meta[col].name, sizeof meta[col].name);
                parse_quoted_kv(line, "plugin=", meta[col].plugin, sizeof meta[col].plugin);
                int is_self = contains_ci(meta[col].plugin, "TrackBoy") ||
                              contains_ci(meta[col].plugin, "TrackerBoy") ||
                              contains_ci(meta[col].name, "TrackBoy") ||
                              contains_ci(meta[col].name, "TrackerBoy");
                if (is_self) {
                    meta[col].is_self = 1;
                    meta[col].skip = 1;
                } else if (strcmp(meta[col].type, "audio") == 0) {
                    meta[col].skip = 1;
                }
            }
        }
    }

    if (!send_line(c->fd, "LIST\n")) { close_sock(c); return 0; }

    ListedSlot row_slots[TB_MPC_EXT_MAX_TRACKS];
    ListedSlot row0_slots[TB_MPC_EXT_MAX_TRACKS];
    memset(row_slots, 0, sizeof row_slots);
    memset(row0_slots, 0, sizeof row0_slots);

    while (1) {
        if (recv_line(c->fd, line, sizeof line) < 0) { close_sock(c); return 0; }
        if (!strncmp(line, "END", 3)) break;
        if (!strncmp(line, "ERR", 3)) return 0;
        if (!strncmp(line, "CLIP ", 5)) {
            uint32_t col = 0, row = 0, st = 0, notes = 0;
            int64_t len = 0, loop_len = -1;
            if (!parse_u32_kv(line, "col=", &col) || !parse_u32_kv(line, "row=", &row)) continue;
            (void)parse_u32_kv(line, "state=", &st);
            (void)parse_u32_kv(line, "notes=", &notes);
            (void)parse_i64_kv(line, " len=", &len);
            if (row == 0u) (void)parse_i64_kv(line, " loop_len=", &loop_len);
            if (col < TB_MPC_EXT_MAX_TRACKS) {
                if (row == target_row) {
                    row_slots[col].present = 1;
                    row_slots[col].state = st;
                    row_slots[col].notes = notes;
                    row_slots[col].len_ticks = len;
                    row_slots[col].loop_len_ticks = loop_len;
                }
                if (row == 0u) {
                    row0_slots[col].present = 1;
                    row0_slots[col].state = st;
                    row0_slots[col].notes = notes;
                    row0_slots[col].len_ticks = len;
                }
            }
        }
    }

    TbMpcRawNote *raw = c->read_scratch;
    if (!raw) return 0;
    uint32_t max_tracks = tracks_seen > mpc_cols ? tracks_seen : mpc_cols;
    if (max_tracks > TB_MPC_EXT_MAX_TRACKS) max_tracks = TB_MPC_EXT_MAX_TRACKS;

    /* Cache any stray notes recorded on TrackBoy's own host track (row 0) so playback
     * of the host track never gets self-recorded into another track. Zero RPCs when empty. */
    for (uint32_t col = 0; col < max_tracks; ++col) {
        if (!meta[col].is_self) continue;
        if (row0_slots[col].present && row0_slots[col].notes > 0) {
            uint32_t nself = 0;
            if (!read_clip_notes(c->fd, col, 0u, raw, TB_MPC_EXT_MAX_SELF, &nself)) {
                close_sock(c);
                return 0;
            }
            next->self_len_ticks = row0_slots[col].len_ticks > 0 ? row0_slots[col].len_ticks : 3840;
            for (uint32_t i = 0; i < nself && next->self_note_count < TB_MPC_EXT_MAX_SELF; ++i) {
                TbMpcSelfNote *sn = &next->self_note[next->self_note_count++];
                sn->tick = raw[i].tick;
                sn->note = raw[i].note;
                sn->vel = raw[i].vel;
            }
        }
        break;
    }

    uint32_t out_idx = 0;
    for (uint32_t col = 0; col < max_tracks && out_idx < TB_MPC_EXT_MAX_COLS; ++col) {
        if (tracks_seen > 0 && !meta[col].present) continue;
        if (meta[col].skip) continue;
        if (row_slots[col].present) next->row_clips++;

        uint32_t nread = 0;
        if (row_slots[col].present && row_slots[col].notes > 0) {
            if (!read_clip_notes(c->fd, col, target_row, raw, TB_MPC_EXT_MAX_NOTES, &nread)) {
                close_sock(c);
                return 0;
            }
        }
        TbMpcLane *packed = &next->lane[out_idx];
        const ListedSlot *slot = &row_slots[col];
        int64_t len_ticks = slot->len_ticks;
        int follows_sequence = slot->present && target_row == 0u && slot->loop_len_ticks == 0;
        if (follows_sequence) len_ticks = unlooped_clip_length(len_ticks, raw, nread);
        if (slot->loop_len_ticks > 0) len_ticks = slot->loop_len_ticks;
        tb_mpc_ext_pack_clip(col, slot->present, slot->state, len_ticks, raw, nread, packed);
        packed->follows_sequence = (uint8_t)follows_sequence;
        if (row_slots[col].present && row_slots[col].notes > nread) {
            packed->view_only |= TB_MPC_VIEW_ONLY_NOTES;
            packed->note_count = row_slots[col].notes;
        }
        /* Pick the most helpful label: prefer Plugin name if track name is generic "Plugin ..." */
        const char *label = meta[col].name;
        if (meta[col].plugin[0] &&
            (!label[0] || strncmp(label, "Plugin ", 7) == 0)) {
            label = meta[col].plugin;
        }
        snprintf(packed->track_type, sizeof packed->track_type, "%s",
                 meta[col].type[0] ? meta[col].type : "track");
        if (label && label[0]) {
            snprintf(packed->track_name, sizeof packed->track_name, "%s", label);
        } else {
            snprintf(packed->track_name, sizeof packed->track_name, "Track %u", col + 1u);
        }
        next->total_overflow += packed->overflow;
        out_idx++;
    }
    next->lane_count = out_idx;
    next->connected = 1;

    cache->valid = 1;
    cache->epoch = epoch;
    cache->rev = rev;
    cache->row = target_row;
    return 1;
}

static int exec_write_op(TbMpcExt *c, const TbMpcWriteOp *op, const TbMpcRawNote *batch) {
    if (!ensure_connected(c)) return 0;
    if (op->kind == TB_MPC_OP_REPLACE_CLIP || op->kind == TB_MPC_OP_REPLACE_REGION) {
        char hdr[160], resp[256];
        uint32_t total = op->batch_count <= TB_MPC_EXT_MAX_NOTES ? op->batch_count : TB_MPC_EXT_MAX_NOTES;
        if (total > 0 && !batch) return 0;
        /* Split >512-note writes client-side to respect bridge CB_MAX_BATCH_NOTES (512):
         * chunk 0 deletes [del_t0, del_t1) and writes up to 512 notes; subsequent chunks
         * use an empty delete window [0, 0) to append remaining notes. */
        uint32_t off = 0;
        do {
            uint32_t chunk = total - off;
            if (chunk > TB_MPC_EXT_BATCH_LIMIT) chunk = TB_MPC_EXT_BATCH_LIMIT;
            int64_t t0 = (off == 0) ? op->del_t0 : 0;
            int64_t t1 = (off == 0) ? op->del_t1 : 0;
            if (op->if_epoch)
                snprintf(hdr, sizeof hdr, "REPLACE %u %u -1 %" PRId64 " %" PRId64 " %u if_epoch=%u\n",
                         op->col, op->row, t0, t1, chunk, op->if_epoch);
            else
                snprintf(hdr, sizeof hdr, "REPLACE %u %u -1 %" PRId64 " %" PRId64 " %u\n",
                         op->col, op->row, t0, t1, chunk);
            int chunk_ok = 0;
            for (int attempt = 0; attempt < 2; ++attempt) {
                if (!ensure_connected(c)) return 0;
                int ok = send_line(c->fd, hdr);
                for (uint32_t i = 0; ok && i < chunk; ++i) {
                    const TbMpcRawNote *a = &batch[off + i];
                    char nl[96];
                    snprintf(nl, sizeof nl, "%u %" PRId64 " %u %" PRId64 " %u\n",
                             (unsigned)a->note, a->tick,
                             (unsigned)(a->vel ? a->vel : 1),
                             a->length > 0 ? a->length : 240,
                             (unsigned)(a->prob <= 100 ? a->prob : 100));
                    ok = send_line(c->fd, nl);
                }
                if (ok && recv_line(c->fd, resp, sizeof resp) >= 0) {
                    if (strncmp(resp, "OK", 2) == 0) { chunk_ok = 1; break; }
                    return 0;
                }
                close_sock(c);
            }
            if (!chunk_ok) return 0;
            off += chunk;
        } while (off < total);
        return 1;
    }
    char cmd[512], resp[256];
    if (op->kind == TB_MPC_OP_CLEAR) {
        if (op->if_epoch)
            snprintf(cmd, sizeof cmd, "CLEAR %u %u if_epoch=%u\n", op->col, op->row, op->if_epoch);
        else
            snprintf(cmd, sizeof cmd, "CLEAR %u %u\n", op->col, op->row);
    } else if (op->kind == TB_MPC_OP_SET_LEN) {
        if (op->if_epoch)
            snprintf(cmd, sizeof cmd, "SET_LEN %u %u %" PRId64 " if_epoch=%u\n",
                     op->col, op->row, op->len_ticks, op->if_epoch);
        else
            snprintf(cmd, sizeof cmd, "SET_LEN %u %u %" PRId64 "\n",
                     op->col, op->row, op->len_ticks);
    } else if (op->kind == TB_MPC_OP_REPLACE) {
        unsigned cnt = op->add_count <= TB_MPC_EXT_MAX_VOICES ? op->add_count : TB_MPC_EXT_MAX_VOICES;
        int n = 0;
        if (op->if_epoch)
            n = snprintf(cmd, sizeof cmd, "REPLACE %u %u %d %" PRId64 " %" PRId64 " %u if_epoch=%u\n",
                         op->col, op->row, (int)op->del_note, op->del_t0, op->del_t1,
                         cnt, op->if_epoch);
        else
            n = snprintf(cmd, sizeof cmd, "REPLACE %u %u %d %" PRId64 " %" PRId64 " %u\n",
                         op->col, op->row, (int)op->del_note, op->del_t0, op->del_t1,
                         cnt);
        for (unsigned i = 0; i < cnt && n > 0 && (size_t)n < sizeof cmd; ++i) {
            const TbMpcRawNote *a = &op->add[i];
            int w = snprintf(cmd + n, sizeof cmd - (size_t)n, "%u %" PRId64 " %u %" PRId64 " %u\n",
                             (unsigned)a->note, a->tick,
                             (unsigned)(a->vel ? a->vel : 1),
                             a->length > 0 ? a->length : 240,
                             (unsigned)(a->prob <= 100 ? a->prob : 100));
            if (w <= 0) break;
            n += w;
        }
    } else if (op->kind == TB_MPC_OP_PLAY_TOGGLE) {
        snprintf(cmd, sizeof cmd, "PLAY_TOGGLE\n");
    } else {
        return 1;
    }

    if (!send_line(c->fd, cmd) || recv_line(c->fd, resp, sizeof resp) < 0) {
        close_sock(c);
        if (!ensure_connected(c)) return 0;
        if (!send_line(c->fd, cmd) || recv_line(c->fd, resp, sizeof resp) < 0) {
            close_sock(c);
            return 0;
        }
    }
    return strncmp(resp, "OK", 2) == 0;
}

static int drain_write_queue(TbMpcExt *c, uint32_t *drained_seq) {
    int executed = 0;
    for (;;) {
        TbMpcWriteOp op;
        int have = 0;
        pthread_mutex_lock(&c->q_lock);
        if (c->q_count > 0) {
            op = c->q[c->q_head];
            c->q_head = (c->q_head + 1u) % TB_MPC_EXT_WRITE_Q;
            c->q_count--;
            if (op.batch_count > 0 && c->note_pool && c->write_scratch) {
                uint32_t cnt = op.batch_count <= TB_MPC_EXT_MAX_NOTES ? op.batch_count : TB_MPC_EXT_MAX_NOTES;
                for (uint32_t i = 0; i < cnt; ++i) {
                    c->write_scratch[i] = c->note_pool[(op.pool_off + i) % TB_MPC_EXT_NOTE_POOL];
                }
                c->pool_head = (c->pool_head + op.batch_count) % TB_MPC_EXT_NOTE_POOL;
                c->pool_used = c->pool_used >= op.batch_count ? c->pool_used - op.batch_count : 0;
            }
            have = 1;
        }
        pthread_mutex_unlock(&c->q_lock);
        if (!have) break;
        (void)exec_write_op(c, &op, op.batch_count > 0 ? c->write_scratch : NULL);
        if (drained_seq) *drained_seq = op.seq;
        executed++;
    }
    return executed;
}

static void wait_next_tick(TbMpcExt *c, int ms, int check_row, unsigned polled_row) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }

    pthread_mutex_lock(&c->q_lock);
    if (atomic_load_explicit(&c->running, memory_order_relaxed) && c->q_count == 0 &&
        (!check_row || atomic_load_explicit(&c->target_row, memory_order_relaxed) == polled_row)) {
        pthread_cond_timedwait(&c->wake_cond, &c->q_lock, &ts);
    }
    pthread_mutex_unlock(&c->q_lock);
}

static void *poll_thread(void *arg) {
    TbMpcExt *c = arg;
    TbMpcExtSnap *next = c->poll_scratch;
    if (!next) return NULL;
    PollCache cache;
    memset(&cache, 0, sizeof cache);
    uint32_t drained_seq = 0;
    int fail_streak = 0;

    while (atomic_load_explicit(&c->running, memory_order_relaxed)) {
        int drained = drain_write_queue(c, &drained_seq);
        uint32_t synced = atomic_load_explicit(&c->snap_write_seq, memory_order_relaxed);
        if (drained > 0 || drained_seq != synced) {
            cache.valid = 0; /* force immediate readback after any queued edit */
        }

        int res = poll_once(c, &cache, next);
        int retry_fast = 0;
        if (res == 0) {
            cache.valid = 0;
            fail_streak++;
            int was_active = atomic_load_explicit(&c->active, memory_order_relaxed) != 0;
            if (!was_active || fail_streak >= 3) {
                memset(next, 0, sizeof *next);
                pthread_mutex_lock(&c->lock);
                int changed = c->snap.connected != 0;
                if (changed) c->snap = *next;
                c->focus.valid = 0;
                pthread_mutex_unlock(&c->lock);
                atomic_store_explicit(&c->has_focus, 0, memory_order_release);
                atomic_store_explicit(&c->active, 0, memory_order_release);
                if (changed) atomic_fetch_add_explicit(&c->generation, 1u, memory_order_release);
            } else {
                retry_fast = 1;
            }
        } else if (res == 1) {
            fail_streak = 0;
            pthread_mutex_lock(&c->lock);
            int changed = memcmp(&c->snap, next, sizeof *next) != 0;
            if (changed) c->snap = *next;
            pthread_mutex_unlock(&c->lock);
            atomic_store_explicit(&c->active, 1, memory_order_release);
            if (changed || drained_seq != synced)
                atomic_fetch_add_explicit(&c->generation, 1u, memory_order_release);
            atomic_store_explicit(&c->snap_write_seq, drained_seq, memory_order_release);
        } else {
            fail_streak = 0;
            atomic_store_explicit(&c->active, 1, memory_order_release);
            atomic_store_explicit(&c->snap_write_seq, drained_seq, memory_order_release);
        }
        if (drained > 0) {
            atomic_fetch_sub_explicit(&c->pending_writes, (unsigned)drained, memory_order_release);
        }

        /* 10 Hz (100 ms) when FOCUS is active, ~5 Hz (200 ms) otherwise, 100 ms during disconnect debounce,
         * 1 Hz (1000 ms) backoff when bridge absent; wakes immediately on edits/row switches. */
        int sleep_ms = res > 0 ? (atomic_load_explicit(&c->has_focus, memory_order_relaxed) ? 100 : 200)
                               : retry_fast ? 100 : 1000;
        wait_next_tick(c, sleep_ms, res > 0, cache.valid ? cache.row : 0u);
    }
    close_sock(c);
    return NULL;
}

void tb_mpc_ext_init(TbMpcExt *c) {
    memset(c, 0, sizeof *c);
    c->fd = -1;
    c->poll_scratch = calloc(1, sizeof *c->poll_scratch);
    c->read_scratch = calloc(TB_MPC_EXT_MAX_NOTES, sizeof *c->read_scratch);
    c->write_scratch = calloc(TB_MPC_EXT_MAX_NOTES, sizeof *c->write_scratch);
    c->note_pool = calloc(TB_MPC_EXT_NOTE_POOL, sizeof *c->note_pool);
    pthread_mutex_init(&c->lock, NULL);
    pthread_mutex_init(&c->q_lock, NULL);
    pthread_cond_init(&c->wake_cond, NULL);
    atomic_store_explicit(&c->target_row, 0u, memory_order_relaxed); /* Pattern 1 = Row 0 (Main) */
    atomic_store_explicit(&c->active, 0, memory_order_relaxed);
    atomic_store_explicit(&c->generation, 0u, memory_order_relaxed);
    atomic_store_explicit(&c->pending_writes, 0u, memory_order_relaxed);
    atomic_store_explicit(&c->write_seq, 0u, memory_order_relaxed);
    atomic_store_explicit(&c->snap_write_seq, 0u, memory_order_relaxed);

    const char *path = TB_MPC_EXT_SOCK_DEFAULT;
#ifdef TB_TEST
    const char *env = getenv("TB_MPC_EXT_SOCK");
    if (env && *env) path = env;
#endif
    snprintf(c->sock_path, sizeof c->sock_path, "%s", path);

    if (!c->poll_scratch || !c->read_scratch || !c->write_scratch || !c->note_pool) return;
    atomic_store_explicit(&c->running, 1, memory_order_relaxed);
    pthread_attr_t attr;
    if (pthread_attr_init(&attr) == 0) {
        pthread_attr_setstacksize(&attr, 256u * 1024u);
        if (pthread_create(&c->thread, &attr, poll_thread, c) == 0) c->threaded = 1;
        pthread_attr_destroy(&attr);
    } else if (pthread_create(&c->thread, NULL, poll_thread, c) == 0) {
        c->threaded = 1;
    }
}

void tb_mpc_ext_close(TbMpcExt *c) {
    pthread_mutex_lock(&c->q_lock);
    atomic_store_explicit(&c->running, 0, memory_order_relaxed);
    pthread_cond_signal(&c->wake_cond);
    pthread_mutex_unlock(&c->q_lock);
    if (c->threaded) {
        pthread_join(c->thread, NULL);
        c->threaded = 0;
    }
    close_sock(c);
    pthread_mutex_lock(&c->q_lock);
    c->q_head = 0;
    c->q_count = 0;
    c->pool_head = 0;
    c->pool_used = 0;
    atomic_store_explicit(&c->pending_writes, 0u, memory_order_relaxed);
    pthread_mutex_unlock(&c->q_lock);
    free(c->poll_scratch);
    free(c->read_scratch);
    free(c->write_scratch);
    free(c->note_pool);
    c->poll_scratch = NULL;
    c->read_scratch = NULL;
    c->write_scratch = NULL;
    c->note_pool = NULL;
    pthread_cond_destroy(&c->wake_cond);
    pthread_mutex_destroy(&c->q_lock);
    pthread_mutex_destroy(&c->lock);
}

void tb_mpc_ext_set_row(TbMpcExt *c, unsigned row) {
    if (row > 7u) row = 7u;
    unsigned prev = atomic_exchange_explicit(&c->target_row, row, memory_order_relaxed);
    if (prev != row) {
        pthread_mutex_lock(&c->q_lock);
        pthread_cond_signal(&c->wake_cond);
        pthread_mutex_unlock(&c->q_lock);
    }
}

int tb_mpc_ext_queue_replace(TbMpcExt *c, uint32_t col, uint32_t row, uint32_t if_epoch,
                             int32_t del_note, int64_t del_t0, int64_t del_t1,
                             unsigned add_count, const TbMpcRawNote *adds) {
    int ok = 0;
    if (add_count > TB_MPC_EXT_MAX_VOICES) add_count = TB_MPC_EXT_MAX_VOICES;
    pthread_mutex_lock(&c->q_lock);
    if (c->q_count < TB_MPC_EXT_WRITE_Q) {
        unsigned tail = (c->q_head + c->q_count) % TB_MPC_EXT_WRITE_Q;
        TbMpcWriteOp *op = &c->q[tail];
        memset(op, 0, sizeof *op);
        op->kind = TB_MPC_OP_REPLACE;
        op->seq = atomic_fetch_add_explicit(&c->write_seq, 1u, memory_order_release) + 1u;
        op->col = col;
        op->row = row;
        op->if_epoch = if_epoch;
        op->del_note = del_note;
        op->del_t0 = del_t0;
        op->del_t1 = del_t1;
        op->add_count = (uint8_t)add_count;
        if (add_count > 0 && adds) {
            memcpy(op->add, adds, add_count * sizeof(TbMpcRawNote));
        }
        c->q_count++;
        atomic_fetch_add_explicit(&c->pending_writes, 1u, memory_order_release);
        pthread_cond_signal(&c->wake_cond);
        ok = 1;
    }
    pthread_mutex_unlock(&c->q_lock);
    return ok;
}

int tb_mpc_ext_queue_clear(TbMpcExt *c, uint32_t col, uint32_t row, uint32_t if_epoch) {
    int ok = 0;
    pthread_mutex_lock(&c->q_lock);
    if (c->q_count < TB_MPC_EXT_WRITE_Q) {
        unsigned tail = (c->q_head + c->q_count) % TB_MPC_EXT_WRITE_Q;
        TbMpcWriteOp *op = &c->q[tail];
        memset(op, 0, sizeof *op);
        op->kind = TB_MPC_OP_CLEAR;
        op->seq = atomic_fetch_add_explicit(&c->write_seq, 1u, memory_order_release) + 1u;
        op->col = col;
        op->row = row;
        op->if_epoch = if_epoch;
        c->q_count++;
        atomic_fetch_add_explicit(&c->pending_writes, 1u, memory_order_release);
        pthread_cond_signal(&c->wake_cond);
        ok = 1;
    }
    pthread_mutex_unlock(&c->q_lock);
    return ok;
}

int tb_mpc_ext_queue_set_len(TbMpcExt *c, uint32_t col, uint32_t row, uint32_t if_epoch,
                             int64_t len_ticks) {
    int ok = 0;
    if (len_ticks < 120) len_ticks = 120;
    pthread_mutex_lock(&c->q_lock);
    if (c->q_count < TB_MPC_EXT_WRITE_Q) {
        unsigned tail = (c->q_head + c->q_count) % TB_MPC_EXT_WRITE_Q;
        TbMpcWriteOp *op = &c->q[tail];
        memset(op, 0, sizeof *op);
        op->kind = TB_MPC_OP_SET_LEN;
        op->seq = atomic_fetch_add_explicit(&c->write_seq, 1u, memory_order_release) + 1u;
        op->col = col;
        op->row = row;
        op->if_epoch = if_epoch;
        op->len_ticks = len_ticks;
        c->q_count++;
        atomic_fetch_add_explicit(&c->pending_writes, 1u, memory_order_release);
        pthread_cond_signal(&c->wake_cond);
        ok = 1;
    }
    pthread_mutex_unlock(&c->q_lock);
    return ok;
}

static int queue_replace_clip(TbMpcExt *c, uint32_t col, uint32_t row, uint32_t if_epoch,
                              int64_t del_t0, int64_t del_t1,
                              const TbMpcRawNote *notes, uint32_t note_count, int region) {
    if (note_count > TB_MPC_EXT_MAX_NOTES) note_count = TB_MPC_EXT_MAX_NOTES;
    if (!notes) note_count = 0;
    int ok = 0;
    pthread_mutex_lock(&c->q_lock);
    if (!c->note_pool) {
        pthread_mutex_unlock(&c->q_lock);
        return 0;
    }
    /* Adjacent whole-clip updates may be combined; selection edits keep their
     * own undo and must not be crossed by a later coalesced update. */
    if (!region && c->q_count) {
        unsigned idx = (c->q_head + c->q_count - 1) % TB_MPC_EXT_WRITE_Q;
        TbMpcWriteOp *prev = &c->q[idx];
        if (prev->kind == TB_MPC_OP_REPLACE_CLIP && prev->col == col && prev->row == row) {
            uint32_t prev_cnt = prev->batch_count;
            if (c->pool_used >= prev_cnt && c->pool_used - prev_cnt + note_count <= TB_MPC_EXT_NOTE_POOL) {
                c->pool_used -= prev_cnt;
                uint32_t tail_off = (c->pool_head + c->pool_used) % TB_MPC_EXT_NOTE_POOL;
                for (uint32_t i = 0; i < note_count; ++i) {
                    c->note_pool[(tail_off + i) % TB_MPC_EXT_NOTE_POOL] = notes[i];
                }
                c->pool_used += note_count;
                prev->seq = atomic_fetch_add_explicit(&c->write_seq, 1u, memory_order_release) + 1u;
                prev->if_epoch = if_epoch;
                prev->del_t0 = del_t0;
                prev->del_t1 = del_t1;
                prev->pool_off = tail_off;
                prev->batch_count = note_count;
                pthread_cond_signal(&c->wake_cond);
                pthread_mutex_unlock(&c->q_lock);
                return 1;
            }
        }
    }
    if (c->q_count < TB_MPC_EXT_WRITE_Q && c->pool_used + note_count <= TB_MPC_EXT_NOTE_POOL) {
        unsigned tail = (c->q_head + c->q_count) % TB_MPC_EXT_WRITE_Q;
        uint32_t tail_off = (c->pool_head + c->pool_used) % TB_MPC_EXT_NOTE_POOL;
        for (uint32_t i = 0; i < note_count; ++i) {
            c->note_pool[(tail_off + i) % TB_MPC_EXT_NOTE_POOL] = notes[i];
        }
        c->pool_used += note_count;
        TbMpcWriteOp *op = &c->q[tail];
        memset(op, 0, sizeof *op);
        op->kind = region ? TB_MPC_OP_REPLACE_REGION : TB_MPC_OP_REPLACE_CLIP;
        op->seq = atomic_fetch_add_explicit(&c->write_seq, 1u, memory_order_release) + 1u;
        op->col = col;
        op->row = row;
        op->if_epoch = if_epoch;
        op->del_note = -1;
        op->del_t0 = del_t0;
        op->del_t1 = del_t1;
        op->pool_off = tail_off;
        op->batch_count = note_count;
        c->q_count++;
        atomic_fetch_add_explicit(&c->pending_writes, 1u, memory_order_release);
        pthread_cond_signal(&c->wake_cond);
        ok = 1;
    }
    pthread_mutex_unlock(&c->q_lock);
    return ok;
}

int tb_mpc_ext_queue_replace_clip(TbMpcExt *c, uint32_t col, uint32_t row, uint32_t if_epoch,
                                  int64_t del_t0, int64_t del_t1,
                                  const TbMpcRawNote *notes, uint32_t note_count) {
    return queue_replace_clip(c, col, row, if_epoch, del_t0, del_t1, notes, note_count, 0);
}

int tb_mpc_ext_queue_replace_region(TbMpcExt *c, uint32_t col, uint32_t row, uint32_t if_epoch,
                                    int64_t del_t0, int64_t del_t1,
                                    const TbMpcRawNote *notes, uint32_t note_count) {
    return queue_replace_clip(c, col, row, if_epoch, del_t0, del_t1, notes, note_count, 1);
}

int tb_mpc_ext_queue_play_toggle(TbMpcExt *c) {
    if (!tb_mpc_ext_active(c)) return 0;
    int ok = 0;
    pthread_mutex_lock(&c->q_lock);
    if (c->q_count < TB_MPC_EXT_WRITE_Q) {
        unsigned idx = (c->q_head + c->q_count) % TB_MPC_EXT_WRITE_Q;
        TbMpcWriteOp *op = &c->q[idx];
        memset(op, 0, sizeof *op);
        op->kind = TB_MPC_OP_PLAY_TOGGLE;
        op->seq = atomic_fetch_add_explicit(&c->write_seq, 1u, memory_order_release) + 1u;
        c->q_count++;
        atomic_fetch_add_explicit(&c->pending_writes, 1u, memory_order_release);
        pthread_cond_signal(&c->wake_cond);
        ok = 1;
    }
    pthread_mutex_unlock(&c->q_lock);
    return ok;
}

int tb_mpc_ext_active(const TbMpcExt *c) {
    return atomic_load_explicit(&c->active, memory_order_acquire) != 0;
}

unsigned tb_mpc_ext_generation(const TbMpcExt *c) {
    return atomic_load_explicit(&c->generation, memory_order_acquire);
}

unsigned tb_mpc_ext_pending_writes(const TbMpcExt *c) {
    return atomic_load_explicit(&c->pending_writes, memory_order_acquire);
}

int tb_mpc_ext_writes_synced(const TbMpcExt *c) {
    uint32_t s = atomic_load_explicit(&c->snap_write_seq, memory_order_acquire);
    uint32_t w = atomic_load_explicit(&c->write_seq, memory_order_acquire);
    return s == w;
}

int tb_mpc_ext_snapshot(TbMpcExt *c, TbMpcExtSnap *out) {
    if (!tb_mpc_ext_active(c)) return 0;
    if (pthread_mutex_trylock(&c->lock) != 0) return 0;
    *out = c->snap;
    pthread_mutex_unlock(&c->lock);
    return out->connected != 0;
}

int tb_mpc_ext_focus(TbMpcExt *c, TbMpcFocus *out) {
    if (!c || !out || !tb_mpc_ext_active(c)) return 0;
    if (!atomic_load_explicit(&c->has_focus, memory_order_acquire)) return 0;
    if (pthread_mutex_trylock(&c->lock) != 0) return 0;
    *out = c->focus;
    pthread_mutex_unlock(&c->lock);
    return out->valid != 0;
}
