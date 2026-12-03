/* End-to-end desktop host: real Open MPC wrapper, TrackerBoy adapter and fake ALSA. */
#include "params.h"
#include "tracker.h"
#include "remote_keys.h"
#include <dlfcn.h>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

typedef struct AEffect AEffect;
typedef intptr_t (*Master)(AEffect *, int32_t, int32_t, intptr_t, void *, float);
struct AEffect {
    int32_t magic;
    intptr_t (*dispatcher)(AEffect *, int32_t, int32_t, intptr_t, void *, float);
    void (*process)(AEffect *, float **, float **, int32_t);
    void (*setParameter)(AEffect *, int32_t, float);
    float (*getParameter)(AEffect *, int32_t);
    int32_t numPrograms, numParams, numInputs, numOutputs, flags;
    intptr_t resvd1, resvd2;
    int32_t initialDelay, realQualities, offQualities;
    float ioRatio;
    void *object, *user;
    int32_t uniqueID, version;
    void (*processReplacing)(AEffect *, float **, float **, int32_t);
    void (*processDoubleReplacing)(AEffect *, double **, double **, int32_t);
    char future[56];
};
typedef struct {
    double samplePos, sampleRate, nanoSeconds, ppqPos, tempo, barStartPos, cycleStartPos, cycleEndPos;
    int32_t numerator, denominator, smpteOffset, smpteRate, samplesToClock, flags;
} TimeInfo;
typedef struct { int32_t type, byteSize, deltaFrames, flags, noteLength, noteOffset;
                 unsigned char midiData[4]; char detune, offVelocity, reserved1, reserved2; } Midi;
typedef struct { int32_t count; intptr_t reserved; Midi *events[2]; } Events;
extern AEffect *VSTPluginMain(Master master);

static TimeInfo time_info;
static int requested_flags;
static int clock_available = 1;

static intptr_t master(AEffect *fx, int32_t op, int32_t index, intptr_t value, void *ptr, float opt) {
    (void)value; (void)ptr;
    if (op == 7) { requested_flags = (int)value; return clock_available ? (intptr_t)&time_info : 0; }
    /* MPC may echo a host automation notification back into setParameter. */
    if (op == 0) fx->setParameter(fx, index, opt);
    return 0;
}

static int param(const char *key) {
    for (int i = 0; i < NPARAMS; ++i) if (!strcmp(PARAMS[i].key, key)) return i;
    fprintf(stderr, "missing parameter %s\n", key); exit(1);
}

static void display(AEffect *fx, const char *key, char *out) {
    memset(out, 0, 64);
    fx->dispatcher(fx, 7, param(key), 0, out, 0);
}

static void wait_display(AEffect *fx, const char *key, const char *expected) {
    char out[64];
    for (int i = 0; i < 100; ++i) {
        display(fx, key, out);
        if (!strcmp(out, expected)) return;
        /* Device-name reads can briefly report offline while the watcher scans. */
        struct timespec delay = {0, 10000000};
        nanosleep(&delay, NULL);
    }
    fprintf(stderr, "%s: expected %s, got %s\n", key, expected, out);
    exit(1);
}

static void input(AEffect *fx, uint8_t status, uint8_t note, uint8_t velocity) {
    Midi m = {0}; m.type = 1; m.byteSize = sizeof m; m.midiData[0] = status; m.midiData[1] = note; m.midiData[2] = velocity;
    Events ev = {1, 0, {&m, NULL}};
    fx->dispatcher(fx, 25, 0, 0, &ev, 0);
}

static void keyboard(AEffect *fx, int command) {
    input(fx, TB_REMOTE_STATUS, TB_REMOTE_CC, TB_REMOTE_PREFIX);
    input(fx, TB_REMOTE_STATUS, TB_REMOTE_CC, command);
}

static void process(AEffect *fx) {
    float left[128], right[128]; float *out[] = {left, right};
    fx->processReplacing(fx, NULL, out, 128);
    for (int i = 0; i < 128; ++i) CHECK(left[i] == 0 && right[i] == 0);
}

static void play_to_ppq(AEffect *fx, double until) {
    double block = 128.0 * time_info.tempo / (60.0 * time_info.sampleRate);
    double pos = time_info.ppqPos + block;
    while (pos < until - 1e-9) {
        time_info.ppqPos = pos;
        process(fx);
        pos += block;
    }
    time_info.ppqPos = until;
    process(fx);
}

/* The MPC rounds normal wheel writes to hundredths and Shift-wheel writes to
 * thousandths, as observed on the One. The host reads back after each tick. */
static void wheel(AEffect *fx, int direction, int shift) {
    float scale = shift ? 1000.0f : 100.0f;
    float current = fx->getParameter(fx, param("row_cursor"));
    float next = roundf((current + direction / scale) * scale) / scale;
    if (next < 0) next = 0;
    if (next > 1) next = 1;
    fx->setParameter(fx, param("row_cursor"), next);
}

typedef struct { int64_t tick, len; int note, vel, prob; } MockMpcNote;
typedef struct {
    unsigned col;
    char type[16];
    char name[32];
    char plugin[32];
} MockMpcTrack;
typedef struct {
    int lfd;
    atomic_int stop;
    pthread_mutex_t mu;
    uint32_t epoch;
    uint32_t rev;
    char project_name[48];
    MockMpcTrack tracks[16];
    int track_count;
    int64_t len_ticks;
    int64_t col_len_ticks[16];
    int report_loop_len;
    int claimed_notes[16];
    uint32_t set_len_calls[16];
    int64_t last_set_len[16];
    uint32_t replace_calls[16];
    uint64_t replace_last_ns[16];
    int reject_next_replace;
    int drop_hellos;
    int offline;
    MockMpcNote notes[64];
    int count;
    int multi_col;
    MockMpcNote col_notes[10][128];
    int col_count[10];
    char path[96];
} NativeMock;

static uint64_t host_mono_ns(void) {
    struct timespec ts = { 0 };
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int nm_send_all(int fd, const char *s) {
    size_t len = strlen(s), off = 0;
    while (off < len) {
        ssize_t w = send(fd, s + off, len - off, 0);
        if (w <= 0) return 0;
        off += (size_t)w;
    }
    return 1;
}

static int nm_read_ln(int fd, atomic_int *stop, char *buf, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap && !atomic_load(stop)) {
        char ch = 0;
        ssize_t r = recv(fd, &ch, 1, 0);
        if (r < 0) { if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue; return -1; }
        if (r == 0) return -1;
        if (ch == '\n') break;
        if (ch != '\r') buf[n++] = ch;
    }
    if (atomic_load(stop)) return -1;
    buf[n] = '\0'; return (int)n;
}

static void *native_mock_main(void *arg) {
    NativeMock *m = arg;
    while (!atomic_load(&m->stop)) {
        struct pollfd pfd = { .fd = m->lfd, .events = POLLIN };
        if (poll(&pfd, 1, 50) <= 0) continue;
        int cfd = accept(m->lfd, NULL, NULL);
        if (cfd < 0) continue;
        struct timeval ctv = { 0, 50000 };
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &ctv, sizeof ctv);
        char line[256];
        while (!atomic_load(&m->stop)) {
            if (nm_read_ln(cfd, &m->stop, line, sizeof line) < 0) break;
            pthread_mutex_lock(&m->mu);
            if (!strcmp(line, "HELLO")) {
                if (m->offline || m->drop_hellos > 0) {
                    if (m->drop_hellos > 0) m->drop_hellos--;
                    nm_send_all(cfd, "ERR offline\n");
                } else {
                    char r[320];
                    uint32_t ep = m->epoch ? m->epoch : 1u;
                    int cols = m->track_count > 0 ? m->track_count : 2;
                    if (m->project_name[0]) {
                        snprintf(r, sizeof r, "OK proto=2 fw=3.10.1.12 caps=native_clips_rw,tracks,epoch,set_len epoch=%u rev=%u project=\"%s\" ready=1 cols=%d rows=9 sel_col=1 sel_row=0 seq_mode=1\n",
                                 ep, m->rev, m->project_name, cols);
                    } else {
                        snprintf(r, sizeof r, "OK proto=2 fw=3.10.1.12 caps=native_clips_rw,tracks,epoch,set_len epoch=%u rev=%u ready=1 cols=%d rows=9 sel_col=1 sel_row=0 seq_mode=1\n",
                                 ep, m->rev, cols);
                    }
                    nm_send_all(cfd, r);
                }
            } else if (!strcmp(line, "TRACKS")) {
                if (m->track_count > 0) {
                    for (int i = 0; i < m->track_count; ++i) {
                        char r[192];
                        snprintf(r, sizeof r, "TRACK col=%u type=%s name=\"%s\" plugin=\"%s\"\n",
                                 m->tracks[i].col, m->tracks[i].type, m->tracks[i].name, m->tracks[i].plugin);
                        nm_send_all(cfd, r);
                    }
                    char ebuf[64];
                    snprintf(ebuf, sizeof ebuf, "END count=%d\n", m->track_count);
                    nm_send_all(cfd, ebuf);
                } else {
                    nm_send_all(cfd, "TRACK col=0 type=plugin name=\"Plugin 001\" plugin=\"TrackBoy\"\nTRACK col=1 type=drum name=\"Drums\" plugin=\"\"\nEND count=2\n");
                }
            } else if (!strcmp(line, "LIST")) {
                if (m->track_count > 0) {
                    for (int i = 0; i < m->track_count; ++i) {
                        char r[128];
                        unsigned c = m->tracks[i].col;
                        int nc = (c < 16 && m->claimed_notes[c] > 0) ? m->claimed_notes[c]
                            : (m->multi_col && c < 10) ? m->col_count[c]
                            : ((c == 1) ? m->count : 0);
                        int64_t loop_len = c < 16 ? m->col_len_ticks[c] : 0;
                        int64_t lt = loop_len > 0 ? loop_len : m->len_ticks;
                        char loop_field[40] = "";
                        if (m->report_loop_len)
                            snprintf(loop_field, sizeof loop_field, " loop_len=%lld", (long long)loop_len);
                        snprintf(r, sizeof r, "CLIP col=%u row=0 state=4 notes=%d len=%lld sel=%d%s\n",
                                 c, nc, (long long)lt, c == 1 ? 1 : 0, loop_field);
                        nm_send_all(cfd, r);
                    }
                    char ebuf[64];
                    snprintf(ebuf, sizeof ebuf, "END count=%d\n", m->track_count);
                    nm_send_all(cfd, ebuf);
                } else {
                    char r[256];
                    int nc = m->claimed_notes[1] > 0 ? m->claimed_notes[1] : m->count;
                    int64_t lt = m->col_len_ticks[1] > 0 ? m->col_len_ticks[1] : m->len_ticks;
                    snprintf(r, sizeof r, "CLIP col=0 row=0 state=4 notes=0 len=3840 sel=0\nCLIP col=1 row=0 state=4 notes=%d len=%lld sel=1\nEND count=2\n", nc, (long long)lt);
                    nm_send_all(cfd, r);
                }
            } else if (!strncmp(line, "READ ", 5)) {
                unsigned rcol = 0, rrow = 0;
                if (m->multi_col && sscanf(line + 5, "%u %u", &rcol, &rrow) == 2 && rcol < 10) {
                    for (int i = 0; i < m->col_count[rcol]; ++i) {
                        char r[128];
                        MockMpcNote *mn = &m->col_notes[rcol][i];
                        snprintf(r, sizeof r, "NOTE tick=%lld note=%d vel=%d len=%lld prob=%d\n",
                                 (long long)mn->tick, mn->note, mn->vel, (long long)mn->len, mn->prob);
                        nm_send_all(cfd, r);
                    }
                    char ebuf[64]; snprintf(ebuf, sizeof ebuf, "END count=%d\n", m->col_count[rcol]); nm_send_all(cfd, ebuf);
                } else if (!strcmp(line, "READ 1 0")) {
                    for (int i = 0; i < m->count; ++i) {
                        char r[128];
                        snprintf(r, sizeof r, "NOTE tick=%lld note=%d vel=%d len=%lld prob=%d\n", (long long)m->notes[i].tick, m->notes[i].note, m->notes[i].vel, (long long)m->notes[i].len, m->notes[i].prob);
                        nm_send_all(cfd, r);
                    }
                    char ebuf[64]; snprintf(ebuf, sizeof ebuf, "END count=%d\n", m->count); nm_send_all(cfd, ebuf);
                } else {
                    nm_send_all(cfd, "END count=0\n");
                }
            } else if (!strncmp(line, "SET_LEN ", 8)) {
                unsigned col = 0, row = 0; long long lt = 3840;
                sscanf(line + 8, "%u %u %lld", &col, &row, &lt);
                if (col < 16) {
                    m->col_len_ticks[col] = lt;
                    m->set_len_calls[col]++;
                    m->last_set_len[col] = lt;
                }
                if (col == 1 && !m->report_loop_len) m->len_ticks = lt;
                m->rev++;
                char r[96]; snprintf(r, sizeof r, "OK len=%lld\n", lt); nm_send_all(cfd, r);
            } else if (!strncmp(line, "CLEAR 1 0", 9)) {
                m->count = 0; m->rev++; nm_send_all(cfd, "OK removed=0\n");
            } else if (!strncmp(line, "REPLACE ", 8)) {
                unsigned col = 0, row = 0; int nf = -1, cnt = 0; long long t0 = 0, t1 = 0;
                sscanf(line + 8, "%u %u %d %lld %lld %d", &col, &row, &nf, &t0, &t1, &cnt);
                if (col < 16) {
                    m->replace_calls[col]++;
                    m->replace_last_ns[col] = host_mono_ns();
                }
                if (m->reject_next_replace) {
                    m->reject_next_replace = 0;
                    pthread_mutex_unlock(&m->mu);
                    for (int i = 0; i < cnt; ++i) {
                        char nl[128];
                        if (nm_read_ln(cfd, &m->stop, nl, sizeof nl) < 0) break;
                    }
                    nm_send_all(cfd, "ERR replace_rejected\n");
                    continue;
                }
                if (m->multi_col && col < 10) {
                    int out_n = 0;
                    for (int i = 0; i < m->col_count[col]; ++i) {
                        MockMpcNote *mn = &m->col_notes[col][i];
                        if (t1 > t0 && mn->tick >= t0 && mn->tick < t1 && (nf < 0 || mn->note == nf)) continue;
                        m->col_notes[col][out_n++] = *mn;
                    }
                    m->col_count[col] = out_n;
                } else if (col == 1) {
                    int out_n = 0;
                    for (int i = 0; i < m->count; ++i) {
                        if (t1 > t0 && m->notes[i].tick >= t0 && m->notes[i].tick < t1 && (nf < 0 || m->notes[i].note == nf)) continue;
                        m->notes[out_n++] = m->notes[i];
                    }
                    m->count = out_n;
                }
                pthread_mutex_unlock(&m->mu);
                for (int i = 0; i < cnt; ++i) {
                    char nl[128];
                    if (nm_read_ln(cfd, &m->stop, nl, sizeof nl) < 0) break;
                    int note_v = 60, vel_v = 100, prob_v = 100; long long tk = 0, ln = 240;
                    if (sscanf(nl, "%d %lld %d %lld %d", &note_v, &tk, &vel_v, &ln, &prob_v) >= 4) {
                        pthread_mutex_lock(&m->mu);
                        if (m->multi_col && col < 10) {
                            if (m->col_count[col] < 128)
                                m->col_notes[col][m->col_count[col]++] = (MockMpcNote){ tk, ln, note_v, vel_v, prob_v };
                        } else if (col == 1 && m->count < 64) {
                            m->notes[m->count++] = (MockMpcNote){ tk, ln, note_v, vel_v, prob_v };
                        }
                        pthread_mutex_unlock(&m->mu);
                    }
                }
                pthread_mutex_lock(&m->mu);
                m->rev++;
                nm_send_all(cfd, "OK removed=0 added=0\n");
            } else {
                nm_send_all(cfd, "OK\n");
            }
            pthread_mutex_unlock(&m->mu);
        }
        close(cfd);
    }
    return NULL;
}

static int nm_has_note(NativeMock *m, int64_t tick, int note) {
    pthread_mutex_lock(&m->mu);
    int found = 0;
    for (int i = 0; i < m->count; ++i)
        if (m->notes[i].tick == tick && m->notes[i].note == note) { found = 1; break; }
    pthread_mutex_unlock(&m->mu);
    return found;
}

static int same_note(const MockMpcNote *a, const MockMpcNote *b) {
    return a->tick == b->tick && a->len == b->len && a->note == b->note &&
           a->vel == b->vel && a->prob == b->prob;
}

static uint32_t nm_rev(NativeMock *m) {
    pthread_mutex_lock(&m->mu);
    uint32_t rev = m->rev;
    pthread_mutex_unlock(&m->mu);
    return rev;
}

static int nm_wait_rev(NativeMock *m, uint32_t rev) {
    for (int i = 0; i < 100; ++i) {
        if (nm_rev(m) == rev) return 1;
        struct timespec ts = { 0, 20000000L };
        nanosleep(&ts, NULL);
    }
    return 0;
}

static int nm_wait_rev_ge(NativeMock *m, uint32_t rev) {
    for (int i = 0; i < 100; ++i) {
        if (nm_rev(m) >= rev) return 1;
        struct timespec ts = { 0, 20000000L };
        nanosleep(&ts, NULL);
    }
    return 0;
}

static int nm_wait_note(NativeMock *m, int64_t tick, int note, int expected_count) {
    for (int i = 0; i < 100; ++i) {
        pthread_mutex_lock(&m->mu);
        int ok = (expected_count < 0 || m->count == expected_count);
        if (ok && note >= 0) {
            ok = 0;
            for (int k = 0; k < m->count; ++k)
                if (m->notes[k].tick == tick && m->notes[k].note == note) { ok = 1; break; }
        }
        pthread_mutex_unlock(&m->mu);
        if (ok) return 1;
        struct timespec ts = { 0, 10000000 };
        nanosleep(&ts, NULL);
    }
    return 0;
}

static int nm_wait_set_len(NativeMock *m, unsigned col, uint32_t expected_calls, int64_t expected_ticks) {
    for (int i = 0; i < 100; ++i) {
        pthread_mutex_lock(&m->mu);
        int ok = (m->set_len_calls[col] >= expected_calls && m->last_set_len[col] == expected_ticks);
        pthread_mutex_unlock(&m->mu);
        if (ok) return 1;
        struct timespec ts = { 0, 10000000L };
        nanosleep(&ts, NULL);
    }
    return 0;
}

static void nm_expect_lane(NativeMock *m, unsigned col, const MockMpcNote *notes, int count) {
    for (int i = 0; i < 100; ++i) {
        pthread_mutex_lock(&m->mu);
        int match = m->col_count[col] == count;
        for (int n = 0; match && n < count; ++n)
            match = same_note(&m->col_notes[col][n], &notes[n]);
        pthread_mutex_unlock(&m->mu);
        if (match) return;
        struct timespec ts = { 0, 10000000L };
        nanosleep(&ts, NULL);
    }
    fprintf(stderr, "MPC column %u did not restore the expected %d notes\n", col, count);
    exit(1);
}

static void test_native_added_tracks(void) {
    const MockMpcNote p1[] = { { 0, 240, 36, 100, 100 }, { 0, 240, 60, 100, 100 } };
    const MockMpcNote p2[] = { { 0, 240, 38, 100, 100 }, { 0, 240, 67, 100, 100 } };
    const MockMpcNote bass[] = { { 0, 240, 45, 101, 100 }, { 486, 180, 48, 89, 73 } };
    const MockMpcNote long_synth = { 4800, 240, 69, 96, 100 };
    const MockMpcNote keys[] = { { 0, 240, 62, 93, 100 }, { 240, 240, 65, 97, 100 } };
    NativeMock nm = { 0 };
    pthread_mutex_init(&nm.mu, NULL);
    nm.rev = 1; nm.len_ticks = 3840; nm.multi_col = 1; nm.report_loop_len = 1;
    nm.tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
    nm.tracks[1] = (MockMpcTrack){ 1, "drum", "Drums", "" };
    nm.tracks[2] = (MockMpcTrack){ 2, "keygroup", "Synth", "" };
    nm.track_count = 3;
    for (int col = 1; col <= 2; ++col) {
        nm.col_len_ticks[col] = 3840;
        nm.col_notes[col][0] = p1[col - 1];
        nm.col_count[col] = 1;
    }
    snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_added_tracks_%d.sock", (int)getpid());
    unlink(nm.path);
    nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
    struct sockaddr_un sa = { 0 };
    sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
    CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
    pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
    setenv("TB_MPC_EXT_SOCK", nm.path, 1);

    AEffect *fx = VSTPluginMain(master); CHECK(fx);
    wait_display(fx, "port_status", "Drums [DRM] [P1]");
    fx->setParameter(fx, param("bridge_mode"), 1);
    fx->setParameter(fx, param("length"), 1); /* Exercise a TBF base as well as NB1. */
    fx->setParameter(fx, param("bridge_mode"), 0);
    wait_display(fx, "port_status", "Drums [DRM] [P1]");
    fx->setParameter(fx, param("advance"), 0);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    fx->setParameter(fx, param("cell_1"), 1);
    input(fx, 0x90, 38, 100);
    fx->setParameter(fx, param("cell_2"), 1);
    input(fx, 0x90, 67, 100);
    nm_expect_lane(&nm, 1, &p2[0], 1);
    nm_expect_lane(&nm, 2, &p2[1], 1);
    fx->setParameter(fx, param("pattern"), 0);
    nm_expect_lane(&nm, 1, &p1[0], 1);
    nm_expect_lane(&nm, 2, &p1[1], 1);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    nm_expect_lane(&nm, 1, &p2[0], 1);
    nm_expect_lane(&nm, 2, &p2[1], 1);

    /* The MPC sees the new plugin track before its Main clip receives the bassline. */
    pthread_mutex_lock(&nm.mu);
    nm.tracks[3] = (MockMpcTrack){ 3, "plugin", "Bassline", "Mini D" };
    nm.track_count++;
    nm.rev++;
    pthread_mutex_unlock(&nm.mu);
    wait_display(fx, "head_3", "Bassline PLG");
    CHECK(nm_wait_set_len(&nm, 3, 1, 3840));
    pthread_mutex_lock(&nm.mu);
    memcpy(nm.col_notes[3], bass, sizeof bass);
    nm.col_count[3] = 2;
    nm.rev++;
    pthread_mutex_unlock(&nm.mu);
    wait_display(fx, "cell_19", " C2  089  +P");

    for (int pass = 0; pass < 3; ++pass) {
        fx->setParameter(fx, param("pattern"), 0);
        nm_expect_lane(&nm, 1, &p1[0], 1);
        nm_expect_lane(&nm, 2, &p1[1], 1);
        nm_expect_lane(&nm, 3, NULL, 0);
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        nm_expect_lane(&nm, 1, &p2[0], 1);
        nm_expect_lane(&nm, 2, &p2[1], 1);
        nm_expect_lane(&nm, 3, bass, 2);
    }

    /* Add two more tracks in P1. One already contains notes beyond P1's default loop. */
    fx->setParameter(fx, param("pattern"), 0);
    nm_expect_lane(&nm, 3, NULL, 0);
    pthread_mutex_lock(&nm.mu);
    nm.tracks[4] = (MockMpcTrack){ 4, "plugin", "Long Synth", "Hype" };
    nm.tracks[5] = (MockMpcTrack){ 5, "keygroup", "Keys", "" };
    nm.col_len_ticks[4] = 7680;
    nm.col_notes[4][0] = long_synth;
    nm.col_count[4] = 1;
    nm.track_count += 2;
    nm.rev++;
    pthread_mutex_unlock(&nm.mu);
    wait_display(fx, "head_5", "Keys KEY");
    fx->setParameter(fx, param("head_4"), 1);
    wait_display(fx, "length", "32");
    CHECK(nm_wait_set_len(&nm, 5, 1, 3840));

    /* Undo reverts a switch-written clip while the new Keys track receives a note. */
    pthread_mutex_lock(&nm.mu);
    nm.col_notes[1][0] = p2[0];
    nm.col_notes[5][0] = keys[0];
    nm.col_count[5] = 1;
    nm.rev++;
    pthread_mutex_unlock(&nm.mu);
    wait_display(fx, "port_status", "MPC UNDO/EXT - SLOT KEPT");
    wait_display(fx, "cell_5", " D3  093");
    fx->setParameter(fx, param("cell_13"), 1);
    input(fx, 0x90, 65, 97);
    nm_expect_lane(&nm, 5, keys, 2);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    nm_expect_lane(&nm, 3, bass, 2);
    nm_expect_lane(&nm, 4, NULL, 0);
    nm_expect_lane(&nm, 5, NULL, 0);
    fx->setParameter(fx, param("pattern"), 0);
    nm_expect_lane(&nm, 1, &p1[0], 1);
    nm_expect_lane(&nm, 4, &long_synth, 1);
    nm_expect_lane(&nm, 5, keys, 2);

    /* Save with P1 active so the P2 bassline must come from the saved bank. */
    void *chunk = NULL;
    intptr_t size = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(size > 0 && !memcmp((const char *)chunk + 16, "TBF:", 4) && strstr(chunk, "|NB1:"));
    char *saved = strdup(chunk); CHECK(saved);
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);
    fx = VSTPluginMain(master); CHECK(fx);
    CHECK(fx->dispatcher(fx, 24, 0, size, saved, 0));
    free(saved);
    wait_display(fx, "port_status", "Drums [DRM] [P1]");
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    nm_expect_lane(&nm, 1, &p2[0], 1);
    nm_expect_lane(&nm, 2, &p2[1], 1);
    nm_expect_lane(&nm, 3, bass, 2);
    fx->setParameter(fx, param("pattern"), 0);
    nm_expect_lane(&nm, 1, &p1[0], 1);
    nm_expect_lane(&nm, 2, &p1[1], 1);
    nm_expect_lane(&nm, 3, NULL, 0);
    nm_expect_lane(&nm, 4, &long_synth, 1);
    nm_expect_lane(&nm, 5, keys, 2);

    fx->dispatcher(fx, 1, 0, 0, NULL, 0);
    atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
    pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
    pthread_mutex_destroy(&nm.mu);
}

static void test_pattern_queue_loop(void) {
    const TimeInfo saved_ti = time_info;
    const MockMpcNote p1_d = { 0, 240, 36, 110, 100 };
    const MockMpcNote p1_s = { 240, 240, 60, 100, 100 };
    const MockMpcNote p1_late = { 480, 240, 38, 105, 100 };
    const MockMpcNote p2_d = { 0, 240, 42, 95, 100 };
    const MockMpcNote p2_s = { 0, 240, 64, 92, 100 };
    const MockMpcNote p3_d = { 0, 240, 46, 88, 100 };
    const MockMpcNote p3_s = { 0, 240, 67, 99, 100 };
    const MockMpcNote added_notes[] = { { 0, 240, 50, 96, 100 }, { 240, 240, 55, 91, 100 } };
    const MockMpcNote vo_note = { 0, 240, 72, 100, 100 };

    NativeMock nm = { 0 };
    pthread_mutex_init(&nm.mu, NULL);
    nm.rev = 1; nm.epoch = 30; nm.len_ticks = 3840; nm.multi_col = 1; nm.report_loop_len = 1;
    nm.tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
    nm.tracks[1] = (MockMpcTrack){ 1, "drum", "Drums", "" };
    nm.tracks[2] = (MockMpcTrack){ 2, "keygroup", "Synth", "" };
    nm.tracks[3] = (MockMpcTrack){ 3, "keygroup", "LongVO", "" };
    nm.track_count = 4;
    nm.col_len_ticks[1] = 3840; nm.col_notes[1][0] = p1_d; nm.col_count[1] = 1;
    nm.col_len_ticks[2] = 3840; nm.col_notes[2][0] = p1_s; nm.col_count[2] = 1;
    nm.col_len_ticks[3] = 16 * 3840; nm.col_notes[3][0] = vo_note; nm.col_count[3] = 1; /* view-only */

    snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_queue_loop_%d.sock", (int)getpid());
    unlink(nm.path);
    nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
    struct sockaddr_un sa = { 0 };
    sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
    CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
    struct timeval tv = { 0, 50000 };
    setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
    setenv("TB_MPC_EXT_SOCK", nm.path, 1);

    /* Start stopped so we can seed P1, P2, P3 immediately. */
    time_info.sampleRate = 44100;
    time_info.tempo = 90;
    time_info.ppqPos = 0;
    time_info.cycleStartPos = 0;
    time_info.cycleEndPos = 16;
    time_info.barStartPos = 0;
    time_info.numerator = 4;
    time_info.denominator = 4;
    time_info.flags = (1 << 9) | (1 << 10) | (1 << 11) | (1 << 12) | (1 << 13); /* stopped, cycle valid */

    AEffect *fx = VSTPluginMain(master); CHECK(fx);
    char text[64];
    wait_display(fx, "port_status", "Drums [DRM] [P1]");
    fx->setParameter(fx, param("advance"), 0);

    /* Stopped switch is immediate: seed P2 and P3, then return to P1. */
    uint32_t r0 = nm_rev(&nm);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    CHECK(nm_wait_rev_ge(&nm, r0 + 2));
    display(fx, "pattern", text); CHECK(!strcmp(text, "2 / 8"));
    fx->setParameter(fx, param("head_1"), 1); fx->setParameter(fx, param("cell_1"), 1);
    input(fx, 0x90, 42, 95);
    fx->setParameter(fx, param("head_2"), 1); fx->setParameter(fx, param("cell_2"), 1);
    input(fx, 0x90, 64, 92);
    nm_expect_lane(&nm, 1, &p2_d, 1);
    nm_expect_lane(&nm, 2, &p2_s, 1);

    r0 = nm_rev(&nm);
    fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
    CHECK(nm_wait_rev_ge(&nm, r0 + 2));
    display(fx, "pattern", text); CHECK(!strcmp(text, "3 / 8"));
    fx->setParameter(fx, param("head_1"), 1); fx->setParameter(fx, param("cell_1"), 1);
    input(fx, 0x90, 46, 88);
    fx->setParameter(fx, param("head_2"), 1); fx->setParameter(fx, param("cell_2"), 1);
    input(fx, 0x90, 67, 99);
    nm_expect_lane(&nm, 1, &p3_d, 1);
    nm_expect_lane(&nm, 2, &p3_s, 1);

    r0 = nm_rev(&nm);
    fx->setParameter(fx, param("pattern"), 0.0f);
    CHECK(nm_wait_rev_ge(&nm, r0 + 2));
    nm_expect_lane(&nm, 1, &p1_d, 1);
    nm_expect_lane(&nm, 2, &p1_s, 1);
    fx->setParameter(fx, param("head_1"), 1);
    wait_display(fx, "port_status", "Drums [DRM] [P1]");

    /* 1. Playing at 90 BPM and 140 BPM: press early (0.5), mid (8.0), late (15.5).
     *    Verify zero REPLACE/SET_LEN before wrap, late edit captured on outgoing slot,
     *    and measure wrap-to-REPLACE arrival time. */
    const double bpms[2] = { 90.0, 140.0 };
    const double press_ppqs[3] = { 0.5, 8.0, 15.5 };
    for (int bi = 0; bi < 2; ++bi) {
        time_info.tempo = bpms[bi];
        time_info.flags = (1 << 1) | (1 << 2) | (1 << 9) | (1 << 10) | (1 << 11) | (1 << 12) | (1 << 13);
        for (int pi = 0; pi < 3; ++pi) {
            /* Start on P1, play up to press_ppqs[pi]. */
            time_info.ppqPos = 0.0;
            process(fx);
            play_to_ppq(fx, press_ppqs[pi]);

            pthread_mutex_lock(&nm.mu);
            uint32_t rep1_0 = nm.replace_calls[1], rep2_0 = nm.replace_calls[2];
            uint32_t sl1_0 = nm.set_len_calls[1], sl2_0 = nm.set_len_calls[2];
            pthread_mutex_unlock(&nm.mu);

            /* Queue P2 while playing. */
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            display(fx, "pattern", text); CHECK(!strcmp(text, "1 > 2"));
            display(fx, "port_status", text); CHECK(strstr(text, "[P1>P2]") != NULL);

            /* Play to just before wrap (15.98): still P1, zero REPLACE/SET_LEN for P2! */
            play_to_ppq(fx, 15.98);
            /* On first pass, make a late edit on outgoing P1 at step 2 (tick 480) while P2 is queued. */
            if (bi == 0 && pi == 0) {
                fx->setParameter(fx, param("head_1"), 1);
                fx->setParameter(fx, param("cell_17"), 1); /* row 3 = step 2 */
                input(fx, 0x90, 38, 105);
                {
                    const MockMpcNote p1_edited[2] = { p1_d, p1_late };
                    nm_expect_lane(&nm, 1, p1_edited, 2);
                }
                pthread_mutex_lock(&nm.mu);
                rep1_0 = nm.replace_calls[1];
                pthread_mutex_unlock(&nm.mu);
            }
            {
                struct timespec ts = { 0, 40000000L };
                nanosleep(&ts, NULL);
            }
            pthread_mutex_lock(&nm.mu);
            CHECK(nm.replace_calls[1] == rep1_0 && nm.replace_calls[2] == rep2_0);
            CHECK(nm.set_len_calls[1] == sl1_0 && nm.set_len_calls[2] == sl2_0);
            pthread_mutex_unlock(&nm.mu);

            /* Step across the wrap at 16.0 -> 0.0 and measure arrival. */
            uint64_t wrap_ns = host_mono_ns();
            time_info.ppqPos = 15.999;
            process(fx);
            time_info.ppqPos = 0.0;
            process(fx);
            nm_expect_lane(&nm, 1, &p2_d, 1);
            nm_expect_lane(&nm, 2, &p2_s, 1);
            display(fx, "pattern", text); CHECK(!strcmp(text, "2 / 8"));
            display(fx, "port_status", text); CHECK(strstr(text, "[P2]") != NULL);

            if (pi == 0) {
                pthread_mutex_lock(&nm.mu);
                double d1_us = (double)(nm.replace_last_ns[1] - wrap_ns) / 1000.0;
                double d2_us = (double)(nm.replace_last_ns[2] - wrap_ns) / 1000.0;
                pthread_mutex_unlock(&nm.mu);
                printf("  queue-loop %g BPM: wrap->REPLACE col1=%.1f us, col2=%.1f us\n",
                       bpms[bi], d1_us, d2_us);
            }

            /* Queue back to P1 and wrap -> verify outgoing P1 kept late edit (on bi==0,pi==0). */
            fx->setParameter(fx, param("pattern"), 0.0f);
            display(fx, "pattern", text); CHECK(!strcmp(text, "2 > 1"));
            play_to_ppq(fx, 15.98);
            time_info.ppqPos = 15.999; process(fx);
            time_info.ppqPos = 0.0; process(fx);
            if (bi == 0 && pi == 0) {
                const MockMpcNote p1_edited[2] = { p1_d, p1_late };
                nm_expect_lane(&nm, 1, p1_edited, 2);
                /* Clear the late edit so subsequent iterations stay clean. */
                fx->setParameter(fx, param("head_1"), 1);
                fx->setParameter(fx, param("cell_17"), 1);
                fx->setParameter(fx, param("clear"), 1);
                nm_expect_lane(&nm, 1, &p1_d, 1);
            } else {
                nm_expect_lane(&nm, 1, &p1_d, 1);
            }
            nm_expect_lane(&nm, 2, &p1_s, 1);
        }
    }

    /* 2. Press A (P2), then B (P3) before wrap (using pattern_next twice): only B applies, once. */
    time_info.tempo = 120.0;
    time_info.ppqPos = 2.0;
    process(fx);
    pthread_mutex_lock(&nm.mu);
    uint32_t rep1_ab = nm.replace_calls[1], rep2_ab = nm.replace_calls[2];
    pthread_mutex_unlock(&nm.mu);
    fx->setParameter(fx, param("pattern_next"), 1.0f); /* P1 -> P2 queued */
    fx->setParameter(fx, param("pattern_next"), 0.0f);
    display(fx, "pattern", text); CHECK(!strcmp(text, "1 > 2"));
    {
        struct timespec dts = { 0, 260000000L }; /* clear 250ms momentary debounce */
        nanosleep(&dts, NULL);
    }
    fx->setParameter(fx, param("pattern_next"), 1.0f); /* P2 -> P3 queued */
    fx->setParameter(fx, param("pattern_next"), 0.0f);
    display(fx, "pattern", text); CHECK(!strcmp(text, "1 > 3"));
    play_to_ppq(fx, 15.98);
    pthread_mutex_lock(&nm.mu);
    CHECK(nm.replace_calls[1] == rep1_ab && nm.replace_calls[2] == rep2_ab);
    pthread_mutex_unlock(&nm.mu);
    time_info.ppqPos = 15.999; process(fx);
    time_info.ppqPos = 0.0; process(fx);
    nm_expect_lane(&nm, 1, &p3_d, 1);
    nm_expect_lane(&nm, 2, &p3_s, 1);
    {
        struct timespec ts = { 0, 50000000L };
        nanosleep(&ts, NULL);
    }
    pthread_mutex_lock(&nm.mu);
    CHECK(nm.replace_calls[1] == rep1_ab + 1 && nm.replace_calls[2] == rep2_ab + 1);
    pthread_mutex_unlock(&nm.mu);
    display(fx, "pattern", text); CHECK(!strcmp(text, "3 / 8"));

    /* 3. Press A (P2), then press current (P3) again: cancelled, no push on wrap. */
    time_info.ppqPos = 4.0; process(fx);
    pthread_mutex_lock(&nm.mu);
    uint32_t rep1_c = nm.replace_calls[1], rep2_c = nm.replace_calls[2];
    pthread_mutex_unlock(&nm.mu);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f); /* queue P2 */
    display(fx, "pattern", text); CHECK(!strcmp(text, "3 > 2"));
    fx->setParameter(fx, param("pattern"), 2.0f / 7.0f); /* cancel back to P3 */
    display(fx, "pattern", text); CHECK(!strcmp(text, "3 / 8"));
    play_to_ppq(fx, 15.98);
    time_info.ppqPos = 15.999; process(fx);
    time_info.ppqPos = 0.0; process(fx);
    {
        struct timespec ts = { 0, 50000000L };
        nanosleep(&ts, NULL);
    }
    pthread_mutex_lock(&nm.mu);
    CHECK(nm.replace_calls[1] == rep1_c && nm.replace_calls[2] == rep2_c);
    pthread_mutex_unlock(&nm.mu);

    /* 4. Stop while a switch is pending: applies immediately on stop. */
    time_info.ppqPos = 4.0; process(fx);
    fx->setParameter(fx, param("pattern"), 0.0f); /* queue P1 while on P3 */
    display(fx, "pattern", text); CHECK(!strcmp(text, "3 > 1"));
    time_info.flags &= ~(1 << 1); /* stop transport */
    process(fx);
    nm_expect_lane(&nm, 1, &p1_d, 1);
    nm_expect_lane(&nm, 2, &p1_s, 1);
    display(fx, "pattern", text); CHECK(!strcmp(text, "1 / 8"));

    /* 5. Newly added plugin track + view-only track across queued switch away and back. */
    time_info.flags |= (1 << 1); /* playing again */
    time_info.ppqPos = 1.0; process(fx);
    pthread_mutex_lock(&nm.mu);
    nm.tracks[4] = (MockMpcTrack){ 4, "plugin", "Plugin 002", "Jura" };
    nm.col_len_ticks[4] = 3840;
    nm.col_notes[4][0] = added_notes[0];
    nm.col_notes[4][1] = added_notes[1];
    nm.col_count[4] = 2;
    nm.track_count = 5;
    nm.rev++;
    pthread_mutex_unlock(&nm.mu);
    wait_display(fx, "head_4", "Jura PLG");
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f); /* queue P2 */
    display(fx, "pattern", text); CHECK(!strcmp(text, "1 > 2"));
    play_to_ppq(fx, 15.98);
    time_info.ppqPos = 15.999; process(fx);
    time_info.ppqPos = 0.0; process(fx);
    nm_expect_lane(&nm, 1, &p2_d, 1);
    nm_expect_lane(&nm, 4, NULL, 0); /* fresh in P2 */
    /* Switch back to P1 via wrap: added plugin track restores both notes; view-only col 3 untouched. */
    fx->setParameter(fx, param("pattern"), 0.0f);
    play_to_ppq(fx, 15.98);
    time_info.ppqPos = 15.999; process(fx);
    time_info.ppqPos = 0.0; process(fx);
    nm_expect_lane(&nm, 1, &p1_d, 1);
    nm_expect_lane(&nm, 4, added_notes, 2);
    pthread_mutex_lock(&nm.mu);
    CHECK(nm.replace_calls[3] == 0 && nm.set_len_calls[3] == 0);
    CHECK(nm.col_count[3] == 1 && same_note(&nm.col_notes[3][0], &vo_note));
    pthread_mutex_unlock(&nm.mu);

    /* 6. Cycle locators invalid:
     *    (a) bar_valid + meter valid -> waits until next bar boundary (beat 4.0).
     *    (b) neither cycle nor bar/meter valid -> immediate fallback. */
    time_info.flags = (1 << 1) | (1 << 9) | (1 << 10) | (1 << 11) | (1 << 13); /* no cycle flags */
    time_info.barStartPos = 0.0; time_info.numerator = 4; time_info.denominator = 4;
    time_info.ppqPos = 1.0; process(fx);
    pthread_mutex_lock(&nm.mu);
    uint32_t rep1_bar = nm.replace_calls[1];
    pthread_mutex_unlock(&nm.mu);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    display(fx, "pattern", text); CHECK(!strcmp(text, "1 > 2"));
    play_to_ppq(fx, 3.95);
    pthread_mutex_lock(&nm.mu);
    CHECK(nm.replace_calls[1] == rep1_bar);
    pthread_mutex_unlock(&nm.mu);
    time_info.ppqPos = 3.999; process(fx);
    time_info.barStartPos = 4.0; time_info.ppqPos = 4.0; process(fx);
    nm_expect_lane(&nm, 1, &p2_d, 1);
    display(fx, "pattern", text); CHECK(!strcmp(text, "2 / 8"));

    /* (b) neither cycle nor bar/meter valid -> immediate switch. */
    time_info.flags = (1 << 1) | (1 << 9) | (1 << 10);
    time_info.ppqPos = 5.0; process(fx);
    fx->setParameter(fx, param("pattern"), 0.0f);
    display(fx, "pattern", text); CHECK(!strcmp(text, "1 / 8"));
    nm_expect_lane(&nm, 1, &p1_d, 1);

    /* 7. Save/reload with a pending switch: discards pending on save, bank stays intact. */
    time_info.flags = (1 << 1) | (1 << 2) | (1 << 9) | (1 << 10) | (1 << 11) | (1 << 12) | (1 << 13);
    time_info.ppqPos = 2.0; process(fx);
    fx->setParameter(fx, param("pattern"), 2.0f / 7.0f); /* queue P3 while on P1 */
    display(fx, "pattern", text); CHECK(!strcmp(text, "1 > 3"));
    void *chunk = NULL;
    intptr_t clen = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(clen > 0 && clen < TB_STATE_CAP && strstr((const char *)chunk, "|NB1:") != NULL);
    char saved_pending[TB_STATE_CAP];
    memcpy(saved_pending, chunk, (size_t)clen); saved_pending[clen] = '\0';
    /* Reload into fresh instance (stopped) -> starts on P1 (not P3), and P3 is still intact in bank! */
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);
    time_info.flags &= ~(1 << 1);
    fx = VSTPluginMain(master); CHECK(fx);
    CHECK(fx->dispatcher(fx, 24, 0, clen, saved_pending, 0));
    display(fx, "pattern", text); CHECK(!strcmp(text, "1 / 8"));
    wait_display(fx, "port_status", "Drums [DRM] [P1]");
    fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
    nm_expect_lane(&nm, 1, &p3_d, 1);
    nm_expect_lane(&nm, 2, &p3_s, 1);

    /* 8. MIDI mode queued switch on cycle wrap + cancel + stop-apply. */
    fx->setParameter(fx, param("bridge_mode"), 1.0f);
    fx->setParameter(fx, param("pattern"), 0.0f);
    fx->setParameter(fx, param("advance"), 0);
    fx->setParameter(fx, param("cell_1"), 1); input(fx, 0x90, 60, 100);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    fx->setParameter(fx, param("cell_1"), 1); input(fx, 0x90, 67, 100);
    fx->setParameter(fx, param("pattern"), 0.0f);
    display(fx, "cell_1", text); CHECK(strstr(text, "C3") != NULL);

    time_info.flags = (1 << 1) | (1 << 2) | (1 << 9) | (1 << 10) | (1 << 11) | (1 << 12) | (1 << 13);
    time_info.ppqPos = 0.0; process(fx);
    play_to_ppq(fx, 2.0);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f); /* queue P2 in MIDI mode */
    display(fx, "pattern", text); CHECK(!strcmp(text, "1 > 2"));
    display(fx, "cell_1", text); CHECK(strstr(text, "C3") != NULL); /* still showing P1 */
    play_to_ppq(fx, 15.98);
    display(fx, "pattern", text); CHECK(!strcmp(text, "1 > 2"));
    time_info.ppqPos = 15.999; process(fx);
    time_info.ppqPos = 0.0; process(fx);
    display(fx, "pattern", text); CHECK(!strcmp(text, "2 / 8"));
    display(fx, "cell_1", text); CHECK(strstr(text, "G3") != NULL); /* switched to P2 on wrap! */

    fx->dispatcher(fx, 1, 0, 0, NULL, 0);
    atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
    pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
    pthread_mutex_destroy(&nm.mu);
    time_info = saved_ti;
}

int main(void) {
    void *fake = dlopen("libasound.so.2", RTLD_NOW | RTLD_LOCAL);
    CHECK(fake != NULL);
    int (*ports)(void) = dlsym(fake, "fake_ports");
    const char *(*port_name)(int) = dlsym(fake, "fake_port_name");
    const char *(*client_name)(void) = dlsym(fake, "fake_client_name");
    int (*count)(void) = dlsym(fake, "fake_count");
    int (*type)(int) = dlsym(fake, "fake_type");
    int (*port)(int) = dlsym(fake, "fake_port");
    int (*channel)(int) = dlsym(fake, "fake_channel");
    int (*note)(int) = dlsym(fake, "fake_note");
    int (*velocity)(int) = dlsym(fake, "fake_velocity");
    int (*dest_client)(int) = dlsym(fake, "fake_dest_client");
    int (*dest_port)(int) = dlsym(fake, "fake_dest_port");
    void (*fail_note_off)(int) = dlsym(fake, "fake_fail_note_off");
    void (*fail_note_off_dest)(int) = dlsym(fake, "fake_fail_note_off_dest");
    CHECK(ports && port_name && client_name && count && type && port && channel && note && velocity && dest_client && dest_port && fail_note_off && fail_note_off_dest);
    time_info.sampleRate = 44100; time_info.tempo = 120;
    time_info.flags = (1 << 9) | (1 << 10);
    AEffect *fx = VSTPluginMain(master);
    CHECK(fx && fx->magic == 0x56737450 && fx->numParams == NPARAMS);
    CHECK(ports() == 1 && !strcmp(port_name(0), "Output") && !strncmp(client_name(), "TrackerBoy ", 11));
    for (int i = 0; i < 4; ++i) process(fx);
    {
        char st[64];
        display(fx, "port_status", st);
        CHECK(!strcmp(st, "bridge not found - MIDI mode"));
    }
    CHECK(requested_flags & (1 << 12)); /* wrapper requests the host loop bounds */
    CHECK((requested_flags & (1 << 11)) && (requested_flags & (1 << 13))); /* bars and meter */
    fx->setParameter(fx, param("cell_2"), 1.0f);
    for (int i = 0; i < 12; ++i) process(fx);
    char text[64]; display(fx, "cell_2", text); CHECK(strstr(text, "---") != NULL);
    fx->setParameter(fx, param("cell_12"), 1.0f); /* second row, fourth track */
    input(fx, 0x90, 60, 100);
    display(fx, "cell_12", text); CHECK(strstr(text, "C3") != NULL);
    display(fx, "cell_1", text); CHECK(strstr(text, "---") != NULL);
    /* The four Q-Link targets edit the selected step through real VST params. */
    fx->setParameter(fx, param("pitch"), 62.0f / 127.0f);
    fx->setParameter(fx, param("velocity"), 110.0f / 126.0f);
    fx->setParameter(fx, param("gate"), 100.0f / 161.0f); /* code 101 = 1.5 steps */
    fx->setParameter(fx, param("bend"), 0.75f);
    display(fx, "pitch", text); CHECK(!strcmp(text, "D3"));
    display(fx, "velocity", text); CHECK(!strcmp(text, "111"));
    display(fx, "gate", text); CHECK(!strcmp(text, "1.5 st"));
    fx->setParameter(fx, param("gate"), 1.0f); /* code 162 = 32 steps */
    display(fx, "gate", text); CHECK(!strcmp(text, "32 st"));
    display(fx, "bend", text); CHECK(!strcmp(text, "+1.00 st"));
    fx->setParameter(fx, param("timing"), 0.25f);
    display(fx, "timing", text); CHECK(!strcmp(text, "-25%"));
    fx->setParameter(fx, param("undo"), 1);
    display(fx, "timing", text); CHECK(!strcmp(text, "DEF 0%"));
    fx->setParameter(fx, param("redo"), 1);
    display(fx, "timing", text); CHECK(!strcmp(text, "-25%"));
    fx->setParameter(fx, param("timing"), 0.5f);
    display(fx, "timing", text); CHECK(!strcmp(text, "0%"));
    fx->setParameter(fx, param("hits"), 0.5f);
    fx->setParameter(fx, param("rate"), 0.5f);
    fx->setParameter(fx, param("period"), 0.25f);
    fx->setParameter(fx, param("offset"), 0.125f);
    display(fx, "hits", text); CHECK(!strcmp(text, "4"));
    display(fx, "rate", text); CHECK(!strcmp(text, "1/64"));
    display(fx, "period", text); CHECK(!strcmp(text, "4 cycles"));
    display(fx, "offset", text); CHECK(!strcmp(text, "2 of 4"));
    fx->setParameter(fx, param("cycle_1"), 1);
    fx->setParameter(fx, param("cycle_3"), 1);
    for (int i = 0; i < 12; ++i) process(fx); /* host echoes UI updates */
    display(fx, "offset", text); CHECK(!strcmp(text, "1 2 3 -"));
    CHECK(fx->getParameter(fx, param("cycle_1")) > 0.5f);
    CHECK(fx->getParameter(fx, param("cycle_2")) > 0.5f);
    CHECK(fx->getParameter(fx, param("cycle_3")) > 0.5f);
    CHECK(fx->getParameter(fx, param("cycle_4")) < 0.5f);
    fx->setParameter(fx, param("hits"), 0);
    fx->setParameter(fx, param("rate"), 0);
    fx->setParameter(fx, param("period"), 0);
    fx->setParameter(fx, param("pitch"), 60.0f / 127.0f);
    fx->setParameter(fx, param("velocity"), 99.0f / 126.0f);
    fx->setParameter(fx, param("gate"), 79.0f / 161.0f);
    fx->setParameter(fx, param("bend"), 0.5f);
    fx->setParameter(fx, param("advance"), 1.0f / 16.0f);

    time_info.flags |= 1 << 1;
    time_info.ppqPos = 0.25;
    process(fx);
    CHECK(count() == 1 && type(0) == 6 && port(0) == 0 && channel(0) == 3 && note(0) == 60);
    /* The host may return several identical copies of our own note. */
    input(fx, 0x93, 60, 100);
    input(fx, 0x93, 60, 100);
    display(fx, "cell_12", text); CHECK(strstr(text, "C3") != NULL);
    display(fx, "cell_20", text); CHECK(strstr(text, "---") != NULL);
    display(fx, "selected", text); CHECK(strstr(text, "T4") && strstr(text, "02"));
    time_info.flags &= ~(1 << 1);
    process(fx);
    CHECK(count() == 2 && type(1) == 7 && port(1) == 0 && note(1) == 60);

    /* The wrapper's loop bounds let a straddling block play the start once. */
    fx->setParameter(fx, param("advance"), 0);
    fx->setParameter(fx, param("cell_1"), 1);
    input(fx, 0x90, 65, 110);
    time_info.flags |= (1 << 1) | (1 << 2) | (1 << 12);
    time_info.cycleStartPos = 0; time_info.cycleEndPos = 4; time_info.ppqPos = 3.999;
    process(fx);
    CHECK(count() == 3 && type(2) == 6 && port(2) == 0 && note(2) == 65);
    time_info.ppqPos = 0.0048;
    process(fx);
    CHECK(count() == 3);
    time_info.flags &= ~(1 << 1);
    process(fx);
    CHECK(count() == 4 && type(3) == 7 && note(3) == 65);
    time_info.flags = (1 << 1) | (1 << 9) | (1 << 10);
    time_info.ppqPos = 0;
    process(fx);
    CHECK(count() == 5 && type(4) == 6);
    clock_available = 0;
    process(fx);
    CHECK(count() == 6 && type(5) == 7 && note(5) == 65);

    /* VST chunk carries the 128th row and restores without starting playback. */
    clock_available = 1; time_info.flags &= ~(1 << 1); process(fx);
    fx->setParameter(fx, param("length"), 1);
    fx->setParameter(fx, param("page"), 1);
    fx->setParameter(fx, param("cell_121"), 1); /* row 128, track 1 */
    input(fx, 0x90, 70, 99);
    display(fx, "cell_121", text); CHECK(strstr(text, "A#3") != NULL);
    fx->setParameter(fx, param("cycle_4"), 0);
    display(fx, "offset", text); CHECK(!strcmp(text, "1 2 3 -"));
    fx->setParameter(fx, param("timing"), 0.75f);
    display(fx, "timing", text); CHECK(!strcmp(text, "+25%"));
    void *chunk = NULL; intptr_t len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(len > 0 && len < 8192 && chunk);
    char saved[8192]; memcpy(saved, chunk, (size_t)len);
    fx->setParameter(fx, param("clear"), 1);
    display(fx, "cell_121", text); CHECK(strstr(text, "---") != NULL);
    CHECK(fx->dispatcher(fx, 24, 0, len, saved, 0));
    display(fx, "cell_121", text); CHECK(strstr(text, "A#3") != NULL);
    display(fx, "offset", text); CHECK(!strcmp(text, "1 2 3 -"));
    CHECK(fx->getParameter(fx, param("cycle_4")) < 0.5f);
    display(fx, "timing", text); CHECK(!strcmp(text, "+25%"));
    fx->setParameter(fx, param("timing"), 0.5f); /* playback assertion below is on-grid */
    time_info.flags |= 1 << 1; time_info.ppqPos = 31.75;
    process(fx); CHECK(count() == 6);
    time_info.flags &= ~(1 << 1); process(fx);
    time_info.flags |= 1 << 1; process(fx);
    CHECK(count() == 7 && type(6) == 6 && note(6) == 70);
    time_info.flags &= ~(1 << 1); process(fx);
    fx->setParameter(fx, param("track_select"), 5.0f / 7.0f); /* track 6 */
    fx->setParameter(fx, param("view"), 1);
    display(fx, "widehead_2", text); CHECK(strstr(text, "6:16") != NULL);
    fx->setParameter(fx, param("page"), 2.0f / 7.0f);
    fx->setParameter(fx, param("wide_1"), 1); /* track 5, row 33 */
    input(fx, 0x90, 72, 112);
    fx->setParameter(fx, param("gate"), 74.0f / 161.0f);
    fx->setParameter(fx, param("hits"), 3.0f / 8.0f);
    display(fx, "wide_1", text); CHECK(strstr(text, "C4") && strstr(text, "G75") && strstr(text, "R3"));
    display(fx, "selected", text); CHECK(strstr(text, "T5") && strstr(text, "33"));
    fx->setParameter(fx, param("nav_up"), 1);
    display(fx, "selected", text); CHECK(strstr(text, "T5") && strstr(text, "32"));
    fx->setParameter(fx, param("nav_right"), 1);
    display(fx, "selected", text); CHECK(strstr(text, "T6") && strstr(text, "32"));
    fx->setParameter(fx, param("advance"), 4.0f / 16.0f);
    fx->setParameter(fx, param("track_select"), 0);
    display(fx, "advance", text); CHECK(!strcmp(text, "+4 rows"));
    fx->setParameter(fx, param("page"), 0);
    fx->setParameter(fx, param("cell_1"), 1);
    input(fx, 0x90, 67, 100);
    display(fx, "selected", text); CHECK(strstr(text, "T1") && strstr(text, "05"));
    fx->setParameter(fx, param("track_select"), 5.0f / 7.0f);
    display(fx, "advance", text); CHECK(!strcmp(text, "+4 rows"));
    input(fx, 0x90, 69, 100);
    display(fx, "selected", text); CHECK(strstr(text, "T6") && strstr(text, "09"));
    fx->setParameter(fx, param("pitch"), 0);
    display(fx, "pitch", text); CHECK(!strcmp(text, "C-2"));
    fx->setParameter(fx, param("pitch"), 1.0f / 127.0f);
    display(fx, "pitch", text); CHECK(!strcmp(text, "C#-2"));
    fx->setParameter(fx, param("pitch"), 60.0f / 127.0f);
    display(fx, "pitch", text); CHECK(!strcmp(text, "C3"));
    fx->setParameter(fx, param("pitch"), 1);
    display(fx, "pitch", text); CHECK(!strcmp(text, "G8"));
    fx->setParameter(fx, param("pitch"), 0);
    int before_low_note = count();
    time_info.flags |= 1 << 1; time_info.ppqPos = 2.0;
    process(fx);
    CHECK(count() == before_low_note + 1 && type(before_low_note) == 6 &&
          port(before_low_note) == 0 && note(before_low_note) == 0);
    time_info.flags &= ~(1 << 1); process(fx);

    /* A double touch must not turn a condition off and straight back on. */
    fx->setParameter(fx, param("period"), 0);
    fx->setParameter(fx, param("cycle_btn_4"), 1);
    fx->setParameter(fx, param("cycle_btn_4"), 0);
    fx->setParameter(fx, param("cycle_btn_4"), 1);
    for (int i = 0; i < 20; ++i) process(fx); /* including the host's automation echoes */
    CHECK(fx->getParameter(fx, param("cycle_4")) < 0.5f);
    fx->setParameter(fx, param("cycle_btn_1"), 1);
    for (int i = 0; i < 20; ++i) process(fx);
    CHECK(fx->getParameter(fx, param("cycle_1")) < 0.5f);
    CHECK(fx->getParameter(fx, param("cycle_2")) > 0.5f);
    display(fx, "offset", text); CHECK(!strcmp(text, "- 2 3 -"));

    /* The VST project chunk must hold all eight patterns, not just the current one. */
    fx->setParameter(fx, param("advance"), 0);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    display(fx, "pattern", text); CHECK(!strcmp(text, "2 / 8"));
    fx->setParameter(fx, param("cell_1"), 1); input(fx, 0x90, 72, 100);
    fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
    fx->setParameter(fx, param("cell_1"), 1); input(fx, 0x90, 74, 100);
    chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(len > 500 && len < TB_STATE_CAP && chunk && !memcmp((char *)chunk + 16, "TBF:", 4));
    char bank[TB_STATE_CAP]; memcpy(bank, chunk, (size_t)len);
    fx->setParameter(fx, param("clear"), 1);
    CHECK(fx->dispatcher(fx, 24, 0, len, bank, 0));
    display(fx, "cell_1", text); CHECK(strstr(text, "D4") != NULL);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    display(fx, "cell_1", text); CHECK(strstr(text, "C4") != NULL);
    fx->setParameter(fx, param("pattern"), 0);
    display(fx, "cell_1", text); CHECK(strstr(text, "G3") != NULL);
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Direct hardware destination is stable in state and releases on route change. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("destination"), 3.0f / 25.0f);
    wait_display(fx, "destination", "Elektron Digitone II");
    fx->setParameter(fx, param("channel"), 2.0f / 15.0f); /* channel 3 */
    wait_display(fx, "port_status", "NO BRIDGE - MIDI: Elektron Digitone II / CH 3");
    display(fx, "head_1", text); CHECK(!strcmp(text, "1:16 H"));
    input(fx, 0x90, 60, 100);
    time_info.flags |= 1 << 1; time_info.ppqPos = 0;
    process(fx);
    CHECK(count() == 2 && type(0) == 6 && dest_client(0) == 24 && dest_port(0) == 0);
    CHECK(type(1) == 6 && dest_client(1) == 254 && channel(0) == 2 && channel(1) == 2 && note(1) == note(0));
    chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(len > 60000 && len < 65536 && chunk);
    memcpy(bank, chunk, (size_t)len);
    fail_note_off(1);
    fx->setParameter(fx, param("destination"), 0);
    CHECK(count() == 3 && type(2) == 7 && dest_client(2) == 254);
    process(fx);
    CHECK(count() == 4 && type(3) == 7 && dest_client(3) == 24 && dest_port(3) == 0);
    CHECK(fx->dispatcher(fx, 24, 0, len, bank, 0));
    wait_display(fx, "destination", "Elektron Digitone II");
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* A failed shared-output release retries only that endpoint; the hardware
     * release is not duplicated after it has already succeeded. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("destination"), 3.0f / 25.0f);
    wait_display(fx, "destination", "Elektron Digitone II");
    input(fx, 0x90, 60, 100);
    time_info.ppqPos = 0; process(fx);
    CHECK(count() == 2);
    fail_note_off_dest(254);
    fx->setParameter(fx, param("destination"), 0);
    CHECK(count() == 3 && type(2) == 7 && dest_client(2) == 24);
    process(fx);
    CHECK(count() == 4 && type(3) == 7 && dest_client(3) == 254);
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Live audition follows the selected destination and sustains until key-up.
     * Changing route/channel while held must release the original destination. */
    time_info.flags &= ~(1 << 1);
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("destination"), 3.0f / 25.0f);
    wait_display(fx, "destination", "Elektron Digitone II");
    fx->setParameter(fx, param("channel"), 8.0f / 15.0f); /* channel 9 */
    fx->setParameter(fx, param("audition"), 1);
    input(fx, 0x90, 60, 100);
    CHECK(count() == 2 && type(0) == 6 && dest_client(0) == 24 && channel(0) == 8);
    CHECK(type(1) == 6 && dest_client(1) == 254 && channel(1) == 8);
    for (int i = 0; i < 100; ++i) process(fx);
    CHECK(count() == 2);
    fx->setParameter(fx, param("destination"), 0);
    fx->setParameter(fx, param("channel"), 0);
    fail_note_off(1);
    input(fx, 0x80, 60, 0);
    CHECK(count() == 3 && type(2) == 7 && dest_client(2) == 254);
    process(fx);
    CHECK(count() == 4 && type(3) == 7 && dest_client(3) == 24 && channel(3) == 8);
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Repeated audition notes within the 40 ms echo window must still honor
     * key-up Note Off instead of swallowing it as an echo of a recent
     * audition_off(). */
    time_info.flags &= ~(1 << 1);
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("audition"), 1);
    input(fx, 0x90, 60, 100);
    CHECK(count() == 1 && type(0) == 6 && note(0) == 60);
    for (int i = 0; i < 20; ++i) process(fx); /* > 40 ms so Note On echo expires */
    input(fx, 0x90, 60, 100); /* re-trigger emits internal Note Off into echo[] */
    CHECK(count() == 3 && type(1) == 7 && note(1) == 60 && type(2) == 6 && note(2) == 60);
    process(fx); /* < 40 ms: echo[] still holds {0x80, 60, 0} */
    input(fx, 0x80, 60, 0);
    CHECK(count() == 4 && type(3) == 7 && note(3) == 60);
    /* Staccato repeat with a fresh velocity within < 40 ms must also release. */
    input(fx, 0x90, 64, 90);
    input(fx, 0x80, 64, 0);
    process(fx);
    input(fx, 0x90, 64, 95);
    process(fx);
    input(fx, 0x80, 64, 0);
    CHECK(count() == 8 && type(4) == 6 && note(4) == 64 && type(5) == 7 && note(5) == 64 &&
          type(6) == 6 && note(6) == 64 && type(7) == 7 && note(7) == 64);
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Option-arrow pitch editing uses the selected note's scale, is undoable,
     * and cannot accidentally turn a rest into a note. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("advance"), 0);
    input(fx, 0x90, 60, 95);
    keyboard(fx, TB_REMOTE_TRANSPOSE_UP);
    display(fx, "cell_1", text); CHECK(strstr(text, "C#3"));
    keyboard(fx, TB_REMOTE_TRANSPOSE_DOWN);
    display(fx, "cell_1", text); CHECK(strstr(text, "C3"));
    fx->setParameter(fx, param("undo"), 1);
    display(fx, "cell_1", text); CHECK(strstr(text, "C#3"));
    fx->setParameter(fx, param("scale"), 1.0f / 6.0f); /* C major */
    keyboard(fx, TB_REMOTE_TRANSPOSE_UP);
    display(fx, "cell_1", text); CHECK(strstr(text, "D3"));
    fx->setParameter(fx, param("cell_9"), 1);
    keyboard(fx, TB_REMOTE_TRANSPOSE_UP);
    display(fx, "cell_9", text); CHECK(strstr(text, "---"));
    fx->setParameter(fx, param("scale"), 0); /* chromatic at the MIDI limits */
    input(fx, 0x90, 0, 95);
    keyboard(fx, TB_REMOTE_TRANSPOSE_DOWN);
    display(fx, "cell_9", text); CHECK(strstr(text, "C-2"));
    keyboard(fx, TB_REMOTE_TRANSPOSE_UP);
    display(fx, "cell_9", text); CHECK(strstr(text, "C#-2"));
    input(fx, 0x90, 127, 95);
    keyboard(fx, TB_REMOTE_TRANSPOSE_UP);
    display(fx, "cell_9", text); CHECK(strstr(text, "G8"));
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 3);
    display(fx, "selected", text); CHECK(!strcmp(text, "T1  ROW 01"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* The optional Mac keyboard uses a two-CC navigation gesture. Single CCs
     * and stale prefixes cannot move the grid. The Step dock keeps editing. */
    time_info.flags &= ~(1 << 1);
    fx = VSTPluginMain(master); CHECK(fx);
    display(fx, "selected", text); CHECK(strstr(text, "T1") && strstr(text, "01"));
    input(fx, 0xb0, 119, 2);
    display(fx, "selected", text); CHECK(strstr(text, "T1") && strstr(text, "01"));
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 2);
    display(fx, "selected", text); CHECK(strstr(text, "T2") && strstr(text, "01"));
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 4);
    display(fx, "selected", text); CHECK(strstr(text, "T2") && strstr(text, "02"));
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 3);
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 3);
    display(fx, "selected", text); CHECK(strstr(text, "T2") && strstr(text, "01"));
    input(fx, 0xb0, 119, 92);
    for (int i = 0; i < 80; ++i) process(fx);
    input(fx, 0xb0, 119, 1);
    display(fx, "selected", text); CHECK(strstr(text, "T2") && strstr(text, "01"));
    fx->setParameter(fx, param("advance_mode"), 0);
    input(fx, 0x90, 60, 100);
    display(fx, "cell_2", text); CHECK(strstr(text, "C3"));
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 6); /* copy */
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 2); /* right */
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 7); /* paste */
    display(fx, "cell_3", text); CHECK(strstr(text, "C3"));
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 5); /* backspace */
    display(fx, "cell_3", text); CHECK(strstr(text, "---"));
    fx->setParameter(fx, param("undo"), 1);
    display(fx, "cell_3", text); CHECK(strstr(text, "C3"));
    fx->setParameter(fx, param("ui_mode"), 0.5f);
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 2);
    display(fx, "selected", text); CHECK(!strcmp(text, "T4  ROW 01"));
    fx->setParameter(fx, param("cell_3"), 1); /* exposed row can be tapped */
    display(fx, "selected", text); CHECK(!strcmp(text, "T3  ROW 01"));
    keyboard(fx, TB_REMOTE_OPEN_STEP); /* repeated Return leaves the Step dock open */
    CHECK(fx->getParameter(fx, param("screen_mode")) > .32f && fx->getParameter(fx, param("screen_mode")) < .34f);
    keyboard(fx, TB_REMOTE_CLOSE_POPUP);
    CHECK(fx->getParameter(fx, param("screen_mode")) == 0);
    input(fx, TB_REMOTE_STATUS, TB_REMOTE_CC, TB_REMOTE_OPEN_STEP);
    CHECK(fx->getParameter(fx, param("screen_mode")) == 0);
    keyboard(fx, TB_REMOTE_OPEN_STEP);
    for (int i=0; i<24; ++i) process(fx); /* echoes keep the dock open */
    CHECK(fx->getParameter(fx, param("screen_mode")) > .32f && fx->getParameter(fx, param("screen_mode")) < .34f);
    keyboard(fx, TB_REMOTE_TRANSPOSE_UP);
    display(fx, "cell_3", text); CHECK(strstr(text, "C#3"));
    keyboard(fx, TB_REMOTE_TRANSPOSE_DOWN);
    fx->setParameter(fx, param("timing"), 0.25f);
    fx->setParameter(fx, param("roll_length"), 2.0f/64.0f);
    fx->setParameter(fx, param("period"), 0.25f);
    display(fx, "cell_3", text); CHECK(strstr(text, "-RC"));
    keyboard(fx, TB_REMOTE_COPY);
    keyboard(fx, TB_REMOTE_DOWN);
    keyboard(fx, TB_REMOTE_PASTE);
    display(fx, "cell_11", text); CHECK(strstr(text, "C3") && strstr(text, "-RC"));
    keyboard(fx, TB_REMOTE_CLEAR);
    display(fx, "cell_11", text); CHECK(strstr(text, "---"));
    keyboard(fx, TB_REMOTE_UNDO);
    display(fx, "cell_11", text); CHECK(strstr(text, "C3"));
    keyboard(fx, TB_REMOTE_REDO);
    display(fx, "cell_11", text); CHECK(strstr(text, "---"));
    fx->setParameter(fx, param("length"), 0); /* length 1 */
    display(fx, "cell_11", text); CHECK(!strcmp(text, "  ·  ..."));
    for (int i=0; i<TB_STEPS; ++i) keyboard(fx, TB_REMOTE_DOWN);
    display(fx, "selected", text); CHECK(!strcmp(text, "T3  ROW 128"));
    keyboard(fx, TB_REMOTE_CLOSE_POPUP);
    fx->setParameter(fx, param("popup_track"), 1);
    fx->setParameter(fx, param("head_2"), 1);
    CHECK(fx->getParameter(fx, param("screen_mode")) > .66f);
    display(fx, "selected", text); CHECK(!strcmp(text, "T2  ROW 128"));
    fx->setParameter(fx, param("track_select_next"), 1);
    display(fx, "selected", text); CHECK(!strcmp(text, "T3  ROW 128"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Scale constrains the pitch Q-Link only; keyboard entry remains exact. */
    time_info.flags &= ~(1 << 1);
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("scale"), 1.0f / 7.0f); /* C major */
    input(fx, 0x90, 61, 99);
    display(fx, "pitch", text); CHECK(!strcmp(text, "C#3"));
    fx->setParameter(fx, param("pitch"), 62.0f / 127.0f);
    display(fx, "pitch", text); CHECK(!strcmp(text, "D3"));
    fx->setParameter(fx, param("pitch"), 63.0f / 127.0f);
    for (int i = 0; i < 20; ++i) process(fx);
    display(fx, "pitch", text); CHECK(!strcmp(text, "E3"));
    fx->setParameter(fx, param("pitch"), 63.0f / 127.0f);
    display(fx, "pitch", text); CHECK(!strcmp(text, "D3"));
    fx->setParameter(fx, param("scale"), 6.0f / 7.0f); /* Rytm */
    display(fx, "pitch", text); CHECK(!strcmp(text, "D3")); /* no existing-note retune */
    fx->setParameter(fx, param("pitch"), 63.0f / 127.0f);
    display(fx, "pitch", text); CHECK(!strcmp(text, "D#0"));
    fx->setParameter(fx, param("pitch"), 0);
    display(fx, "pitch", text); CHECK(!strcmp(text, "E-1"));
    fx->setParameter(fx, param("scale"), 1.0f); /* MPC Drums (C1..D#2, 36..51) */
    display(fx, "scale", text); CHECK(!strcmp(text, "MPC DRUMS"));
    fx->setParameter(fx, param("pitch"), 63.0f / 127.0f);
    display(fx, "pitch", text); CHECK(!strcmp(text, "D#2"));
    fx->setParameter(fx, param("pitch"), 0);
    display(fx, "pitch", text); CHECK(!strcmp(text, "C1"));
    fx->setParameter(fx, param("scale"), 6.0f / 7.0f); /* back to Rytm for bank round-trip */
    fx->setParameter(fx, param("swing"), 17.0f / 25.0f);
    display(fx, "swing", text); CHECK(!strcmp(text, "67%"));
    chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(len > 60000 && len < 65536 && !memcmp(chunk, "TBP:", 4) && !memcmp((char *)chunk + 16, "TB6:", 4));
    memcpy(bank, chunk, (size_t)len);
    fx->setParameter(fx, param("scale"), 0);
    CHECK(fx->dispatcher(fx, 24, 0, len, bank, 0));
    display(fx, "scale", text); CHECK(!strcmp(text, "RYTM"));
    display(fx, "swing", text); CHECK(!strcmp(text, "67%"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Track popup fill uses an explicitly selected base note, modifies only
     * that track, supports undo/redo, and survives a project round trip. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("cell_3"), 1); input(fx, 0x90, 67, 100);
    fx->setParameter(fx, param("eu_pulses"), 5.0f / 128.0f);
    fx->setParameter(fx, param("eu_note"), 63.0f / 127.0f);
    fx->setParameter(fx, param("eu_velocity"), 89.0f / 126.0f);
    display(fx, "eu_note", text); CHECK(!strcmp(text, "D#3"));
    fx->setParameter(fx, param("popup_track"), 1);
    for (int i = 0; i < 20; ++i) process(fx);
    CHECK(fx->getParameter(fx, param("ui_mode")) == 1);
    CHECK(fabsf(fx->getParameter(fx, param("screen_mode")) - 2.0f / 3.0f) < 0.001f);
    fx->setParameter(fx, param("track_page"), 1);
    CHECK(fx->getParameter(fx, param("screen_mode")) == 1);
    CHECK(fx->getParameter(fx, param("ui_mode")) == 1); /* still the same popup */
    fx->setParameter(fx, param("eu_generate"), 1);
    int notes = 0;
    for (int row = 0; row < 16; ++row) {
        char key[24]; snprintf(key, sizeof key, "cell_%d", row * 8 + 3);
        display(fx, key, text);
        if (strstr(text, "D#3")) ++notes;
        else CHECK(strstr(text, "---"));
    }
    CHECK(notes == 5);
    display(fx, "cell_1", text); CHECK(strstr(text, "---"));
    fx->setParameter(fx, param("undo"), 1);
    display(fx, "cell_3", text); CHECK(strstr(text, "G3"));
    fx->setParameter(fx, param("redo"), 1);
    display(fx, "cell_3", text); CHECK(strstr(text, "D#3"));
    fx->setParameter(fx, param("roll_length"), 2.0f / 64.0f);
    fx->setParameter(fx, param("roll_end_velocity"), 119.0f / 126.0f);
    display(fx, "roll_length", text); CHECK(!strcmp(text, "2 steps"));
    display(fx, "roll_end_velocity", text); CHECK(!strcmp(text, "120"));
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    fx->setParameter(fx, param("pattern"), 0);
    chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(len > 60000 && len < 65536 && !memcmp(chunk, "TBP:", 4) && !memcmp((char *)chunk + 16, "TB8:", 4));
    memcpy(bank, chunk, (size_t)len);
    fx->setParameter(fx, param("clear"), 1);
    CHECK(fx->dispatcher(fx, 24, 0, len, bank, 0));
    display(fx, "cell_3", text); CHECK(strstr(text, "D#3"));
    display(fx, "roll_length", text); CHECK(!strcmp(text, "2 steps"));
    display(fx, "roll_end_velocity", text); CHECK(!strcmp(text, "120"));
    fx->setParameter(fx, param("defaults"), 1);
    display(fx, "roll_length", text); CHECK(!strcmp(text, "OFF"));
    display(fx, "cell_3", text); CHECK(strstr(text, "D#3"));
    fx->setParameter(fx, param("popup_close"), 1);
    for (int i = 0; i < 20; ++i) process(fx);
    CHECK(fx->getParameter(fx, param("ui_mode")) == 0);
    CHECK(fx->getParameter(fx, param("screen_mode")) == 0);
    fx->setParameter(fx, param("popup_step"), 1);
    for (int i = 0; i < 20; ++i) process(fx);
    CHECK(fx->getParameter(fx, param("ui_mode")) == 0.5f);
    fx->setParameter(fx, param("page"), 1); /* rows 113-128 */
    fx->setParameter(fx, param("cell_115"), 1); /* track 3, row 127 */
    for (int i = 0; i < 100; ++i) process(fx);
    fx->setParameter(fx, param("row_cursor"), 1);
    display(fx, "selected", text); CHECK(strstr(text, "T3") && strstr(text, "128"));
    fx->setParameter(fx, param("row_cursor"), 0.99f);
    display(fx, "selected", text); CHECK(strstr(text, "T3") && strstr(text, "127"));
    fx->setParameter(fx, param("advance_by"), 3.0f / 15.0f);
    fx->setParameter(fx, param("advance_mode"), 1);
    display(fx, "advance", text); CHECK(!strcmp(text, "+4 rows"));
    fx->setParameter(fx, param("advance_mode"), 0);
    display(fx, "advance", text); CHECK(!strcmp(text, "HOLD"));
    fx->setParameter(fx, param("advance_mode"), 1);
    display(fx, "advance", text); CHECK(!strcmp(text, "+4 rows"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* On the MPC, a cell's focus button may write an endpoint before the
     * separate cell-selection action. It must not change the active page. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("cell_49"), 1); /* track 1, row 7 */
    for (int i = 0; i < 100; ++i) process(fx);
    fx->setParameter(fx, param("row_cursor"), 1); /* button down, before tap */
    fx->setParameter(fx, param("cell_17"), 1); /* track 1, row 3 */
    display(fx, "selected", text); CHECK(strstr(text, "T1") && strstr(text, "03"));
    display(fx, "page", text); CHECK(!strcmp(text, "01-16"));
    fx->setParameter(fx, param("page"), 1); /* page 8 (113-128) */
    fx->setParameter(fx, param("cell_49"), 1); /* row 119 */
    for (int i = 0; i < 100; ++i) process(fx);
    fx->setParameter(fx, param("row_cursor"), 0); /* opposite endpoint on touch */
    fx->setParameter(fx, param("cell_17"), 1); /* row 115 */
    display(fx, "selected", text); CHECK(strstr(text, "T1") && strstr(text, "115"));
    display(fx, "page", text); CHECK(!strcmp(text, "113-128"));
    fx->setParameter(fx, param("page"), 0);
    fx->setParameter(fx, param("cell_121"), 1); /* row 16 */
    for (int i = 0; i < 100; ++i) process(fx);
    float cursor = fx->getParameter(fx, param("row_cursor"));
    fx->setParameter(fx, param("row_cursor"), cursor + 0.01f);
    display(fx, "selected", text); CHECK(strstr(text, "T1") && strstr(text, "17"));
    display(fx, "page", text); CHECK(!strcmp(text, "17-32"));
    cursor = fx->getParameter(fx, param("row_cursor"));
    fx->setParameter(fx, param("row_cursor"), cursor - 0.01f);
    display(fx, "selected", text); CHECK(strstr(text, "T1") && strstr(text, "16"));
    display(fx, "page", text); CHECK(!strcmp(text, "01-16"));
    fx->setParameter(fx, param("cell_9"), 1); /* row 2 */
    for (int i = 0; i < 100; ++i) process(fx);
    fx->setParameter(fx, param("row_cursor"), 0);
    display(fx, "selected", text); CHECK(strstr(text, "T1") && strstr(text, "01"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Global key shares both the scale and root without destroying individual
     * track settings, including through a real VST project chunk. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("scale"), 1.0f / 7.0f); /* D major */
    fx->setParameter(fx, param("root"), 2.0f / 11.0f);
    fx->setParameter(fx, param("track_select"), 1.0f / 7.0f);
    fx->setParameter(fx, param("scale"), 2.0f / 7.0f); /* F minor */
    fx->setParameter(fx, param("root"), 5.0f / 11.0f);
    fx->setParameter(fx, param("track_select"), 0);
    fx->setParameter(fx, param("key_scope"), 1);
    fx->setParameter(fx, param("track_select"), 1.0f / 7.0f);
    display(fx, "scale", text); CHECK(!strcmp(text, "MAJOR"));
    display(fx, "root", text); CHECK(!strcmp(text, "D"));
    fx->setParameter(fx, param("scale"), 3.0f / 7.0f); /* G Dorian */
    fx->setParameter(fx, param("root"), 7.0f / 11.0f);
    for (int i = 0; i < 30; ++i) process(fx);
    fx->setParameter(fx, param("track_select"), 0);
    display(fx, "scale", text); CHECK(!strcmp(text, "DORIAN"));
    display(fx, "root", text); CHECK(!strcmp(text, "G"));
    fx->setParameter(fx, param("key_scope"), 0);
    display(fx, "scale", text); CHECK(!strcmp(text, "MAJOR"));
    display(fx, "root", text); CHECK(!strcmp(text, "D"));
    fx->setParameter(fx, param("track_select"), 1.0f / 7.0f);
    display(fx, "scale", text); CHECK(!strcmp(text, "NAT MINOR"));
    display(fx, "root", text); CHECK(!strcmp(text, "F"));
    fx->setParameter(fx, param("key_scope"), 1);
    fx->setParameter(fx, param("pitch"), 61.0f / 127.0f);
    display(fx, "pitch", text); CHECK(!strcmp(text, "D3"));
    chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(len > 60000 && len < 65536 && !memcmp(chunk, "TBP:", 4) && !memcmp((char *)chunk + 16, "TBB:", 4));
    memcpy(bank, chunk, (size_t)len);
    fx->setParameter(fx, param("key_scope"), 0);
    CHECK(fx->dispatcher(fx, 24, 0, len, bank, 0));
    for (int i = 0; i < 30; ++i) process(fx);
    CHECK(fx->getParameter(fx, param("key_scope")) == 1);
    display(fx, "scale", text); CHECK(!strcmp(text, "DORIAN"));
    display(fx, "root", text); CHECK(!strcmp(text, "G"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Input is heard and displayed in scale, but the source note remains
     * reversible. Note-off follows the input key even if audition was snapped. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("scale"), 1.0f / 6.0f); /* C major */
    fx->setParameter(fx, param("input_scale"), 1);
    fx->setParameter(fx, param("audition"), 1);
    input(fx, 0x90, 61, 80); /* C# snaps down to C */
    CHECK(count() == 1 && type(0) == 6 && port(0) == 0 && note(0) == 60);
    display(fx, "cell_1", text); CHECK(strstr(text, "C3"));
    for (int i = 0; i < 30; ++i) process(fx); /* host echoes the displayed pitch */
    input(fx, 0x80, 61, 0);
    CHECK(count() == 2 && type(1) == 7 && note(1) == 60);
    fx->setParameter(fx, param("audition"), 0);
    fx->setParameter(fx, param("scale"), 0);
    display(fx, "cell_1", text); CHECK(strstr(text, "C#3"));
    fx->setParameter(fx, param("scale"), 1.0f / 7.0f);
    fx->setParameter(fx, param("key_scope"), 1);
    fx->setParameter(fx, param("root"), 2.0f / 11.0f); /* C major -> D major */
    display(fx, "cell_1", text); CHECK(strstr(text, "D3"));
    for (int i = 0; i < 30; ++i) process(fx); /* echo the transposed pitch */
    fx->setParameter(fx, param("scale"), 6.0f / 7.0f); /* RYTM wraps by octave */
    fx->setParameter(fx, param("cell_9"), 1);
    input(fx, 0x90, 60, 90);
    display(fx, "cell_9", text); CHECK(strstr(text, "C0"));
    fx->setParameter(fx, param("scale"), 0);
    display(fx, "cell_9", text); CHECK(strstr(text, "C3"));
    display(fx, "cell_1", text); CHECK(strstr(text, "C#3"));
    chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(len > 60000 && len < 65536 && !memcmp(chunk, "TBP:", 4) && !memcmp((char *)chunk + 16, "TBB:", 4));
    memcpy(bank, chunk, (size_t)len);
    fx->setParameter(fx, param("clear"), 1);
    CHECK(fx->dispatcher(fx, 24, 0, len, bank, 0));
    CHECK(fx->getParameter(fx, param("input_scale")) == 1);
    display(fx, "cell_9", text); CHECK(strstr(text, "C3"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* A single output's identity follows a project through instance restart;
     * an invalid identity envelope cannot replace the pattern. Old unwrapped
     * project chunks still restore their notes. */
    fx = VSTPluginMain(master); CHECK(fx && ports() == 1);
    char saved_client[32]; snprintf(saved_client, sizeof saved_client, "%s", client_name());
    input(fx, 0x90, 65, 100);
    chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(len > 16 && len < (intptr_t)sizeof saved && !memcmp(chunk, "TBP:", 4));
    memcpy(saved, chunk, (size_t)len);
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);
    fx = VSTPluginMain(master); CHECK(fx && ports() == 1);
    CHECK(fx->dispatcher(fx, 24, 0, len, saved, 0));
    CHECK(!strcmp(client_name(), saved_client));
    display(fx, "cell_1", text); CHECK(strstr(text, "F3"));
    char broken[8192]; memcpy(broken, saved, (size_t)len);
    broken[13] = broken[13] == '0' ? '1' : '0';
    fx->dispatcher(fx, 24, 0, len, broken, 0);
    CHECK(!strcmp(client_name(), saved_client));
    display(fx, "cell_1", text); CHECK(strstr(text, "F3"));
    fx->setParameter(fx, param("clear"), 1);
    CHECK(fx->dispatcher(fx, 24, 0, len - 16, saved + 16, 0));
    display(fx, "cell_1", text); CHECK(strstr(text, "F3"));
    CHECK(!strcmp(client_name(), saved_client));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Shift-wheel extends a contiguous range, including rests. The ordinary
     * wheel clears it, and one paste is one undoable operation. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("advance"), 0);
    fx->setParameter(fx, param("cell_9"), 1); input(fx, 0x90, 60, 95);
    fx->setParameter(fx, param("cell_25"), 1); input(fx, 0x90, 64, 110);
    time_info.flags &= ~(1 << 1);
    for (int i = 0; i < 50; ++i) process(fx);
    fx->setParameter(fx, param("cell_9"), 1);
    wheel(fx, 1, 1); wheel(fx, 1, 1);
    for (int i = 0; i < 100; ++i) process(fx); /* MPC echoes every highlight change */
    display(fx, "selected", text); CHECK(!strcmp(text, "T1  ROWS 02-04"));
    CHECK(fx->getParameter(fx, param("cell_9")) == 1);
    CHECK(fx->getParameter(fx, param("cell_17")) == 1);
    CHECK(fx->getParameter(fx, param("cell_25")) == 1);
    CHECK(fx->getParameter(fx, param("cell_33")) == 0);
    fx->setParameter(fx, param("copy_step"), 1);
    display(fx, "port_status", text); CHECK(!strcmp(text, "COPIED 3 STEPS"));
    fx->setParameter(fx, param("cell_34"), 1);
    fx->setParameter(fx, param("paste_step"), 1);
    display(fx, "cell_34", text); CHECK(strstr(text, "C3"));
    display(fx, "cell_42", text); CHECK(strstr(text, "---"));
    display(fx, "cell_50", text); CHECK(strstr(text, "E3"));
    fx->setParameter(fx, param("undo"), 1);
    display(fx, "cell_34", text); CHECK(strstr(text, "---"));
    display(fx, "cell_50", text); CHECK(strstr(text, "---"));
    fx->setParameter(fx, param("redo"), 1);
    display(fx, "cell_34", text); CHECK(strstr(text, "C3"));
    display(fx, "cell_50", text); CHECK(strstr(text, "E3"));
    fx->setParameter(fx, param("cell_50"), 1);
    wheel(fx, -1, 1); wheel(fx, -1, 1);
    display(fx, "selected", text); CHECK(!strcmp(text, "T2  ROWS 05-07"));
    wheel(fx, 1, 0);
    display(fx, "selected", text); CHECK(!strcmp(text, "T2  ROW 06"));
    CHECK(fx->getParameter(fx, param("cell_34")) == 0);
    CHECK(fx->getParameter(fx, param("cell_42")) == 1);
    CHECK(fx->getParameter(fx, param("cell_50")) == 0);

    /* A range can cross a sixteen-row page boundary. */
    fx->setParameter(fx, param("cell_121"), 1);
    wheel(fx, 1, 1); wheel(fx, 1, 1);
    display(fx, "selected", text); CHECK(!strcmp(text, "T1  ROWS 16-18"));
    display(fx, "page", text); CHECK(!strcmp(text, "17-32"));
    CHECK(fx->getParameter(fx, param("cell_1")) == 1);
    CHECK(fx->getParameter(fx, param("cell_9")) == 1);
    fx->setParameter(fx, param("page"), 0);
    CHECK(fx->getParameter(fx, param("cell_121")) == 1);
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* The Mac helper's held Shift modifier extends mouse-selected cells in
     * one track, expires if the helper disappears, and leaves copying intact. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("advance"), 0);
    fx->setParameter(fx, param("cell_9"), 1); input(fx, 0x90, 60, 95);
    fx->setParameter(fx, param("cell_25"), 1); input(fx, 0x90, 64, 110);
    for (int i = 0; i < 50; ++i) process(fx);
    fx->setParameter(fx, param("cell_9"), 1);
    for (int i = 0; i < 50; ++i) process(fx);
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 8);
    fx->setParameter(fx, param("cell_25"), 1);
    for (int i = 0; i < 50; ++i) process(fx);
    display(fx, "selected", text); CHECK(!strcmp(text, "T1  ROWS 02-04"));
    CHECK(fx->getParameter(fx, param("cell_9")) == 1);
    CHECK(fx->getParameter(fx, param("cell_17")) == 1);
    CHECK(fx->getParameter(fx, param("cell_25")) == 1);
    fx->setParameter(fx, param("cell_1"), 1);
    display(fx, "selected", text); CHECK(!strcmp(text, "T1  ROWS 01-02"));
    for (int i = 0; i < 50; ++i) process(fx);
    fx->setParameter(fx, param("cell_25"), 1);
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 9);
    fx->setParameter(fx, param("copy_step"), 1);
    fx->setParameter(fx, param("cell_34"), 1);
    fx->setParameter(fx, param("paste_step"), 1);
    display(fx, "cell_34", text); CHECK(strstr(text, "C3"));
    display(fx, "cell_42", text); CHECK(strstr(text, "---"));
    display(fx, "cell_50", text); CHECK(strstr(text, "E3"));
    fx->setParameter(fx, param("undo"), 1);
    display(fx, "cell_34", text); CHECK(strstr(text, "---"));
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 8);
    fx->setParameter(fx, param("cell_35"), 1); /* another track starts a new selection */
    display(fx, "selected", text); CHECK(!strcmp(text, "T3  ROW 05"));
    fx->setParameter(fx, param("cell_43"), 1);
    display(fx, "selected", text); CHECK(!strcmp(text, "T3  ROWS 05-06"));
    struct timespec shift_timeout = {1, 100000000}; nanosleep(&shift_timeout, NULL);
    fx->setParameter(fx, param("cell_51"), 1);
    display(fx, "selected", text); CHECK(!strcmp(text, "T3  ROW 07"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Individual selection keeps gaps intact through edits, copy, cut and undo. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("advance"), 0);
    fx->setParameter(fx, param("cell_1"), 1); input(fx, 0x90, 60, 80);
    fx->setParameter(fx, param("cell_9"), 1); input(fx, 0x90, 62, 90);
    fx->setParameter(fx, param("cell_17"), 1); input(fx, 0x90, 64, 100);
    fx->setParameter(fx, param("cell_10"), 1); input(fx, 0x90, 65, 110);
    fx->setParameter(fx, param("cell_1"), 1);
    fx->setParameter(fx, param("select_mode"), 1);
    CHECK(fx->getParameter(fx, param("select_mode")) == 1);
    fx->setParameter(fx, param("cell_17"), 1);
    fx->setParameter(fx, param("cell_9"), 1);
    CHECK(fx->getParameter(fx, param("cell_9")) == 1);
    fx->setParameter(fx, param("cell_9"), 1);
    CHECK(fx->getParameter(fx, param("cell_1")) == 1);
    CHECK(fx->getParameter(fx, param("cell_9")) == 0);
    CHECK(fx->getParameter(fx, param("cell_17")) == 1);
    fx->setParameter(fx, param("velocity"), 1);
    display(fx, "cell_1", text); CHECK(strstr(text, "127"));
    display(fx, "cell_9", text); CHECK(strstr(text, "090"));
    display(fx, "cell_17", text); CHECK(strstr(text, "127"));
    keyboard(fx, TB_REMOTE_UNDO);
    display(fx, "cell_1", text); CHECK(strstr(text, "080"));
    display(fx, "cell_17", text); CHECK(strstr(text, "100"));
    fx->setParameter(fx, param("cell_17"), 1); /* add row 3 back to row 1 */
    keyboard(fx, TB_REMOTE_COPY);
    display(fx, "port_status", text); CHECK(!strcmp(text, "COPIED 2 STEPS"));
    keyboard(fx, TB_REMOTE_CUT);
    display(fx, "cell_1", text); CHECK(strstr(text, "---"));
    display(fx, "cell_9", text); CHECK(strstr(text, "D3"));
    display(fx, "cell_17", text); CHECK(strstr(text, "---"));
    keyboard(fx, TB_REMOTE_UNDO);
    display(fx, "cell_1", text); CHECK(strstr(text, "C3"));
    display(fx, "cell_17", text); CHECK(strstr(text, "E3"));
    fx->setParameter(fx, param("cell_2"), 1); /* track change turns SELECT off */
    CHECK(fx->getParameter(fx, param("select_mode")) == 0);
    for (int i = 0; i < 24; ++i) process(fx);
    CHECK(fx->getParameter(fx, param("select_mode")) == 0);
    keyboard(fx, TB_REMOTE_PASTE);
    display(fx, "cell_2", text); CHECK(strstr(text, "C3"));
    display(fx, "cell_10", text); CHECK(strstr(text, "F3")); /* untouched gap */
    display(fx, "cell_18", text); CHECK(strstr(text, "E3"));
    keyboard(fx, TB_REMOTE_UNDO);
    display(fx, "cell_2", text); CHECK(strstr(text, "---"));
    display(fx, "cell_10", text); CHECK(strstr(text, "F3"));
    keyboard(fx, TB_REMOTE_SELECT_ALL);
    CHECK(fx->getParameter(fx, param("cell_2")) == 1);
    CHECK(fx->getParameter(fx, param("cell_122")) == 1);
    fx->setParameter(fx, param("page"), 1);
    CHECK(fx->getParameter(fx, param("cell_122")) == 1); /* row 64 */
    fx->setParameter(fx, param("page"), 0);
    fx->setParameter(fx, param("cell_1"), 1);
    fx->setParameter(fx, param("select_mode"), 1);
    fx->setParameter(fx, param("cell_17"), 1);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    CHECK(fx->getParameter(fx, param("select_mode")) == 0);
    CHECK(fx->getParameter(fx, param("cell_1")) + fx->getParameter(fx, param("cell_17")) <= 1);
    keyboard(fx, TB_REMOTE_SHIFT_DOWN);
    keyboard(fx, TB_REMOTE_DOWN); keyboard(fx, TB_REMOTE_DOWN); keyboard(fx, TB_REMOTE_UP);
    keyboard(fx, TB_REMOTE_SHIFT_UP);
    display(fx, "selected", text); CHECK(strstr(text, "ROWS"));
    keyboard(fx, TB_REMOTE_TOGGLE_DOWN);
    fx->setParameter(fx, param("cell_33"), 1);
    keyboard(fx, TB_REMOTE_TOGGLE_UP);
    CHECK(fx->getParameter(fx, param("cell_33")) == 1);
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Removing the final selected step must not edit the cursor behind it. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("advance"), 0);
    input(fx, 0x90, 60, 95);
    fx->setParameter(fx, param("select_mode"), 1);
    fx->setParameter(fx, param("cell_1"), 1);
    CHECK(fx->getParameter(fx, param("cell_1")) == 0);
    fx->setParameter(fx, param("clear"), 1);
    fx->setParameter(fx, param("velocity"), 1);
    keyboard(fx, TB_REMOTE_CUT);
    display(fx, "cell_1", text); CHECK(strstr(text, "C3") && strstr(text, "095"));
    fx->setParameter(fx, param("cell_17"), 1);
    fx->setParameter(fx, param("page"), 1.0f / 7.0f);
    fx->setParameter(fx, param("cell_1"), 1); /* row 17 */
    CHECK(fx->getParameter(fx, param("cell_1")) == 1);
    fx->setParameter(fx, param("page"), 0);
    CHECK(fx->getParameter(fx, param("cell_17")) == 1);
    fx->setParameter(fx, param("cell_2"), 1);
    CHECK(fx->getParameter(fx, param("select_mode")) == 0);
    CHECK(fx->getParameter(fx, param("cell_17")) == 0);
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Undo can restore an older cursor on another track. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("advance"), 0);
    input(fx, 0x90, 60, 95);
    fx->setParameter(fx, param("cell_2"), 1);
    fx->setParameter(fx, param("select_mode"), 1);
    keyboard(fx, TB_REMOTE_UNDO);
    CHECK(fx->getParameter(fx, param("select_mode")) == 0);
    display(fx, "selected", text); CHECK(strstr(text, "T1"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* An out-of-bounds paste reports the problem and leaves the pattern intact. */
    fx = VSTPluginMain(master); CHECK(fx);
    wheel(fx, 1, 1); wheel(fx, 1, 1);
    fx->setParameter(fx, param("copy_step"), 1);
    fx->setParameter(fx, param("page"), 1);
    fx->setParameter(fx, param("cell_121"), 1); /* last row of page 4 */
    chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(len > 0 && len < (intptr_t)sizeof saved);
    memcpy(saved, chunk, (size_t)len);
    fx->setParameter(fx, param("paste_step"), 1);
    display(fx, "port_status", text); CHECK(!strcmp(text, "PASTE: OUT OF ROWS"));
    chunk = NULL; CHECK(fx->dispatcher(fx, 23, 0, 0, &chunk, 0) == len);
    CHECK(!memcmp(saved, chunk, (size_t)len));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Whole-pattern clipboard follows the user across slots and pastes as one
     * undoable change, while the source pattern remains independent. */
    fx = VSTPluginMain(master); CHECK(fx);
    input(fx, 0x90, 60, 95);
    fx->setParameter(fx, param("cell_2"), 1); input(fx, 0x90, 67, 110);
    fx->setParameter(fx, param("copy_pattern"), 1);
    fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
    input(fx, 0x90, 72, 90);
    fx->setParameter(fx, param("paste_pattern"), 1);
    display(fx, "cell_1", text); CHECK(strstr(text, "C3"));
    display(fx, "cell_2", text); CHECK(strstr(text, "G3"));
    fx->setParameter(fx, param("undo"), 1);
    display(fx, "cell_1", text); CHECK(strstr(text, "C4"));
    display(fx, "cell_2", text); CHECK(strstr(text, "---"));
    fx->setParameter(fx, param("redo"), 1);
    display(fx, "cell_2", text); CHECK(strstr(text, "G3"));
    fx->setParameter(fx, param("pattern"), 0);
    display(fx, "cell_2", text); CHECK(strstr(text, "G3"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* The track override affects audition and playback but leaves the
     * recorded keyboard velocity intact, including after a project reload. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("audition"), 1);
    fx->setParameter(fx, param("velocity_mode"), 0.5f);
    fx->setParameter(fx, param("velocity_scale"), 149.0f / 199.0f);
    input(fx, 0x90, 60, 40);
    CHECK(count() == 1 && velocity(0) == 60);
    display(fx, "velocity", text); CHECK(!strcmp(text, "40 > 60"));
    display(fx, "cell_1", text); CHECK(strstr(text, "040"));
    input(fx, 0x80, 60, 0);
    chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
    CHECK(len > 60000 && len < (intptr_t)sizeof bank && !memcmp((char *)chunk + 16, "TBC:", 4));
    memcpy(bank, chunk, (size_t)len);
    fx->setParameter(fx, param("velocity_mode"), 0);
    CHECK(fx->dispatcher(fx, 24, 0, len, bank, 0));
    CHECK(fx->getParameter(fx, param("velocity_mode")) == 0.5f);
    display(fx, "velocity", text); CHECK(!strcmp(text, "40 > 60"));
    input(fx, 0x90, 62, 40);
    CHECK(count() >= 3 && velocity(count() - 1) == 60);
    input(fx, 0x80, 62, 0);
    fx->setParameter(fx, param("velocity_mode"), 1);
    fx->setParameter(fx, param("velocity_fixed"), 79.0f / 126.0f);
    input(fx, 0x90, 64, 40);
    CHECK(velocity(count() - 1) == 80);
    display(fx, "velocity", text); CHECK(!strcmp(text, "40 > 80"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* The on-screen MIDI arrows use the same per-track parameters as Q-Links. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("channel_next"), 1);
    display(fx, "channel", text); CHECK(!strcmp(text, "2"));
    fx->setParameter(fx, param("channel_prev"), 1);
    display(fx, "channel", text); CHECK(!strcmp(text, "1"));
    fx->setParameter(fx, param("destination_next"), 1);
    wait_display(fx, "destination", "MPC One MIDI");
    fx->setParameter(fx, param("destination_prev"), 1);
    wait_display(fx, "destination", "MPC");
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Wheel increments observed on a previously focused PASTE button must
     * not repeat the paste; only a real full button press may trigger it. */
    fx = VSTPluginMain(master); CHECK(fx);
    input(fx, 0x90, 60, 100);
    fx->setParameter(fx, param("copy_step"), 1);
    fx->setParameter(fx, param("cell_9"), 1);
    fx->setParameter(fx, param("paste_step"), 0.99f);
    fx->setParameter(fx, param("paste_step"), 0.01f);
    display(fx, "cell_9", text); CHECK(strstr(text, "---"));
    fx->setParameter(fx, param("paste_step"), 1);
    display(fx, "cell_9", text); CHECK(strstr(text, "C3"));
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Shift-wheel over rows 1-4 applies the bottom-row edits to every selected step.
     * One undo puts the whole velocity edit back, and a plain wheel clears the range. */
    fx = VSTPluginMain(master); CHECK(fx);
    time_info.flags &= ~(1 << 1);
    fx->setParameter(fx, param("advance"), 0);
    {
        static const int notes[] = {60, 62, 64, 67};
        static const int vels[] = {80, 90, 100, 110};
        static const char *cells[] = {"cell_1", "cell_9", "cell_17", "cell_25"};
        static const char *wides[] = {"wide_1", "wide_5", "wide_9", "wide_13"};
        for (int i = 0; i < 4; ++i) {
            fx->setParameter(fx, param(cells[i]), 1);
            input(fx, 0x90, (uint8_t)notes[i], (uint8_t)vels[i]);
        }
        fx->setParameter(fx, param("cell_1"), 1);
        wheel(fx, 1, 1); wheel(fx, 1, 1); wheel(fx, 1, 1);
        for (int i = 0; i < 40; ++i) process(fx);
        display(fx, "selected", text); CHECK(!strcmp(text, "T1  ROWS 01-04"));
        CHECK(fx->getParameter(fx, param("cell_1")) == 1);
        CHECK(fx->getParameter(fx, param("cell_9")) == 1);
        CHECK(fx->getParameter(fx, param("cell_17")) == 1);
        CHECK(fx->getParameter(fx, param("cell_25")) == 1);
        CHECK(fx->getParameter(fx, param("cell_33")) == 0);
        fx->setParameter(fx, param("velocity"), 1);
        for (int i = 0; i < 4; ++i) {
            display(fx, cells[i], text); CHECK(strstr(text, "127"));
        }
        display(fx, "selected", text); CHECK(!strcmp(text, "T1  ROWS 01-04"));
        fx->setParameter(fx, param("undo"), 1);
        for (int i = 0; i < 20; ++i) process(fx);
        display(fx, cells[0], text); CHECK(strstr(text, "080"));
        display(fx, cells[1], text); CHECK(strstr(text, "090"));
        display(fx, cells[2], text); CHECK(strstr(text, "100"));
        display(fx, cells[3], text); CHECK(strstr(text, "110"));
        display(fx, "selected", text); CHECK(!strcmp(text, "T1  ROW 04"));
        CHECK(fx->getParameter(fx, param("cell_25")) == 1);
        CHECK(fx->getParameter(fx, param("cell_1")) == 0);
        fx->setParameter(fx, param("cell_1"), 1);
        wheel(fx, 1, 1); wheel(fx, 1, 1); wheel(fx, 1, 1);
        for (int i = 0; i < 40; ++i) process(fx);
        fx->setParameter(fx, param("gate"), 1);
        for (int i = 0; i < 4; ++i) {
            display(fx, wides[i], text); CHECK(strstr(text, "G32s"));
        }
        fx->setParameter(fx, param("timing"), 0.75f);
        for (int i = 0; i < 4; ++i) {
            display(fx, cells[i], text); CHECK(strstr(text, "+"));
        }
        fx->setParameter(fx, param("pitch"), 72.0f / 127.0f);
        display(fx, "pitch", text); CHECK(!strcmp(text, "C4"));
        display(fx, cells[0], text); CHECK(strstr(text, "F3"));
        display(fx, cells[1], text); CHECK(strstr(text, "G3"));
        display(fx, cells[2], text); CHECK(strstr(text, "A3"));
        display(fx, cells[3], text); CHECK(strstr(text, "C4"));
        fx->setParameter(fx, param("roll_length"), 2.0f / 64.0f);
        display(fx, "roll_length", text); CHECK(!strcmp(text, "2 steps"));
        for (int i = 0; i < 4; ++i) {
            display(fx, cells[i], text); CHECK(strstr(text, "R"));
        }
        fx->setParameter(fx, param("period"), 0.25f);
        display(fx, "period", text); CHECK(!strcmp(text, "4 cycles"));
        display(fx, "selected", text); CHECK(!strcmp(text, "T1  ROWS 01-04"));
        CHECK(fx->getParameter(fx, param("cell_1")) == 1);
        CHECK(fx->getParameter(fx, param("cell_25")) == 1);
        wheel(fx, 1, 0);
        for (int i = 0; i < 40; ++i) process(fx);
        display(fx, "selected", text); CHECK(!strcmp(text, "T1  ROW 05"));
        CHECK(fx->getParameter(fx, param("cell_33")) == 1);
        CHECK(fx->getParameter(fx, param("cell_1")) == 0);
        CHECK(fx->getParameter(fx, param("cell_9")) == 0);
        CHECK(fx->getParameter(fx, param("cell_17")) == 0);
        CHECK(fx->getParameter(fx, param("cell_25")) == 0);
        for (int i = 0; i < 4; ++i) {
            fx->setParameter(fx, param(cells[i]), 1);
            display(fx, "period", text); CHECK(!strcmp(text, "4 cycles"));
            display(fx, "roll_length", text); CHECK(!strcmp(text, "2 steps"));
            display(fx, "timing", text); CHECK(!strcmp(text, "+25%"));
        }
    }
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);

    /* Native MPC bridge mode: per-track transpose, Euclid, and live Row 0 pattern bank. */
    {
        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.rev = 1;
        nm.len_ticks = 3840;
        nm.notes[0] = (MockMpcNote){ 0, 240, 36, 110, 100 };   /* step 0: C1 */
        nm.notes[1] = (MockMpcNote){ 960, 240, 38, 100, 100 }; /* step 4: D1 */
        nm.count = 2;
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_native_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);

        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");
        CHECK(fx->getParameter(fx, param("bridge_missing")) < 0.5f);
        display(fx, "head_1", text); CHECK(!strcmp(text, "Drums DRM"));
        display(fx, "head_2", text); CHECK(text[0] == '\0');
        display(fx, "cell_2", text); CHECK(text[0] == '\0');
        display(fx, "cell_1", text); CHECK(strstr(text, "C1") != NULL);
        display(fx, "cell_33", text); CHECK(strstr(text, "D1") != NULL);

        /* Long native gate: setting gate to max (code 162 = 32 steps) writes 7680 ticks to MPC. */
        fx->setParameter(fx, param("cell_1"), 1.0f);
        fx->setParameter(fx, param("gate"), 1.0f);
        int got_long = 0;
        for (int tries = 0; tries < 50 && !got_long; ++tries) {
            process(fx);
            pthread_mutex_lock(&nm.mu);
            for (int i = 0; i < nm.count; ++i) {
                if (nm.notes[i].tick == 0 && nm.notes[i].len == 7680) { got_long = 1; break; }
            }
            pthread_mutex_unlock(&nm.mu);
            if (!got_long) {
                struct timespec ts = { 0, 20000000L };
                nanosleep(&ts, NULL);
            }
        }
        CHECK(got_long);
        wait_display(fx, "gate", "32 st");

        /* Per-track transpose +1 / -1 rewrites all notes on the live MPC clip. */
        fx->setParameter(fx, param("track_up"), 1);
        CHECK(nm_wait_note(&nm, 0, 37, 2) && nm_has_note(&nm, 960, 39));
        display(fx, "cell_1", text); CHECK(strstr(text, "C#1") != NULL);
        display(fx, "cell_33", text); CHECK(strstr(text, "D#1") != NULL);
        fx->setParameter(fx, param("track_down"), 1);
        CHECK(nm_wait_note(&nm, 0, 36, 2) && nm_has_note(&nm, 960, 38));
        display(fx, "cell_1", text); CHECK(strstr(text, "C1") != NULL);

        /* Pattern switching swaps live MPC Row 0 clips across P1..P8. */
        fx->setParameter(fx, param("pattern_next"), 1);
        display(fx, "pattern", text); CHECK(!strcmp(text, "2 / 8"));
        display(fx, "port_status", text); CHECK(strstr(text, "[P2]") != NULL);
        CHECK(nm_wait_note(&nm, 0, -1, 0));
        display(fx, "cell_1", text); CHECK(strstr(text, "---") != NULL);

        /* Enter a note in P2 on drum track (67 folds to 51 = D#2), switch back to P1 -> restores P1's notes on MPC Row 0! */
        input(fx, 0x90, 67, 100);
        CHECK(nm_wait_note(&nm, 0, tb_mpc_drum_wrap(67), 1));
        fx->setParameter(fx, param("pattern_prev"), 1);
        display(fx, "pattern", text); CHECK(!strcmp(text, "1 / 8"));
        CHECK(nm_wait_note(&nm, 0, 36, 2) && nm_has_note(&nm, 960, 38));
        display(fx, "cell_1", text); CHECK(strstr(text, "C1") != NULL);

        /* Copy P1, switch to P3, Paste P1 -> clones P1 onto MPC Row 0 for P3. */
        fx->setParameter(fx, param("copy_pattern"), 1);
        fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
        display(fx, "pattern", text); CHECK(!strcmp(text, "3 / 8"));
        CHECK(nm_wait_note(&nm, 0, -1, 0));
        fx->setParameter(fx, param("paste_pattern"), 1);
        CHECK(nm_wait_note(&nm, 0, 36, 2) && nm_has_note(&nm, 960, 38));

        /* Euclid GENERATE writes Euclidean pulses natively onto MPC Row 0. */
        fx->setParameter(fx, param("eu_pulses"), 4.0f / 128.0f);
        fx->setParameter(fx, param("eu_note"), 60.0f / 127.0f);
        fx->setParameter(fx, param("eu_generate"), 1);
        CHECK(nm_wait_note(&nm, 0, 60, 4) && nm_has_note(&nm, 960, 60));

        /* Layered Euclid: adds into free voices (up to 4) without wiping; skips full steps and counts skips. */
        {
            struct timespec dts = { 0, 260000000L }; /* clear 250ms momentary button debounce */
            fx->setParameter(fx, param("eu_layer"), 1.0f);
            nanosleep(&dts, NULL);
            fx->setParameter(fx, param("eu_note"), 64.0f / 127.0f);
            fx->setParameter(fx, param("eu_generate"), 1);
            CHECK(nm_wait_note(&nm, 0, 64, 8) && nm_has_note(&nm, 0, 60));
            nanosleep(&dts, NULL);
            fx->setParameter(fx, param("eu_note"), 67.0f / 127.0f);
            fx->setParameter(fx, param("eu_generate"), 1);
            CHECK(nm_wait_note(&nm, 0, 67, 12));
            nanosleep(&dts, NULL);
            fx->setParameter(fx, param("eu_note"), 72.0f / 127.0f);
            fx->setParameter(fx, param("eu_generate"), 1);
            CHECK(nm_wait_note(&nm, 0, 72, 16));
            /* Now all 4 voices on steps 0, 4, 8, 12 are full -> layering a 5th note skips all 4 and reports skips. */
            nanosleep(&dts, NULL);
            fx->setParameter(fx, param("eu_note"), 76.0f / 127.0f);
            fx->setParameter(fx, param("eu_generate"), 1);
            display(fx, "port_status", text); CHECK(!strcmp(text, "EUCLID: 4 FULL SKIPPED"));
            CHECK(nm_wait_note(&nm, 0, 60, 16) && !nm_has_note(&nm, 0, 76));
            /* Switching back to Overwrite (default) wipes back to 4 notes. */
            nanosleep(&dts, NULL);
            fx->setParameter(fx, param("eu_layer"), 0.0f);
            fx->setParameter(fx, param("eu_note"), 60.0f / 127.0f);
            fx->setParameter(fx, param("eu_generate"), 1);
            CHECK(nm_wait_note(&nm, 0, 60, 4) && !nm_has_note(&nm, 0, 64));
        }

        /* Native rolls: roll length / rate / end velocity bake the same hits the MIDI engine plays
         * (1/32 spacing = 120 ticks, linear velocity ramp, default 80% gate of the spacing). */
        fx->setParameter(fx, param("cell_1"), 1.0f);
        fx->setParameter(fx, param("rate"), 2.0f / 6.0f);
        fx->setParameter(fx, param("roll_end_velocity"), 39.0f / 126.0f);
        fx->setParameter(fx, param("roll_length"), 2.0f / 64.0f);
        CHECK(nm_wait_note(&nm, 360, 60, 7));
        CHECK(nm_has_note(&nm, 120, 60) && nm_has_note(&nm, 240, 60) && nm_has_note(&nm, 0, 60));
        {
            int vel0 = 0, vel_last = 0; int64_t len0 = 0;
            pthread_mutex_lock(&nm.mu);
            for (int i = 0; i < nm.count; ++i) {
                if (nm.notes[i].note == 60 && nm.notes[i].tick == 0) { vel0 = nm.notes[i].vel; len0 = nm.notes[i].len; }
                if (nm.notes[i].note == 60 && nm.notes[i].tick == 360) vel_last = nm.notes[i].vel;
            }
            pthread_mutex_unlock(&nm.mu);
            CHECK(vel0 > 0 && vel_last == 40 && len0 == 96);
        }
        /* Removing the roll restores the plain step. */
        fx->setParameter(fx, param("roll_length"), 0.0f);
        CHECK(nm_wait_note(&nm, 0, 60, 4));
        CHECK(!nm_has_note(&nm, 120, 60) && !nm_has_note(&nm, 360, 60));

        /* Switch back to P2 -> P2's folded drum pad note (D#2 = 51) is still intact! */
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        CHECK(nm_wait_note(&nm, 0, tb_mpc_drum_wrap(67), 1));
        display(fx, "cell_1", text); CHECK(strstr(text, "D#2") != NULL);

        /* Dynamic columns: add tracks (keygroup, plugin, MIDI), select Jura at row 5,
         * then rename, add >8 tracks (page 2), and remove without losing cursor! */
        pthread_mutex_lock(&nm.mu);
        nm.epoch = 10;
        snprintf(nm.project_name, sizeof nm.project_name, "LiveSet");
        nm.track_count = 4;
        nm.tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
        nm.tracks[1] = (MockMpcTrack){ 1, "drum", "Drums", "" };
        nm.tracks[2] = (MockMpcTrack){ 2, "keygroup", "Bass", "" };
        nm.tracks[3] = (MockMpcTrack){ 3, "plugin", "Plugin 002", "Jura" };
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "head_3", "Jura PLG");
        display(fx, "head_1", text); CHECK(!strcmp(text, "Drums DRM"));
        display(fx, "head_2", text); CHECK(!strcmp(text, "Bass KEY"));
        display(fx, "head_4", text); CHECK(text[0] == '\0');

        /* Select Jura (col 3) at row 5 (cell_35 = row 4 * 8 + col 2 + 1) */
        fx->setParameter(fx, param("cell_35"), 1.0f);
        display(fx, "selected", text); CHECK(!strcmp(text, "Jura  ROW 05"));

        /* Rename Jura -> Lead while open: updates within 1 poll, keeps cursor on Lead row 5 */
        pthread_mutex_lock(&nm.mu);
        snprintf(nm.tracks[3].plugin, sizeof nm.tracks[3].plugin, "Lead");
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "head_3", "Lead PLG");
        display(fx, "selected", text); CHECK(!strcmp(text, "Lead  ROW 05"));

        /* Expand project to 10 real tracks (11 with TrackBoy) -> cursor stays on Lead row 5,
         * and nav_right cleanly pages to second page (tracks 9-10 of 10). */
        pthread_mutex_lock(&nm.mu);
        nm.track_count = 11;
        nm.tracks[4] = (MockMpcTrack){ 4, "midi", "Digi", "" };
        nm.tracks[5] = (MockMpcTrack){ 5, "drum", "Perc", "" };
        nm.tracks[6] = (MockMpcTrack){ 6, "keygroup", "Keys", "" };
        nm.tracks[7] = (MockMpcTrack){ 7, "midi", "Peak", "" };
        nm.tracks[8] = (MockMpcTrack){ 8, "cv", "Modular", "" };
        nm.tracks[9] = (MockMpcTrack){ 9, "plugin", "Plugin 003", "Hype" };
        nm.tracks[10] = (MockMpcTrack){ 10, "drum", "Breaks", "" };
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "head_8", "Modular CV");
        display(fx, "selected", text); CHECK(!strcmp(text, "Lead  ROW 05"));
        display(fx, "port_status", text); CHECK(strstr(text, "1-8/10") != NULL);

        /* Navigate onto page 2 using the on-screen TRACKS stepper arrows (group_next / group_prev) */
        display(fx, "group", text); CHECK(!strcmp(text, "1-8"));
        fx->setParameter(fx, param("group_next"), 1.0f);
        fx->setParameter(fx, param("group_next"), 0.0f);
        display(fx, "group", text); CHECK(!strcmp(text, "9-10"));
        display(fx, "head_1", text); CHECK(!strcmp(text, "Hype PLG"));
        display(fx, "head_2", text); CHECK(!strcmp(text, "Breaks DRM"));
        display(fx, "head_3", text); CHECK(text[0] == '\0');
        display(fx, "port_status", text); CHECK(strstr(text, "9-10/10") != NULL);
        /* Stepping back with group_prev returns to page 1, then group_next goes back to page 2 */
        fx->setParameter(fx, param("group_prev"), 1.0f);
        fx->setParameter(fx, param("group_prev"), 0.0f);
        display(fx, "group", text); CHECK(!strcmp(text, "1-8"));
        display(fx, "head_1", text); CHECK(!strcmp(text, "Drums DRM"));
        { struct timespec d = {0, 260000000}; nanosleep(&d, NULL); }
        fx->setParameter(fx, param("group_next"), 1.0f);
        fx->setParameter(fx, param("group_next"), 0.0f);
        display(fx, "group", text); CHECK(!strcmp(text, "9-10"));

        /* Persist per-project view state: destroy & recreate on same project restores page 2! */
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "head_1", "Hype PLG");
        display(fx, "port_status", text); CHECK(strstr(text, "9-10/10") != NULL);

        /* Switch to an unknown project (new epoch/name) -> sensible defaults (page 1, col 0) */
        pthread_mutex_lock(&nm.mu);
        nm.epoch = 11;
        snprintf(nm.project_name, sizeof nm.project_name, "FreshSet");
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "head_1", "Drums DRM");
        display(fx, "port_status", text); CHECK(strstr(text, "1-8/10") != NULL);

        /* Remove selected track (select Lead at col 3 row 5, then delete col 3) -> clamps cleanly, keeps row 5 */
        fx->setParameter(fx, param("cell_35"), 1.0f);
        display(fx, "selected", text); CHECK(!strcmp(text, "Lead  ROW 05"));
        pthread_mutex_lock(&nm.mu);
        nm.track_count = 3; /* keep TrackBoy(0), Drums(1), Bass(2) -> removes Lead(3) and beyond */
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "head_3", "");
        display(fx, "selected", text); CHECK(!strcmp(text, "Bass  ROW 05"));

        /* Polyphonic 4-voice packing + overflow UI flag: 5 simultaneous notes on step 0 of Drums */
        pthread_mutex_lock(&nm.mu);
        nm.notes[0] = (MockMpcNote){ 0, 240, 36, 120, 100 };
        nm.notes[1] = (MockMpcNote){ 0, 240, 38, 115, 100 };
        nm.notes[2] = (MockMpcNote){ 0, 240, 42, 110, 100 };
        nm.notes[3] = (MockMpcNote){ 0, 240, 46, 105, 100 };
        nm.notes[4] = (MockMpcNote){ 0, 240, 49, 100, 100 };
        nm.count = 5;
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "head_1", "Drums DRM !");
        display(fx, "cell_1", text); CHECK(strstr(text, "+1!") != NULL);
        fx->setParameter(fx, param("head_1"), 1.0f);
        display(fx, "port_status", text); CHECK(strstr(text, "OVF +1!") != NULL);

        /* Stopping the bridge drops back to MIDI mode and raises the top banner. */
        atomic_store(&nm.stop, 1);
        shutdown(nm.lfd, SHUT_RDWR);
        close(nm.lfd);
        pthread_join(th, NULL);
        unlink(nm.path);
        int banner_on = 0;
        for (int tries = 0; tries < 60; ++tries) {
            process(fx);
            if (fx->getParameter(fx, param("bridge_missing")) > 0.5f) {
                banner_on = 1;
                break;
            }
            struct timespec ts = { 0, 50000000L };
            nanosleep(&ts, NULL);
        }
        CHECK(banner_on);
        wait_display(fx, "port_status", "bridge not found - MIDI mode");

        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }
    /* Native Shift-wheel range: one clip write per bottom-row edit, and one undo
     * restores the cycle period on every selected step. */
    {
        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.rev = 1;
        nm.len_ticks = 3840;
        nm.notes[0] = (MockMpcNote){ 0, 240, 60, 80, 100 };
        nm.notes[1] = (MockMpcNote){ 240, 240, 62, 90, 100 };
        nm.notes[2] = (MockMpcNote){ 480, 240, 64, 100, 100 };
        nm.notes[3] = (MockMpcNote){ 720, 240, 67, 110, 100 };
        nm.count = 4;
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_span_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un span_sa; memset(&span_sa, 0, sizeof span_sa);
        span_sa.sun_family = AF_UNIX;
        snprintf(span_sa.sun_path, sizeof span_sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&span_sa, sizeof span_sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval span_tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &span_tv, sizeof span_tv);
        pthread_t span_th; CHECK(pthread_create(&span_th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);
        fx = VSTPluginMain(master); CHECK(fx);
        time_info.flags &= ~(1 << 1);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");
        display(fx, "cell_1", text); CHECK(strstr(text, "C3"));
        display(fx, "cell_25", text); CHECK(strstr(text, "G3"));
        fx->setParameter(fx, param("cell_1"), 1);
        wheel(fx, 1, 1); wheel(fx, 1, 1); wheel(fx, 1, 1);
        for (int i = 0; i < 40; ++i) process(fx);
        display(fx, "selected", text); CHECK(!strcmp(text, "Drums  ROWS 01-04"));
        uint32_t rev = nm_rev(&nm);
        fx->setParameter(fx, param("velocity"), 1);
        CHECK(nm_wait_rev(&nm, rev + 1));
        CHECK(nm_rev(&nm) == rev + 1);
        pthread_mutex_lock(&nm.mu);
        for (int i = 0; i < nm.count; ++i) CHECK(nm.notes[i].vel == 127);
        pthread_mutex_unlock(&nm.mu);
        display(fx, "cell_1", text); CHECK(strstr(text, "127"));
        display(fx, "cell_25", text); CHECK(strstr(text, "127"));
        rev = nm_rev(&nm);
        fx->setParameter(fx, param("gate"), 1);
        CHECK(nm_wait_rev(&nm, rev + 1));
        pthread_mutex_lock(&nm.mu);
        CHECK(nm.count == 4);
        for (int i = 0; i < nm.count; ++i) CHECK(nm.notes[i].len == 7680);
        pthread_mutex_unlock(&nm.mu);
        rev = nm_rev(&nm);
        fx->setParameter(fx, param("timing"), 0.75f);
        CHECK(nm_wait_rev(&nm, rev + 1));
        CHECK(nm_has_note(&nm, 60, 60) && nm_has_note(&nm, 300, 62) &&
              nm_has_note(&nm, 540, 64) && nm_has_note(&nm, 780, 67));
        rev = nm_rev(&nm);
        fx->setParameter(fx, param("pitch"), 72.0f / 127.0f);
        CHECK(nm_wait_rev(&nm, rev + 1));
        display(fx, "pitch", text); CHECK(!strcmp(text, "C4"));
        CHECK(nm_has_note(&nm, 60, 65) && nm_has_note(&nm, 300, 67) &&
              nm_has_note(&nm, 540, 69) && nm_has_note(&nm, 780, 72));
        pthread_mutex_lock(&nm.mu); CHECK(nm.count == 4); pthread_mutex_unlock(&nm.mu);
        display(fx, "cell_1", text); CHECK(strstr(text, "F3"));
        display(fx, "cell_25", text); CHECK(strstr(text, "C4"));
        rev = nm_rev(&nm);
        fx->setParameter(fx, param("roll_length"), 2.0f / 64.0f);
        CHECK(nm_wait_rev(&nm, rev + 1));
        CHECK(nm_rev(&nm) == rev + 1);
        display(fx, "roll_length", text); CHECK(!strcmp(text, "2 steps"));
        rev = nm_rev(&nm);
        fx->setParameter(fx, param("period"), 0.25f);
        fx->setParameter(fx, param("offset"), 0.125f);
        fx->setParameter(fx, param("cycle_btn_1"), 1);
        fx->setParameter(fx, param("cycle_1"), 0);
        display(fx, "period", text); CHECK(!strcmp(text, "MIDI ONLY"));
        display(fx, "offset", text); CHECK(!strcmp(text, "MIDI ONLY"));
        CHECK(fx->getParameter(fx, param("period")) == 0.0f);
        CHECK(fx->getParameter(fx, param("offset")) == 0.0f);
        display(fx, "selected", text); CHECK(!strcmp(text, "Drums  ROWS 01-04"));
        {
            struct timespec pause = { 0, 150000000L };
            nanosleep(&pause, NULL);
        }
        CHECK(nm_rev(&nm) == rev);
        fx->setParameter(fx, param("undo"), 1);
        display(fx, "port_status", text); CHECK(!strcmp(text, "USE MPC UNDO IN NATIVE MODE"));
        {
            static const char *cells[] = {"cell_1", "cell_9", "cell_17", "cell_25"};
            for (int i = 0; i < 4; ++i) {
                fx->setParameter(fx, param(cells[i]), 1);
                display(fx, "roll_length", text); CHECK(!strcmp(text, "2 steps"));
            }
        }
        fx->setParameter(fx, param("cell_1"), 1);
        wheel(fx, 1, 1); wheel(fx, 1, 1); wheel(fx, 1, 1);
        for (int i = 0; i < 40; ++i) process(fx);
        display(fx, "selected", text); CHECK(!strcmp(text, "Drums  ROWS 01-04"));
        wheel(fx, 1, 0);
        for (int i = 0; i < 40; ++i) process(fx);
        display(fx, "selected", text); CHECK(!strcmp(text, "Drums  ROW 05"));
        CHECK(fx->getParameter(fx, param("cell_33")) == 1);
        CHECK(fx->getParameter(fx, param("cell_1")) == 0);
        CHECK(fx->getParameter(fx, param("cell_25")) == 0);
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm.stop, 1);
        shutdown(nm.lfd, SHUT_RDWR);
        close(nm.lfd);
        pthread_join(span_th, NULL);
        unlink(nm.path);
        unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }

    /* A sparse native edit or cut is one bridge replacement, with chord
     * voices and the unselected step between them kept intact. */
    {
        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.rev = 1; nm.len_ticks = 3840;
        nm.notes[0] = (MockMpcNote){ 0, 240, 60, 80, 100 };
        nm.notes[1] = (MockMpcNote){ 0, 240, 64, 85, 100 };
        nm.notes[2] = (MockMpcNote){ 240, 240, 62, 90, 100 };
        nm.notes[3] = (MockMpcNote){ 480, 240, 67, 100, 100 };
        nm.notes[4] = (MockMpcNote){ 1200, 240, 69, 110, 100 };
        nm.count = 5;
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_sparse_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);
        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");
        fx->setParameter(fx, param("cell_1"), 1);
        fx->setParameter(fx, param("select_mode"), 1);
        fx->setParameter(fx, param("cell_17"), 1);
        uint32_t rev = nm_rev(&nm);
        fx->setParameter(fx, param("velocity"), 1);
        CHECK(nm_wait_rev(&nm, rev + 1) && nm_rev(&nm) == rev + 1);
        pthread_mutex_lock(&nm.mu);
        for (int i = 0; i < nm.count; ++i) {
            if (nm.notes[i].tick == 0 || nm.notes[i].tick == 480) CHECK(nm.notes[i].vel == 127);
            if (nm.notes[i].tick == 240) CHECK(nm.notes[i].vel == 90);
        }
        pthread_mutex_unlock(&nm.mu);
        rev = nm_rev(&nm);
        keyboard(fx, TB_REMOTE_CUT);
        CHECK(nm_wait_rev(&nm, rev + 1) && nm_rev(&nm) == rev + 1);
        CHECK(!nm_has_note(&nm, 0, 60) && !nm_has_note(&nm, 0, 64));
        CHECK(!nm_has_note(&nm, 480, 67) && nm_has_note(&nm, 240, 62));
        fx->setParameter(fx, param("select_mode"), 1);
        fx->setParameter(fx, param("select_mode"), 0);
        CHECK(fx->getParameter(fx, param("select_mode")) == 0);
        fx->setParameter(fx, param("cell_33"), 1);
        rev = nm_rev(&nm);
        keyboard(fx, TB_REMOTE_PASTE);
        CHECK(nm_wait_rev(&nm, rev + 1) && nm_rev(&nm) == rev + 1);
        CHECK(nm_has_note(&nm, 960, 60) && nm_has_note(&nm, 960, 64));
        CHECK(nm_has_note(&nm, 1200, 69) && nm_has_note(&nm, 1440, 67));
        fx->setParameter(fx, param("select_mode"), 1);
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        CHECK(fx->getParameter(fx, param("select_mode")) == 0);
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
        pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }

    /* A gap containing unrepresented chord voices must not be rewritten. */
    {
        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.rev = 1; nm.len_ticks = 3840;
        nm.notes[0] = (MockMpcNote){ 0, 240, 60, 80, 100 };
        for (int i = 0; i < 5; ++i) nm.notes[i + 1] = (MockMpcNote){ 240, 240, 61 + i, 90, 100 };
        nm.notes[6] = (MockMpcNote){ 480, 240, 70, 100, 100 };
        nm.count = 7;
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_overflow_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);
        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Drums [DRM] [P1] OVF +1!");
        fx->setParameter(fx, param("cell_1"), 1);
        fx->setParameter(fx, param("select_mode"), 1);
        fx->setParameter(fx, param("cell_17"), 1);
        uint32_t rev = nm_rev(&nm);
        fx->setParameter(fx, param("velocity"), 1);
        display(fx, "port_status", text); CHECK(!strcmp(text, "NATIVE EDIT UNSAFE - CHECK CLIP"));
        fx->setParameter(fx, param("clear"), 1);
        CHECK(nm_rev(&nm) == rev && nm_has_note(&nm, 240, 65));
        fx->setParameter(fx, param("select_mode"), 1);
        fx->setParameter(fx, param("select_mode"), 0);
        CHECK(fx->getParameter(fx, param("select_mode")) == 0);
        fx->setParameter(fx, param("cell_9"), 1);
        struct timespec pause = { 0, 300000000L }; nanosleep(&pause, NULL);
        fx->setParameter(fx, param("clear"), 1);
        CHECK(nm_wait_rev(&nm, rev + 1));
        CHECK(!nm_has_note(&nm, 240, 65) && nm_has_note(&nm, 0, 60) && nm_has_note(&nm, 480, 70));
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
        pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }

    /* P1 (a): Pattern switch always sends SET_LEN per valid lane with the slot's length. */
    {
        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.rev = 1; nm.len_ticks = 3840;
        nm.track_count = 3;
        nm.tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
        nm.tracks[1] = (MockMpcTrack){ 1, "drum", "Drums", "" };
        nm.tracks[2] = (MockMpcTrack){ 2, "keygroup", "Bass", "" };
        nm.col_len_ticks[1] = 3840; /* 16 steps */
        nm.col_len_ticks[2] = 7680; /* 32 steps */
        nm.notes[0] = (MockMpcNote){ 0, 240, 36, 110, 100 };
        nm.count = 1;
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_p1a_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);

        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");
        /* Switch P1 -> P2 (same lengths): no redundant SET_LEN sent (P2a). */
        uint32_t rev_sw = nm_rev(&nm);
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        CHECK(nm_wait_rev(&nm, rev_sw + 2));
        pthread_mutex_lock(&nm.mu);
        CHECK(nm.set_len_calls[1] == 0 && nm.set_len_calls[2] == 0);
        pthread_mutex_unlock(&nm.mu);

        /* Change P2 col 1 length to 8 steps (1920 ticks), switch back to P1 -> restores col 1=3840, col 2 untouched. */
        fx->setParameter(fx, param("length"), 7.0f / 127.0f);
        CHECK(nm_wait_set_len(&nm, 1, 1, 1920));
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_set_len(&nm, 1, 2, 3840));
        CHECK(nm_wait_note(&nm, 0, 36, 1));
        pthread_mutex_lock(&nm.mu);
        CHECK(nm.set_len_calls[2] == 0);
        pthread_mutex_unlock(&nm.mu);

        /* Copy P1 (col1=16) -> switch to P2 (col1=8) -> Paste onto P2 restores col1=16 via SET_LEN. */
        fx->setParameter(fx, param("copy_pattern"), 1);
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        CHECK(nm_wait_set_len(&nm, 1, 3, 1920));
        fx->setParameter(fx, param("paste_pattern"), 1);
        CHECK(nm_wait_set_len(&nm, 1, 4, 3840));

        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
        pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }

    /* P1 (b): Same-epoch bridge disconnect/reconnect must not wipe the native pattern bank. */
    {
        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.epoch = 7; nm.rev = 1; nm.len_ticks = 3840;
        snprintf(nm.project_name, sizeof nm.project_name, "MySet");
        nm.notes[0] = (MockMpcNote){ 0, 240, 36, 110, 100 };   /* step 0: C1 */
        nm.notes[1] = (MockMpcNote){ 960, 240, 38, 100, 100 }; /* step 4: D1 */
        nm.count = 2;
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_p1b_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);

        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");

        /* Populate P2 and P3 (drum track folds incoming notes to Bank A pads 36..51). */
        int p2_note = tb_mpc_drum_wrap(67);
        int p3_note = tb_mpc_drum_wrap(64);
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        CHECK(nm_wait_note(&nm, 0, -1, 0));
        input(fx, 0x90, 67, 100);
        CHECK(nm_wait_note(&nm, 0, p2_note, 1));

        fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
        CHECK(nm_wait_note(&nm, 0, -1, 0));
        input(fx, 0x90, 64, 100);
        CHECK(nm_wait_note(&nm, 0, p3_note, 1));
        wait_display(fx, "port_status", "Drums [DRM] [P3]");

        /* A single dropped poll must be debounced without flickering offline. */
        pthread_mutex_lock(&nm.mu); nm.drop_hellos = 1; pthread_mutex_unlock(&nm.mu);
        for (int tries = 0; tries < 20; ++tries) {
            process(fx);
            display(fx, "port_status", text);
            CHECK(!strcmp(text, "Drums [DRM] [P3]"));
            struct timespec ts = { 0, 20000000L };
            nanosleep(&ts, NULL);
        }

        /* Simulate a full bridge hiccup (offline -> disconnect -> reconnect at same epoch). */
        pthread_mutex_lock(&nm.mu); nm.offline = 1; pthread_mutex_unlock(&nm.mu);
        for (int tries = 0; tries < 80; ++tries) {
            process(fx);
            display(fx, "port_status", text);
            if (!strcmp(text, "bridge not found - MIDI mode")) break;
            struct timespec ts = { 0, 25000000L };
            nanosleep(&ts, NULL);
        }
        display(fx, "port_status", text); CHECK(!strcmp(text, "bridge not found - MIDI mode"));

        pthread_mutex_lock(&nm.mu); nm.offline = 0; pthread_mutex_unlock(&nm.mu);
        for (int tries = 0; tries < 100; ++tries) {
            process(fx);
            display(fx, "port_status", text);
            if (!strcmp(text, "Drums [DRM] [P3]")) break;
            struct timespec ts = { 0, 25000000L };
            nanosleep(&ts, NULL);
        }
        display(fx, "port_status", text); CHECK(!strcmp(text, "Drums [DRM] [P3]"));

        /* Saving under a new title keeps the bank while the project epoch stays live. */
        pthread_mutex_lock(&nm.mu);
        snprintf(nm.project_name, sizeof nm.project_name, "MySet Copy");
        nm.track_count = 2;
        nm.tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
        nm.tracks[1] = (MockMpcTrack){ 1, "drum", "SavedDrums", "" };
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "port_status", "SavedDrums [DRM] [P3]");

        /* Switch P3 -> P1: P1's notes must be re-pushed, NOT cleared! */
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_note(&nm, 0, 36, 2) && nm_has_note(&nm, 960, 38));
        display(fx, "cell_1", text); CHECK(strstr(text, "C1") != NULL);

        /* P2 must also survive the hiccup. */
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        CHECK(nm_wait_note(&nm, 0, p2_note, 1));

        /* A real project change (epoch bump) MUST still reset the bank. */
        pthread_mutex_lock(&nm.mu);
        nm.epoch = 8;
        snprintf(nm.project_name, sizeof nm.project_name, "OtherSet");
        nm.notes[0] = (MockMpcNote){ 0, 240, 48, 100, 100 };
        nm.count = 1;
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        for (int tries = 0; tries < 80; ++tries) {
            process(fx);
            display(fx, "cell_1", text);
            if (strstr(text, "C2")) break;
            struct timespec ts = { 0, 25000000L };
            nanosleep(&ts, NULL);
        }
        display(fx, "cell_1", text); CHECK(strstr(text, "C2") != NULL);
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_note(&nm, 0, -1, 0));

        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
        pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }

    /* P1 (c): External clip revert (e.g. MPC Undo) right after a switch must not overwrite the new slot,
     * and TrackBoy's own UNDO/REDO in native mode is a no-op with an explicit notice. */
    {
        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.epoch = 3; nm.rev = 1; nm.len_ticks = 3840;
        nm.notes[0] = (MockMpcNote){ 0, 240, 36, 110, 100 }; /* P1: C1 */
        nm.count = 1;
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_p1c_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);

        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");

        /* Populate P3 with folded drum note (67 -> 51 = D#2) */
        int p3_drum = tb_mpc_drum_wrap(67);
        fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
        CHECK(nm_wait_note(&nm, 0, -1, 0));
        input(fx, 0x90, 67, 100);
        CHECK(nm_wait_note(&nm, 0, p3_drum, 1));
        for (int tries = 0; tries < 25; ++tries) {
            process(fx);
            struct timespec ts = { 0, 20000000L };
            nanosleep(&ts, NULL);
        }

        /* Switch P3 -> P1 and let the post-switch readback settle. */
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_note(&nm, 0, 36, 1));
        for (int tries = 0; tries < 25; ++tries) {
            process(fx);
            struct timespec ts = { 0, 20000000L };
            nanosleep(&ts, NULL);
        }
        display(fx, "cell_1", text); CHECK(strstr(text, "C1") != NULL);

        /* Simulate MPC Undo reverting Row 0 back to P3's folded drum note with no TrackBoy write. */
        pthread_mutex_lock(&nm.mu);
        nm.notes[0] = (MockMpcNote){ 0, 240, p3_drum, 100, 100 };
        nm.count = 1;
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);

        for (int tries = 0; tries < 60; ++tries) {
            process(fx);
            display(fx, "cell_1", text);
            if (strstr(text, "D#2")) break;
            struct timespec ts = { 0, 20000000L };
            nanosleep(&ts, NULL);
        }
        display(fx, "cell_1", text); CHECK(strstr(text, "D#2") != NULL);
        display(fx, "port_status", text); CHECK(!strcmp(text, "MPC UNDO/EXT - SLOT KEPT"));

        /* Switch away (P1 -> P3) and back (P3 -> P1): P1's C1 must still be intact! */
        fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
        CHECK(nm_wait_note(&nm, 0, p3_drum, 1));
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_note(&nm, 0, 36, 1));
        display(fx, "cell_1", text); CHECK(strstr(text, "C1") != NULL);

        /* TrackBoy's own UNDO/REDO in native mode is a no-op with an explicit notice. */
        uint32_t rev_before = nm_rev(&nm);
        fx->setParameter(fx, param("undo"), 1);
        display(fx, "port_status", text); CHECK(!strcmp(text, "USE MPC UNDO IN NATIVE MODE"));
        CHECK(nm_rev(&nm) == rev_before && nm_has_note(&nm, 0, 36));

        /* Normal TrackBoy edit on P1 clears the guard and captures into P1 as usual. */
        input(fx, 0x90, 38, 100);
        CHECK(nm_wait_note(&nm, 0, 38, 1));
        fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
        CHECK(nm_wait_note(&nm, 0, p3_drum, 1));
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_note(&nm, 0, 38, 1));

        /* An unchanged Row 0 readback after a rejected switch cannot replace P3. */
        pthread_mutex_lock(&nm.mu);
        nm.reject_next_replace = 1;
        pthread_mutex_unlock(&nm.mu);
        fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
        wait_display(fx, "port_status", "MPC UNDO/EXT - SLOT KEPT");
        CHECK(nm_has_note(&nm, 0, 38));
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_note(&nm, 0, 38, 1));
        fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
        CHECK(nm_wait_note(&nm, 0, p3_drum, 1));

        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
        pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }

    /* P1 (d): A novel external Row 0 write (e.g. mpc-clip-ctl write-notes or MPC Grid Edit)
     * after copying/switching patterns must be captured into the active slot instead of being
     * discarded as an undo revert, while a subsequent MPC Undo of a switch still keeps the slot. */
    {
        const MockMpcNote bass_notes[] = {
            { 0, 480, 48, 100, 100 },
            { 960, 480, 51, 96, 100 },
        };
        const MockMpcNote og_drums[] = {
            { 0, 240, 36, 122, 100 },
            { 0, 240, 44, 88, 100 },
            { 960, 240, 40, 118, 100 },
            { 2400, 240, 36, 115, 100 },
            { 15120, 240, 45, 92, 100 },
        };
        const MockMpcNote amen_drums[] = {
            { 0, 240, 36, 122, 100 },
            { 0, 240, 45, 93, 100 },
            { 480, 240, 36, 110, 100 },
            { 960, 240, 40, 120, 100 },
        };

        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.epoch = 4; nm.rev = 1; nm.len_ticks = 15360; nm.multi_col = 1; nm.report_loop_len = 1;
        nm.track_count = 3;
        nm.tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
        nm.tracks[1] = (MockMpcTrack){ 1, "keygroup", "Bass", "" };
        nm.tracks[2] = (MockMpcTrack){ 2, "drum", "Drums", "" };
        nm.col_len_ticks[1] = 3840;
        nm.col_len_ticks[2] = 15360; /* 64 steps / 4 bars */
        memcpy(nm.col_notes[1], bass_notes, sizeof bass_notes);
        nm.col_count[1] = (int)(sizeof bass_notes / sizeof bass_notes[0]);
        memcpy(nm.col_notes[2], og_drums, sizeof og_drums);
        nm.col_count[2] = (int)(sizeof og_drums / sizeof og_drums[0]);
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_p1d_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);

        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Bass [KEY] [P1]");
        fx->setParameter(fx, param("head_2"), 1);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");

        /* Copy P1 (OG), switch to P2, paste onto P2, switch back to P1, and let readback settle. */
        fx->setParameter(fx, param("copy_pattern"), 1);
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 2));
            r0 = nm_rev(&nm);
            fx->setParameter(fx, param("paste_pattern"), 1);
            CHECK(nm_wait_rev_ge(&nm, r0 + 2));
            r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 0.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 2));
        }
        for (int tries = 0; tries < 25; ++tries) {
            process(fx);
            struct timespec ts = { 0, 20000000L };
            nanosleep(&ts, NULL);
        }
        display(fx, "cell_2", text); CHECK(strstr(text, "C1") && strstr(text, "G#1"));

        /* External write-notes drops Amen onto col 2 Row 0 with no TrackBoy edit. */
        pthread_mutex_lock(&nm.mu);
        memcpy(nm.col_notes[2], amen_drums, sizeof amen_drums);
        nm.col_count[2] = (int)(sizeof amen_drums / sizeof amen_drums[0]);
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);

        for (int tries = 0; tries < 60; ++tries) {
            process(fx);
            display(fx, "cell_2", text);
            if (strstr(text, "A1")) break; /* step 0 chord is now C1 A1 (36 + 45) */
            struct timespec ts = { 0, 20000000L };
            nanosleep(&ts, NULL);
        }
        display(fx, "cell_2", text); CHECK(strstr(text, "C1") && strstr(text, "A1"));
        /* Must NOT falsely trigger the switch-revert notice. */
        display(fx, "port_status", text); CHECK(strcmp(text, "MPC UNDO/EXT - SLOT KEPT") != 0);

        /* Switch P1 -> P2: P2 keeps OG; switch P2 -> P1: P1 keeps Amen (not OG!). */
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        nm_expect_lane(&nm, 2, og_drums, (int)(sizeof og_drums / sizeof og_drums[0]));
        nm_expect_lane(&nm, 1, bass_notes, (int)(sizeof bass_notes / sizeof bass_notes[0]));
        fx->setParameter(fx, param("pattern"), 0.0f);
        nm_expect_lane(&nm, 2, amen_drums, (int)(sizeof amen_drums / sizeof amen_drums[0]));
        nm_expect_lane(&nm, 1, bass_notes, (int)(sizeof bass_notes / sizeof bass_notes[0]));
        for (int tries = 0; tries < 25; ++tries) {
            process(fx);
            struct timespec ts = { 0, 20000000L };
            nanosleep(&ts, NULL);
        }

        /* Simulate MPC Undo of the P2 -> P1 push (Row 0 reverts from Amen back to OG).
         * TrackBoy must still guard P1 against the revert so P1 and P2 do not collapse. */
        pthread_mutex_lock(&nm.mu);
        memcpy(nm.col_notes[2], og_drums, sizeof og_drums);
        nm.col_count[2] = (int)(sizeof og_drums / sizeof og_drums[0]);
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "port_status", "MPC UNDO/EXT - SLOT KEPT");

        /* Switching away and back restores both distinct slots cleanly. */
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        nm_expect_lane(&nm, 2, og_drums, (int)(sizeof og_drums / sizeof og_drums[0]));
        fx->setParameter(fx, param("pattern"), 0.0f);
        nm_expect_lane(&nm, 2, amen_drums, (int)(sizeof amen_drums / sizeof amen_drums[0]));

        /* Visiting an empty P3 and then switching P2 -> P1 -> external CLEAR must still
         * capture the empty clip into P1 (not treat P3's emptiness as an undo revert). */
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 2));
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            nm_expect_lane(&nm, 2, og_drums, (int)(sizeof og_drums / sizeof og_drums[0]));
            fx->setParameter(fx, param("pattern"), 0.0f);
            nm_expect_lane(&nm, 2, amen_drums, (int)(sizeof amen_drums / sizeof amen_drums[0]));
            for (int tries = 0; tries < 25; ++tries) {
                process(fx);
                struct timespec ts = { 0, 20000000L };
                nanosleep(&ts, NULL);
            }
            pthread_mutex_lock(&nm.mu);
            nm.col_count[2] = 0;
            nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            for (int tries = 0; tries < 60; ++tries) {
                process(fx);
                display(fx, "cell_2", text);
                if (strstr(text, "---")) break;
                struct timespec ts = { 0, 20000000L };
                nanosleep(&ts, NULL);
            }
            display(fx, "cell_2", text); CHECK(strstr(text, "---") != NULL);
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            nm_expect_lane(&nm, 2, og_drums, (int)(sizeof og_drums / sizeof og_drums[0]));
            fx->setParameter(fx, param("pattern"), 0.0f);
            nm_expect_lane(&nm, 2, NULL, 0);
        }

        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
        pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }

    /* P1 (e): External writes into fresh multi-track slots (P3/P4/P5) that reuse drums/bass
     * from an earlier pattern (P2) alongside new melody/pads must keep ALL four tracks across
     * P2 -> P4 switches, while real LIFO/coalesced MPC Undo after a switch stays protected. */
    {
        const MockMpcNote p1_t3[] = { { 0, 240, 36, 120, 100 }, { 960, 240, 40, 110, 100 } };
        const MockMpcNote p1_t4[] = { { 0, 480, 64, 100, 100 } };
        const MockMpcNote p1_t6[] = { { 0, 960, 52, 85, 100 } };

        const MockMpcNote p2_t3[] = { { 0, 240, 36, 122, 100 }, { 480, 240, 36, 110, 100 }, { 960, 240, 40, 120, 100 } };
        const MockMpcNote p2_t4[] = { { 0, 240, 69, 105, 100 }, { 480, 240, 67, 100, 100 } };
        const MockMpcNote p2_t5[] = { { 0, 480, 40, 115, 100 }, { 1920, 480, 45, 110, 100 } };
        const MockMpcNote p2_t6[] = { { 0, 960, 57, 90, 100 }, { 1920, 960, 55, 88, 100 } };

        const MockMpcNote p3_t3[] = { { 0, 240, 36, 118, 100 }, { 1440, 240, 44, 90, 100 } };
        const MockMpcNote p3_t4[] = { { 0, 240, 71, 100, 100 }, { 720, 240, 69, 98, 100 } };
        const MockMpcNote p3_t5[] = { { 0, 480, 43, 108, 100 } };
        const MockMpcNote p3_t6[] = { { 0, 960, 59, 86, 100 } };

        /* P4 reuses P2's exact drums (col 2) and bass (col 4), with new melody (col 3) & pads (col 5). */
        const MockMpcNote p4_t4[] = { { 0, 240, 76, 110, 100 }, { 240, 240, 74, 104, 100 }, { 480, 240, 72, 102, 100 } };
        const MockMpcNote p4_t6[] = { { 0, 960, 60, 92, 100 }, { 1920, 960, 64, 90, 100 } };

        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.epoch = 5; nm.rev = 1; nm.len_ticks = 15360; nm.multi_col = 1; nm.report_loop_len = 1;
        nm.track_count = 6;
        nm.tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
        nm.tracks[1] = (MockMpcTrack){ 1, "plugin", "Tributary", "Tributary" };
        nm.tracks[2] = (MockMpcTrack){ 2, "midi",   "MIDI 001", "" };
        nm.tracks[3] = (MockMpcTrack){ 3, "plugin", "Phase Mel", "Phase" };
        nm.tracks[4] = (MockMpcTrack){ 4, "plugin", "Twenty Bass", "Twenty" };
        nm.tracks[5] = (MockMpcTrack){ 5, "plugin", "Phase Pads", "Phase" };
        for (int c = 1; c < 6; ++c) nm.col_len_ticks[c] = 15360;
        memcpy(nm.col_notes[2], p1_t3, sizeof p1_t3); nm.col_count[2] = 2;
        memcpy(nm.col_notes[3], p1_t4, sizeof p1_t4); nm.col_count[3] = 1;
        memcpy(nm.col_notes[5], p1_t6, sizeof p1_t6); nm.col_count[5] = 1;
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_p1e_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);

        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Tributary [PLG] [P1]");

        /* Helper lambda-style macro: pump process() so poller + sync_mpc_ext settle. */
        #define P1E_SETTLE(n) do { \
            for (int _t = 0; _t < (n); ++_t) { \
                process(fx); \
                struct timespec _ts = { 0, 20000000L }; \
                nanosleep(&_ts, NULL); \
            } \
        } while (0)

        /* Switch P1 -> P2 (fresh empty slot), settle, write P2 externally (4 tracks). */
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
            P1E_SETTLE(20);
            pthread_mutex_lock(&nm.mu);
            memcpy(nm.col_notes[2], p2_t3, sizeof p2_t3); nm.col_count[2] = 3;
            memcpy(nm.col_notes[3], p2_t4, sizeof p2_t4); nm.col_count[3] = 2;
            memcpy(nm.col_notes[4], p2_t5, sizeof p2_t5); nm.col_count[4] = 2;
            memcpy(nm.col_notes[5], p2_t6, sizeof p2_t6); nm.col_count[5] = 2;
            nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            P1E_SETTLE(25);
        }

        /* Switch P2 -> P3 (fresh empty slot), settle, write P3 externally (4 tracks). */
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
            P1E_SETTLE(20);
            pthread_mutex_lock(&nm.mu);
            memcpy(nm.col_notes[2], p3_t3, sizeof p3_t3); nm.col_count[2] = 2;
            memcpy(nm.col_notes[3], p3_t4, sizeof p3_t4); nm.col_count[3] = 2;
            memcpy(nm.col_notes[4], p3_t5, sizeof p3_t5); nm.col_count[4] = 1;
            memcpy(nm.col_notes[5], p3_t6, sizeof p3_t6); nm.col_count[5] = 1;
            nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            P1E_SETTLE(25);
        }

        /* Case A: Switch P3 -> P4 (fresh empty slot), settle, write P4 one track at a time.
         * Drums (col 2) and Bass (col 4) match P2's exact notes; Melody (col 3) & Pads (col 5) are new. */
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 3.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
            P1E_SETTLE(20);
            pthread_mutex_lock(&nm.mu);
            memcpy(nm.col_notes[2], p2_t3, sizeof p2_t3); nm.col_count[2] = 3; nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            P1E_SETTLE(20);
            pthread_mutex_lock(&nm.mu);
            memcpy(nm.col_notes[3], p4_t4, sizeof p4_t4); nm.col_count[3] = 3; nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            P1E_SETTLE(20);
            pthread_mutex_lock(&nm.mu);
            memcpy(nm.col_notes[4], p2_t5, sizeof p2_t5); nm.col_count[4] = 2; nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            P1E_SETTLE(20);
            pthread_mutex_lock(&nm.mu);
            memcpy(nm.col_notes[5], p4_t6, sizeof p4_t6); nm.col_count[5] = 2; nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            P1E_SETTLE(20);
        }

        /* Switch P4 -> P2 -> P4: ALL four tracks of P4 must survive! */
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
        }
        nm_expect_lane(&nm, 2, p2_t3, 3);
        nm_expect_lane(&nm, 3, p2_t4, 2);
        nm_expect_lane(&nm, 4, p2_t5, 2);
        nm_expect_lane(&nm, 5, p2_t6, 2);
        P1E_SETTLE(20);

        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 3.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
        }
        nm_expect_lane(&nm, 2, p2_t3, 3);
        nm_expect_lane(&nm, 3, p4_t4, 3);
        nm_expect_lane(&nm, 4, p2_t5, 2);
        nm_expect_lane(&nm, 5, p4_t6, 2);
        P1E_SETTLE(20);

        /* Case B: Direct switch P2 -> P5 (fresh empty slot where native_switch_prev == P2!),
         * write P5 one track at a time reusing P2's exact drums (col 2) & bass (col 4). */
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
        }
        nm_expect_lane(&nm, 2, p2_t3, 3);
        P1E_SETTLE(20);
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 4.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
            P1E_SETTLE(20);
            pthread_mutex_lock(&nm.mu);
            memcpy(nm.col_notes[2], p2_t3, sizeof p2_t3); nm.col_count[2] = 3; nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            P1E_SETTLE(20);
            pthread_mutex_lock(&nm.mu);
            memcpy(nm.col_notes[3], p4_t4, sizeof p4_t4); nm.col_count[3] = 3; nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            P1E_SETTLE(20);
            pthread_mutex_lock(&nm.mu);
            memcpy(nm.col_notes[4], p2_t5, sizeof p2_t5); nm.col_count[4] = 2; nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            P1E_SETTLE(20);
            pthread_mutex_lock(&nm.mu);
            memcpy(nm.col_notes[5], p4_t6, sizeof p4_t6); nm.col_count[5] = 2; nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            P1E_SETTLE(20);
        }
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
        }
        nm_expect_lane(&nm, 3, p2_t4, 2);
        nm_expect_lane(&nm, 5, p2_t6, 2);
        P1E_SETTLE(20);
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 4.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
        }
        nm_expect_lane(&nm, 2, p2_t3, 3);
        nm_expect_lane(&nm, 3, p4_t4, 3);
        nm_expect_lane(&nm, 4, p2_t5, 2);
        nm_expect_lane(&nm, 5, p4_t6, 2);
        P1E_SETTLE(20);

        /* Case C: Real MPC Undo right after P2 -> P4 (both LIFO top-track and coalesced all-track
         * reverts) must still protect P4's bank slot with "MPC UNDO/EXT - SLOT KEPT". */
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
        }
        nm_expect_lane(&nm, 5, p2_t6, 2);
        P1E_SETTLE(20);
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 3.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
        }
        nm_expect_lane(&nm, 5, p4_t6, 2);
        P1E_SETTLE(20);
        /* LIFO Undo #1 reverts col 5 (highest changed col) back to P2's pads. */
        pthread_mutex_lock(&nm.mu);
        memcpy(nm.col_notes[5], p2_t6, sizeof p2_t6); nm.col_count[5] = 2; nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "port_status", "MPC UNDO/EXT - SLOT KEPT");
        /* Next Undo reverts col 3 back to P2's melody too. */
        pthread_mutex_lock(&nm.mu);
        memcpy(nm.col_notes[3], p2_t4, sizeof p2_t4); nm.col_count[3] = 2; nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        P1E_SETTLE(20);
        /* Switching away and back restores P4's full 4-track pattern intact. */
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
        }
        nm_expect_lane(&nm, 3, p2_t4, 2);
        nm_expect_lane(&nm, 5, p2_t6, 2);
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 3.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
        }
        nm_expect_lane(&nm, 2, p2_t3, 3);
        nm_expect_lane(&nm, 3, p4_t4, 3);
        nm_expect_lane(&nm, 4, p2_t5, 2);
        nm_expect_lane(&nm, 5, p4_t6, 2);

        /* Case D: Coalesced MPC Undo right after switching P2 -> fresh empty P6 must keep P6 empty. */
        {
            uint32_t r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
            P1E_SETTLE(20);
            r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 5.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
            P1E_SETTLE(20);
            pthread_mutex_lock(&nm.mu);
            memcpy(nm.col_notes[2], p2_t3, sizeof p2_t3); nm.col_count[2] = 3;
            memcpy(nm.col_notes[3], p2_t4, sizeof p2_t4); nm.col_count[3] = 2;
            memcpy(nm.col_notes[4], p2_t5, sizeof p2_t5); nm.col_count[4] = 2;
            memcpy(nm.col_notes[5], p2_t6, sizeof p2_t6); nm.col_count[5] = 2;
            nm.rev++;
            pthread_mutex_unlock(&nm.mu);
            wait_display(fx, "port_status", "MPC UNDO/EXT - SLOT KEPT");
            r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
            P1E_SETTLE(20);
            r0 = nm_rev(&nm);
            fx->setParameter(fx, param("pattern"), 5.0f / 7.0f);
            CHECK(nm_wait_rev_ge(&nm, r0 + 5));
            nm_expect_lane(&nm, 2, NULL, 0);
            nm_expect_lane(&nm, 3, NULL, 0);
            nm_expect_lane(&nm, 4, NULL, 0);
            nm_expect_lane(&nm, 5, NULL, 0);
        }

        #undef P1E_SETTLE

        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
        pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }

    /* P2 (1): NATIVE/MIDI mode switch, state persistence (|MODE=MIDI only in MIDI mode),
     * zero bridge writes in MIDI mode, and no bank wipe or blind push on Native->MIDI->Native. */
    {
        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.epoch = 9; nm.rev = 1; nm.len_ticks = 3840;
        snprintf(nm.project_name, sizeof nm.project_name, "ModeTest");
        nm.notes[0] = (MockMpcNote){ 0, 240, 36, 110, 100 }; /* P1: C1 */
        nm.count = 1;
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_p2_mode_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);

        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");
        CHECK(fx->getParameter(fx, param("bridge_mode")) < 0.5f);

        /* Populate P2 with folded drum note (67 -> 51), then return to P1 (C1). */
        int p2_drum = tb_mpc_drum_wrap(67);
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        CHECK(nm_wait_note(&nm, 0, -1, 0));
        input(fx, 0x90, 67, 100);
        CHECK(nm_wait_note(&nm, 0, p2_drum, 1));
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_note(&nm, 0, 36, 1));
        for (int tries = 0; tries < 20; ++tries) {
            process(fx);
            struct timespec ts = { 0, 15000000L };
            nanosleep(&ts, NULL);
        }

        /* Native state save must NOT contain |MODE=MIDI (byte-identical to before). */
        void *chunk = NULL;
        intptr_t native_len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
        CHECK(native_len > 16);
        char *native_state = malloc((size_t)native_len + 1); CHECK(native_state);
        memcpy(native_state, chunk, (size_t)native_len); native_state[native_len] = '\0';
        CHECK(strstr(native_state, "|MODE=MIDI") == NULL);

        /* Switch to MIDI mode: no bridge_missing banner, shows MIDI MODE, queues zero bridge writes. */
        uint32_t rev_before = nm_rev(&nm);
        pthread_mutex_lock(&nm.mu);
        uint32_t rep_before = nm.replace_calls[1], sl_before = nm.set_len_calls[1];
        pthread_mutex_unlock(&nm.mu);

        fx->setParameter(fx, param("bridge_mode"), 1.0f);
        CHECK(fx->getParameter(fx, param("bridge_mode")) > 0.5f);
        CHECK(fx->getParameter(fx, param("bridge_missing")) < 0.5f);
        display(fx, "port_status", text); CHECK(!strcmp(text, "MIDI MODE"));

        /* Enter note, set trig condition, switch pattern in MIDI mode -> zero bridge writes, ALSA plays! */
        input(fx, 0x90, 60, 100);
        fx->setParameter(fx, param("period"), 0.25f);
        display(fx, "period", text); CHECK(!strcmp(text, "4 cycles"));
        int alsa_before = count();
        time_info.flags = (1 << 1) | (1 << 9) | (1 << 10);
        time_info.ppqPos = 0;
        process(fx);
        CHECK(count() > alsa_before);

        /* Save MIDI state -> must end with |MODE=MIDI. */
        chunk = NULL;
        intptr_t midi_len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
        CHECK(midi_len > 16);
        char *midi_state = malloc((size_t)midi_len + 1); CHECK(midi_state);
        memcpy(midi_state, chunk, (size_t)midi_len); midi_state[midi_len] = '\0';
        size_t mslen = strlen(midi_state);
        CHECK(mslen > 10 && !strcmp(midi_state + mslen - 10, "|MODE=MIDI"));

        /* Switch internal pattern in MIDI mode and verify still zero bridge writes. */
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        {
            struct timespec ts = { 0, 100000000L };
            nanosleep(&ts, NULL);
        }
        pthread_mutex_lock(&nm.mu);
        CHECK(nm.replace_calls[1] == rep_before && nm.set_len_calls[1] == sl_before && nm.rev == rev_before);
        pthread_mutex_unlock(&nm.mu);

        /* Switch back to Native mode: stops engine, no blind push, and neither P1 nor P2 wiped! */
        time_info.flags &= ~(1 << 1);
        fx->setParameter(fx, param("bridge_mode"), 0.0f);
        wait_display(fx, "port_status", "Drums [DRM] [P2]");
        {
            struct timespec ts = { 0, 100000000L };
            nanosleep(&ts, NULL);
        }
        pthread_mutex_lock(&nm.mu);
        CHECK(nm.replace_calls[1] == rep_before && nm.set_len_calls[1] == sl_before);
        pthread_mutex_unlock(&nm.mu);
        /* Switching P2 -> P1 restores P1 (C1) and P1 -> P2 restores P2! */
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_note(&nm, 0, 36, 1));
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        CHECK(nm_wait_note(&nm, 0, p2_drum, 1));
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);

        /* Fresh instance: loading MIDI state restores MIDI mode even with live bridge! */
        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");
        CHECK(fx->dispatcher(fx, 24, 0, midi_len, midi_state, 0));
        CHECK(fx->getParameter(fx, param("bridge_mode")) > 0.5f);
        CHECK(fx->getParameter(fx, param("bridge_missing")) < 0.5f);
        display(fx, "port_status", text); CHECK(!strcmp(text, "MIDI MODE"));
        display(fx, "period", text); CHECK(!strcmp(text, "4 cycles"));

        /* Loading Native state (without token) switches back to Native mode cleanly. */
        CHECK(fx->dispatcher(fx, 24, 0, native_len, native_state, 0));
        CHECK(fx->getParameter(fx, param("bridge_mode")) < 0.5f);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");

        /* P2 (3): Native drum track folds incoming MIDI notes to TB_MPC_DRUM_BASE..+15,
         * while non-drum tracks (e.g. keygroup) keep raw pitch. */
        fx->setParameter(fx, param("cell_9"), 1.0f);
        input(fx, 0x90, 52, 100); /* 52 = 36 + 16 -> wraps to TB_MPC_DRUM_BASE (36) */
        CHECK(nm_wait_note(&nm, 240, TB_MPC_DRUM_BASE, 2));
        pthread_mutex_lock(&nm.mu);
        nm.track_count = 2;
        nm.tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
        nm.tracks[1] = (MockMpcTrack){ 1, "keygroup", "Bass", "" };
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "head_1", "Bass KEY");
        fx->setParameter(fx, param("cell_17"), 1.0f);
        input(fx, 0x90, 67, 100);
        CHECK(nm_wait_note(&nm, 480, 67, 3));

        free(native_state);
        free(midi_state);
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
        pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }

    /* Pass 2 P1(a): New track appearing mid-session on pattern 3 gets one SET_LEN
     * with the active slot's length (existing tracks untouched), and pattern switches
     * away and back keep the new lane's length consistent. */
    {
        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.rev = 1; nm.len_ticks = 3840;
        nm.track_count = 3;
        nm.tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
        nm.tracks[1] = (MockMpcTrack){ 1, "drum", "Drums", "" };
        nm.tracks[2] = (MockMpcTrack){ 2, "keygroup", "Bass", "" };
        nm.col_len_ticks[1] = 3840; /* 16 steps on P1 */
        nm.col_len_ticks[2] = 3840; /* 16 steps on P1 */
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_p1a_newtrk_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);

        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");

        /* Switch to Pattern 3 and set both tracks to 32 steps (7680 ticks). */
        uint32_t rev_p3 = nm_rev(&nm);
        fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
        CHECK(nm_wait_rev(&nm, rev_p3 + 2));
        fx->setParameter(fx, param("length"), 31.0f / 127.0f);
        CHECK(nm_wait_set_len(&nm, 1, 1, 7680));
        fx->setParameter(fx, param("head_2"), 1.0f);
        fx->setParameter(fx, param("length"), 31.0f / 127.0f);
        CHECK(nm_wait_set_len(&nm, 2, 1, 7680));
        wait_display(fx, "port_status", "Bass [KEY] [P3]");
        {
            struct timespec ts = { 0, 100000000L };
            nanosleep(&ts, NULL);
        }
        pthread_mutex_lock(&nm.mu);
        uint32_t sl1 = nm.set_len_calls[1], sl2 = nm.set_len_calls[2];
        uint32_t rep1 = nm.replace_calls[1], rep2 = nm.replace_calls[2];
        /* Add a new drum track col 3 mid-session while on P3 (defaulting to sequence len = 64 steps). */
        nm.tracks[3] = (MockMpcTrack){ 3, "drum", "Kit2", "" };
        nm.col_len_ticks[3] = 15360;
        nm.track_count = 4;
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);

        wait_display(fx, "head_3", "Kit2 DRM");
        CHECK(nm_wait_set_len(&nm, 3, 1, 7680));
        {
            struct timespec ts = { 0, 250000000L };
            nanosleep(&ts, NULL);
        }
        pthread_mutex_lock(&nm.mu);
        CHECK(nm.set_len_calls[3] == 1 && nm.last_set_len[3] == 7680 && nm.replace_calls[3] == 0);
        CHECK(nm.set_len_calls[1] == sl1 && nm.set_len_calls[2] == sl2);
        CHECK(nm.replace_calls[1] == rep1 && nm.replace_calls[2] == rep2);
        pthread_mutex_unlock(&nm.mu);

        /* Switch P3 -> P1 (existing slot, 16 steps): col 3 gets P1's length (3840). */
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_set_len(&nm, 3, 2, 3840));
        /* Switch P1 -> P4 (fresh slot, already 3840): no redundant SET_LEN for col 3. */
        uint32_t rev_p4 = nm_rev(&nm);
        fx->setParameter(fx, param("pattern"), 3.0f / 7.0f);
        CHECK(nm_wait_rev(&nm, rev_p4 + 3));
        /* Switch P4 -> P3: col 3 restores its captured 32-step length (7680). */
        fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
        CHECK(nm_wait_set_len(&nm, 3, 3, 7680));

        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
        pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }

    test_native_added_tracks();
    test_pattern_queue_loop();

    /* Pass 2 P1(b): SELECT is a latched toggle on press edge; release does not clear it,
     * host automation echoes do not self-cancel it, and a second press exits and clears. */
    {
        fx = VSTPluginMain(master); CHECK(fx);
        fx->setParameter(fx, param("advance"), 0);
        fx->setParameter(fx, param("cell_1"), 1); input(fx, 0x90, 60, 80);
        fx->setParameter(fx, param("cell_9"), 1); input(fx, 0x90, 62, 90);
        fx->setParameter(fx, param("cell_17"), 1); input(fx, 0x90, 64, 100);
        fx->setParameter(fx, param("cell_25"), 1); input(fx, 0x90, 65, 110);
        fx->setParameter(fx, param("cell_1"), 1);

        /* Press and release SELECT -> latches ON and survives automation echo. */
        fx->setParameter(fx, param("select_mode"), 1);
        fx->setParameter(fx, param("select_mode"), 0);
        for (int i = 0; i < 16; ++i) process(fx);
        CHECK(fx->getParameter(fx, param("select_mode")) == 1);

        /* Tap 3 steps (tapping row 2 twice to toggle it off): select_mode stays 1. */
        fx->setParameter(fx, param("cell_17"), 1); /* row 3 on */
        fx->setParameter(fx, param("cell_9"), 1);  /* row 2 on */
        fx->setParameter(fx, param("cell_25"), 1); /* row 4 on */
        fx->setParameter(fx, param("cell_9"), 1);  /* row 2 off */
        for (int i = 0; i < 16; ++i) process(fx);
        CHECK(fx->getParameter(fx, param("select_mode")) == 1);
        CHECK(fx->getParameter(fx, param("cell_1")) == 1);
        CHECK(fx->getParameter(fx, param("cell_9")) == 0);
        CHECK(fx->getParameter(fx, param("cell_17")) == 1);
        CHECK(fx->getParameter(fx, param("cell_25")) == 1);

        /* Second press + release exits SELECT and clears the multi-step mask. */
        fx->setParameter(fx, param("select_mode"), 1);
        fx->setParameter(fx, param("select_mode"), 0);
        for (int i = 0; i < 16; ++i) process(fx);
        CHECK(fx->getParameter(fx, param("select_mode")) == 0);
        CHECK(fx->getParameter(fx, param("cell_1")) == 1); /* cursor step only */
        CHECK(fx->getParameter(fx, param("cell_9")) == 0);
        CHECK(fx->getParameter(fx, param("cell_17")) == 0);
        CHECK(fx->getParameter(fx, param("cell_25")) == 0);
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
    }

    /* Pass 2 P2(a)-(d): Long-clip safety, view-only lanes, step-max rounding edge, and note-cap view-only. */
    {
        char expected_vo[64];
        snprintf(expected_vo, sizeof expected_vo, "CLIP LONGER THAN %d - VIEW ONLY", TB_STEPS);
        int64_t max_ticks = (int64_t)TB_STEPS * 240;

        /* Two tracks report the same 16-bar extent. Only one has a 16-bar loop. */
        NativeMock nm;
        memset(&nm, 0, sizeof nm);
        pthread_mutex_init(&nm.mu, NULL);
        nm.rev = 1; nm.len_ticks = 16 * 3840; nm.report_loop_len = 1;
        nm.track_count = 3;
        nm.tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
        nm.tracks[1] = (MockMpcTrack){ 1, "drum", "Drums", "" };
        nm.tracks[2] = (MockMpcTrack){ 2, "keygroup", "LongKeys", "" };
        nm.col_len_ticks[2] = nm.len_ticks;
        nm.notes[0] = (MockMpcNote){ 0, 240, 36, 110, 100 };
        nm.count = 1;
        snprintf(nm.path, sizeof nm.path, "/tmp/tb_host_p2_long_%d.sock", (int)getpid());
        unlink(nm.path);
        nm.lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm.lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm.path);
        CHECK(bind(nm.lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm.lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm.lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, &nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm.path, 1);

        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");
        /* Selecting the long lane immediately shows the view-only banner. */
        fx->setParameter(fx, param("head_2"), 1);
        wait_display(fx, "port_status", expected_vo);

        /* Copy step/track from editable lane first so paste paths are active. */
        fx->setParameter(fx, param("head_1"), 1);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");
        fx->setParameter(fx, param("copy_step"), 1);
        fx->setParameter(fx, param("copy_track"), 1);

        /* Select long lane (col 2): every write path is a no-op and shows the view-only notice. */
        fx->setParameter(fx, param("head_2"), 1);
        fx->setParameter(fx, param("paste_step"), 1);
        wait_display(fx, "port_status", expected_vo);
        input(fx, 0x90, 60, 100);
        fx->setParameter(fx, param("length"), 0.0f);
        fx->setParameter(fx, param("eu_generate"), 1);
        fx->setParameter(fx, param("clear"), 1);
        fx->setParameter(fx, param("clear_track"), 1);
        fx->setParameter(fx, param("paste_track"), 1);
        fx->setParameter(fx, param("roll_length"), 0.25f);
        /* Switch P1 -> P2 -> P1: long col 2 must receive zero SET_LEN and zero REPLACE. */
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        CHECK(nm_wait_note(&nm, 0, -1, 0));
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_note(&nm, 0, 36, 1));
        {
            struct timespec ts = { 0, 150000000L };
            nanosleep(&ts, NULL);
        }
        pthread_mutex_lock(&nm.mu);
        CHECK(nm.set_len_calls[2] == 0 && nm.replace_calls[2] == 0);
        CHECK(nm.col_len_ticks[2] == 16 * 3840 && nm.len_ticks == 16 * 3840);
        pthread_mutex_unlock(&nm.mu);
        /* Sibling editable lane (col 1) still edits cleanly. */
        fx->setParameter(fx, param("head_1"), 1);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");
        fx->setParameter(fx, param("cell_9"), 1);
        input(fx, 0x90, 38, 105);
        CHECK(nm_wait_note(&nm, 240, 38, 2));

        /* P2(c): Exact max_steps clip with a late last-step note (tick = max_ticks - 60)
         * is marked view-only so the note survives edit attempts and pattern switches. */
        pthread_mutex_lock(&nm.mu);
        nm.col_len_ticks[1] = max_ticks;
        nm.notes[0] = (MockMpcNote){ 0, 240, 36, 110, 100 };
        nm.notes[1] = (MockMpcNote){ max_ticks - 60, 120, 42, 95, 100 };
        nm.count = 2;
        nm.rev++;
        uint32_t sl1_c = nm.set_len_calls[1], rep1_c = nm.replace_calls[1];
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "port_status", expected_vo);
        fx->setParameter(fx, param("cell_1"), 1);
        fx->setParameter(fx, param("clear"), 1);
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        fx->setParameter(fx, param("pattern"), 0.0f);
        {
            struct timespec ts = { 0, 150000000L };
            nanosleep(&ts, NULL);
        }
        pthread_mutex_lock(&nm.mu);
        CHECK(nm.set_len_calls[1] == sl1_c && nm.replace_calls[1] == rep1_c);
        CHECK(nm.count == 2 && nm.notes[1].tick == max_ticks - 60 && nm.notes[1].note == 42);
        pthread_mutex_unlock(&nm.mu);

        /* P2(d): Bridge claims more notes than served (read cap exceeded) -> TOO MANY NOTES - VIEW ONLY. */
        pthread_mutex_lock(&nm.mu);
        nm.col_len_ticks[1] = 3840;
        nm.notes[0] = (MockMpcNote){ 0, 240, 36, 110, 100 };
        nm.count = 1;
        nm.claimed_notes[1] = 600;
        nm.rev++;
        sl1_c = nm.set_len_calls[1]; rep1_c = nm.replace_calls[1];
        pthread_mutex_unlock(&nm.mu);
        {
            struct timespec ts = { 0, 250000000L };
            nanosleep(&ts, NULL);
        }
        for (int i = 0; i < 700; ++i) process(fx); /* expire any prior switch-guard toast */
        wait_display(fx, "port_status", "TOO MANY NOTES - VIEW ONLY");
        input(fx, 0x90, 38, 100);
        fx->setParameter(fx, param("clear_track"), 1);
        fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
        {
            struct timespec ts = { 0, 150000000L };
            nanosleep(&ts, NULL);
        }
        pthread_mutex_lock(&nm.mu);
        CHECK(nm.set_len_calls[1] == sl1_c && nm.replace_calls[1] == rep1_c);
        pthread_mutex_unlock(&nm.mu);

        /* Once the live track fits again, its view-only notice clears on the next poll. */
        pthread_mutex_lock(&nm.mu);
        nm.claimed_notes[1] = 0;
        nm.rev++;
        pthread_mutex_unlock(&nm.mu);
        wait_display(fx, "port_status", "Drums [DRM] [P2]");
        fx->setParameter(fx, param("cell_1"), 1);
        input(fx, 0x90, 38, 100);
        CHECK(nm_wait_note(&nm, 0, 38, 1));

        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm.stop, 1); shutdown(nm.lfd, SHUT_RDWR); close(nm.lfd);
        pthread_join(th, NULL); unlink(nm.path); unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm.mu);
    }

    /* Pass 2 P2.5: Persist native pattern bank (patterns 2-8) sparsely in plugin state.
     * Covers: single-pattern byte-identical save, 8-slot round-trip (pre-connect and
     * post-connect load with zero bridge writes until switch), old-format load, and
     * dense 8-slot x 8-track project staying well under the 64 KB VST chunk cap. */
    {
        NativeMock *nm = calloc(1, sizeof *nm); CHECK(nm);
        pthread_mutex_init(&nm->mu, NULL);
        nm->rev = 1; nm->epoch = 10; nm->len_ticks = 3840; nm->multi_col = 1;
        snprintf(nm->project_name, sizeof nm->project_name, "BankPersist");
        nm->track_count = 3;
        nm->tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
        nm->tracks[1] = (MockMpcTrack){ 1, "drum", "Drums", "" };
        nm->tracks[2] = (MockMpcTrack){ 2, "keygroup", "Synth", "" };
        nm->col_len_ticks[1] = TB_STEPS * 240;
        nm->col_len_ticks[2] = 3840;
        const MockMpcNote p1_drum = { (TB_STEPS - 1) * 240, 240, 36, 110, 100 };
        nm->col_notes[1][0] = p1_drum;
        nm->col_count[1] = 1;
        nm->col_notes[2][0] = (MockMpcNote){ 240, 480, 60, 95, 75 };
        nm->col_count[2] = 1;
        snprintf(nm->path, sizeof nm->path, "/tmp/tb_host_p25_bank_%d.sock", (int)getpid());
        unlink(nm->path);
        nm->lfd = socket(AF_UNIX, SOCK_STREAM, 0); CHECK(nm->lfd >= 0);
        struct sockaddr_un sa; memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX; snprintf(sa.sun_path, sizeof sa.sun_path, "%s", nm->path);
        CHECK(bind(nm->lfd, (struct sockaddr *)&sa, sizeof sa) == 0 && listen(nm->lfd, 4) == 0);
        struct timeval tv = { 0, 50000 };
        setsockopt(nm->lfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        pthread_t th; CHECK(pthread_create(&th, NULL, native_mock_main, nm) == 0);
        setenv("TB_MPC_EXT_SOCK", nm->path, 1);

        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");

        /* 1. Single-pattern native save stays byte-identical (no |NB1: section). */
        chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
        CHECK(len > 0 && len < (intptr_t)sizeof bank);
        char p1_only[TB_STATE_CAP];
        memcpy(p1_only, chunk, (size_t)len); p1_only[len] = '\0';
        CHECK(!strstr(p1_only, "|NB1:"));
        CHECK(!memcmp(p1_only + 16, "TB3:", 4));

        /* 2. Populate all 8 patterns with distinct notes, velocities, gates, timing, lengths, and scale. */
        static const int slot_lens[8] = { TB_STEPS, 8, 32, 12, 24, 16, 4, 64 };
        MockMpcNote drums[8] = { p1_drum }, keys[8] = { nm->col_notes[2][0] };
        fx->setParameter(fx, param("bridge_mode"), 1);
        fx->setParameter(fx, param("length"), 1); /* Exercise a TBF base alongside NB1. */
        fx->setParameter(fx, param("bridge_mode"), 0);
        wait_display(fx, "port_status", "Drums [DRM] [P1]");
        fx->setParameter(fx, param("advance"), 0);
        fx->setParameter(fx, param("scale"), 7.0f / 7.0f); /* MPC DRUMS scale on active track */
        for (int sl = 1; sl < 8; ++sl) {
            uint32_t r0 = nm_rev(nm);
            fx->setParameter(fx, param("pattern"), (float)sl / 7.0f);
            CHECK(nm_wait_rev_ge(nm, r0 + 2));
            /* Set col 1 length to slot_lens[sl] and enter a note with unique pitch/vel. */
            fx->setParameter(fx, param("head_1"), 1);
            fx->setParameter(fx, param("length"), (float)(slot_lens[sl] - 1) / 127.0f);
            fx->setParameter(fx, param("cell_1"), 1);
            input(fx, 0x90, 36 + sl, 80 + sl * 5);
            /* Enter a note on col 2 with unique pitch and custom gate. */
            fx->setParameter(fx, param("head_2"), 1);
            fx->setParameter(fx, param("cell_2"), 1);
            input(fx, 0x90, 60 + sl * 2, 90 + sl * 3);
            if (sl == 2) {
                /* Add non-default probability & timing on P3 col 2. */
                fx->setParameter(fx, param("period"), 4.0f / 16.0f);
                fx->setParameter(fx, param("timing"), 0.75f); /* +25% timing */
            }
            struct timespec ts = { 0, 120000000L };
            nanosleep(&ts, NULL);
            pthread_mutex_lock(&nm->mu);
            CHECK(nm->col_count[1] == 1 && nm->col_count[2] == 1);
            drums[sl] = nm->col_notes[1][0];
            keys[sl] = nm->col_notes[2][0];
            pthread_mutex_unlock(&nm->mu);
        }
        /* Switch back to Pattern 3 (slot 2) as the saved active slot. */
        {
            uint32_t r0 = nm_rev(nm);
            fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
            CHECK(nm_wait_rev_ge(nm, r0 + 2));
            struct timespec ts = { 0, 120000000L };
            nanosleep(&ts, NULL);
        }
        chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
        CHECK(len > 0 && len < 65536);
        char saved8[TB_STATE_CAP];
        memcpy(saved8, chunk, (size_t)len); saved8[len] = '\0';
        CHECK(strstr(saved8, "|NB1:") != NULL);
        CHECK(!memcmp(saved8 + 16, "TBF:", 4));

        /* A 16-bar live clip must not replace or erase that track's stored lanes. */
        fx->setParameter(fx, param("head_1"), 1);
        pthread_mutex_lock(&nm->mu);
        nm->col_len_ticks[1] = 16 * 3840;
        nm->col_notes[1][0] = p1_drum;
        nm->col_count[1] = 1;
        nm->rev++;
        uint32_t locked_replaces = nm->replace_calls[1], locked_lengths = nm->set_len_calls[1];
        pthread_mutex_unlock(&nm->mu);
        wait_display(fx, "length", "128");
        uint32_t r0 = nm_rev(nm);
        fx->setParameter(fx, param("pattern"), 0.0f);
        CHECK(nm_wait_rev_ge(nm, r0 + 1));
        r0 = nm_rev(nm);
        fx->setParameter(fx, param("pattern"), 2.0f / 7.0f);
        CHECK(fx->dispatcher(fx, 23, 0, 0, &chunk, 0) > 0);
        CHECK(nm_wait_rev_ge(nm, r0 + 1));
        const char *nb1 = strstr(chunk, "|NB1:");
        CHECK(nb1 && !strcmp(nb1, strstr(saved8, "|NB1:")));
        pthread_mutex_lock(&nm->mu);
        CHECK(nm->replace_calls[1] == locked_replaces && nm->set_len_calls[1] == locked_lengths);
        CHECK(nm->col_len_ticks[1] == 16 * 3840 && nm->col_notes[1][0].tick == p1_drum.tick);
        pthread_mutex_unlock(&nm->mu);
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);

        /* 3. Reload into a fresh plugin instance (bridge temporarily offline -> pre-connect load)
         * and verify ZERO bridge writes on load/connect until the user switches pattern! */
        pthread_mutex_lock(&nm->mu);
        nm->offline = 1;
        nm->epoch = 11; /* simulate fresh MPC project open (new epoch) */
        nm->col_len_ticks[1] = TB_STEPS * 240; /* MPC reloads the main clip independently. */
        uint32_t rep1_before = nm->replace_calls[1], rep2_before = nm->replace_calls[2];
        uint32_t sl1_before = nm->set_len_calls[1], sl2_before = nm->set_len_calls[2];
        pthread_mutex_unlock(&nm->mu);

        fx = VSTPluginMain(master); CHECK(fx);
        CHECK(fx->dispatcher(fx, 24, 0, len, saved8, 0));
        CHECK((int)(fx->getParameter(fx, param("pattern")) * 7.0f + 0.5f) == 2);
        /* Bring bridge online and let TrackBoy connect. */
        pthread_mutex_lock(&nm->mu);
        nm->offline = 0;
        pthread_mutex_unlock(&nm->mu);
        wait_display(fx, "port_status", "Drums [DRM] [P3]");
        {
            struct timespec ts = { 0, 200000000L };
            nanosleep(&ts, NULL);
        }
        pthread_mutex_lock(&nm->mu);
        CHECK(nm->replace_calls[1] == rep1_before && nm->replace_calls[2] == rep2_before);
        CHECK(nm->set_len_calls[1] == sl1_before && nm->set_len_calls[2] == sl2_before);
        pthread_mutex_unlock(&nm->mu);

        /* Now switch through all 8 slots and verify each restores its exact notes & lengths! */
        static const int visit_order[8] = { 0, 1, 3, 4, 5, 6, 7, 2 };
        for (int vi = 0; vi < 8; ++vi) {
            int sl = visit_order[vi];
            uint32_t r0 = nm_rev(nm);
            fx->setParameter(fx, param("pattern"), (float)sl / 7.0f);
            CHECK(nm_wait_rev_ge(nm, r0 + 2));
            struct timespec ts = { 0, 120000000L };
            nanosleep(&ts, NULL);
            pthread_mutex_lock(&nm->mu);
            CHECK(nm->col_len_ticks[1] == (int64_t)slot_lens[sl] * 240);
            CHECK(nm->col_count[1] == 1 && same_note(&nm->col_notes[1][0], &drums[sl]));
            CHECK(nm->col_count[2] == 1 && same_note(&nm->col_notes[2][0], &keys[sl]));
            pthread_mutex_unlock(&nm->mu);
        }

        /* 4. The chunk can arrive before the bridge moves to the reloaded project. */
        pthread_mutex_lock(&nm->mu);
        rep1_before = nm->replace_calls[1]; rep2_before = nm->replace_calls[2];
        sl1_before = nm->set_len_calls[1]; sl2_before = nm->set_len_calls[2];
        pthread_mutex_unlock(&nm->mu);
        CHECK(fx->dispatcher(fx, 24, 0, len, saved8, 0));
        fx->setParameter(fx, param("head_1"), 1);
        wait_display(fx, "length", "32");
        pthread_mutex_lock(&nm->mu);
        nm->col_len_ticks[1] = TB_STEPS * 240;
        nm->col_notes[1][0] = p1_drum;
        nm->epoch++;
        nm->rev++;
        pthread_mutex_unlock(&nm->mu);
        wait_display(fx, "length", "128");
        CHECK(fx->dispatcher(fx, 23, 0, 0, &chunk, 0) > 0);
        nb1 = strstr(chunk, "|NB1:");
        CHECK(nb1 && !strcmp(nb1, strstr(saved8, "|NB1:")));
        pthread_mutex_lock(&nm->mu);
        CHECK(nm->replace_calls[1] == rep1_before && nm->replace_calls[2] == rep2_before);
        CHECK(nm->set_len_calls[1] == sl1_before && nm->set_len_calls[2] == sl2_before);
        pthread_mutex_unlock(&nm->mu);

        /* 5. A pre-NB1, pattern-1-only save round-trips byte for byte, and loading it
         * onto an active multi-pattern instance on the same epoch clears stale slots 2-8. */
        {
            intptr_t p1_len = (intptr_t)strlen(p1_only) + 1;
            CHECK(fx->dispatcher(fx, 24, 0, p1_len, p1_only, 0));
            CHECK((int)(fx->getParameter(fx, param("pattern")) * 7.0f + 0.5f) == 0);
            CHECK(fx->dispatcher(fx, 23, 0, 0, &chunk, 0) > 0);
            CHECK(!strstr((const char *)chunk, "|NB1:"));
            uint32_t r0 = nm_rev(nm);
            fx->setParameter(fx, param("pattern"), 1.0f / 7.0f);
            CHECK(nm_wait_rev_ge(nm, r0 + 2));
            struct timespec ts = { 0, 120000000L };
            nanosleep(&ts, NULL);
            pthread_mutex_lock(&nm->mu);
            CHECK(nm->col_count[1] == 0 && nm->col_count[2] == 0);
            pthread_mutex_unlock(&nm->mu);
        }
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        fx = VSTPluginMain(master); CHECK(fx);
        intptr_t p1_len = (intptr_t)strlen(p1_only) + 1;
        CHECK(fx->dispatcher(fx, 24, 0, p1_len, p1_only, 0));
        CHECK((int)(fx->getParameter(fx, param("pattern")) * 7.0f + 0.5f) == 0);
        CHECK(fx->dispatcher(fx, 23, 0, 0, &chunk, 0) == p1_len);
        CHECK(!memcmp(chunk, p1_only, (size_t)p1_len));
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);

        /* 6. Dense 8-slot x 8-track project (8 slots x 8 tracks x 32 notes = 2048 notes)
         * stays well under the 64 KB VST chunk cap and round-trips cleanly. */
        pthread_mutex_lock(&nm->mu);
        nm->epoch = 20;
        nm->track_count = 9;
        nm->tracks[0] = (MockMpcTrack){ 0, "plugin", "Plugin 001", "TrackBoy" };
        for (int t = 1; t <= 8; ++t) {
            snprintf(nm->tracks[t].type, sizeof nm->tracks[t].type, "keygroup");
            snprintf(nm->tracks[t].name, sizeof nm->tracks[t].name, "Trk%d", t);
            nm->tracks[t].col = (unsigned)t;
            nm->tracks[t].plugin[0] = '\0';
            nm->col_len_ticks[t] = 7680; /* 32 steps */
            nm->col_count[t] = 32;
            for (int st = 0; st < 32; ++st) {
                nm->col_notes[t][st] = (MockMpcNote){
                    (int64_t)st * 240, (st % 4 == 0) ? 480 : 240,
                    36 + ((t * 5 + st) % 48), 80 + (st % 40), (st % 5 == 0) ? 75 : 100
                };
            }
        }
        nm->rev++;
        pthread_mutex_unlock(&nm->mu);

        fx = VSTPluginMain(master); CHECK(fx);
        wait_display(fx, "port_status", "Trk1 [KEY] [P1]");
        /* Copy Pattern 1 across Patterns 2..8 so all 8 slots hold 8 tracks x 32 notes = 2048 notes. */
        fx->setParameter(fx, param("copy_pattern"), 1);
        for (int sl = 1; sl < 8; ++sl) {
            if (sl > 1) {
                struct timespec dts = { 0, 260000000L }; /* clear 250ms momentary button debounce */
                nanosleep(&dts, NULL);
            }
            uint32_t r0 = nm_rev(nm);
            fx->setParameter(fx, param("pattern"), (float)sl / 7.0f);
            CHECK(nm_wait_rev_ge(nm, r0 + 8));
            uint32_t r1 = nm_rev(nm);
            fx->setParameter(fx, param("paste_pattern"), 1);
            fx->setParameter(fx, param("paste_pattern"), 0);
            CHECK(nm_wait_rev_ge(nm, r1 + 8));
        }
        chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
        CHECK(len > 0 && len < 65536);
        CHECK(len < 30000); /* 2048 dense notes across 8 slots should be ~20 KB */
        char dense_saved[TB_STATE_CAP];
        memcpy(dense_saved, chunk, (size_t)len); dense_saved[len] = '\0';
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);

        /* Reload dense 8-slot save and verify P1 & P8 restore 32 notes on Trk8. */
        fx = VSTPluginMain(master); CHECK(fx);
        CHECK(fx->dispatcher(fx, 24, 0, len, dense_saved, 0));
        wait_display(fx, "port_status", "Trk1 [KEY] [P8]");
        {
            uint32_t r0 = nm_rev(nm);
            fx->setParameter(fx, param("pattern"), 0.0f);
            CHECK(nm_wait_rev_ge(nm, r0 + 8));
            struct timespec ts = { 0, 100000000L };
            nanosleep(&ts, NULL);
        }
        pthread_mutex_lock(&nm->mu);
        CHECK(nm->col_count[8] == 32 && nm->col_notes[8][0].len == 480 && nm->col_notes[8][0].prob == 75);
        pthread_mutex_unlock(&nm->mu);

        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        atomic_store(&nm->stop, 1); shutdown(nm->lfd, SHUT_RDWR); close(nm->lfd);
        pthread_join(th, NULL); unlink(nm->path); unsetenv("TB_MPC_EXT_SOCK");
        pthread_mutex_destroy(&nm->mu);
        free(nm);
    }

    /* Pass 2 P3: 128-step multi-select across the 64-step boundary (TbStepMask lo+hi),
     * page 7 (rows 113-128) editing, and TBF: + |MODE=MIDI round-trip. */
    {
        fx = VSTPluginMain(master); CHECK(fx);
        fx->setParameter(fx, param("advance"), 0);
        fx->setParameter(fx, param("length"), 1.0f); /* 128 steps */
        display(fx, "length", text); CHECK(!strcmp(text, "128"));
        /* Enter notes at step 63 (page 3, row 16) and step 66 (page 4, row 3). */
        fx->setParameter(fx, param("page"), 3.0f / 7.0f);
        display(fx, "page", text); CHECK(!strcmp(text, "49-64"));
        fx->setParameter(fx, param("cell_121"), 1); /* row 64 (idx 63) */
        input(fx, 0x90, 60, 100);
        fx->setParameter(fx, param("page"), 4.0f / 7.0f);
        display(fx, "page", text); CHECK(!strcmp(text, "65-80"));
        fx->setParameter(fx, param("cell_17"), 1); /* row 67 (idx 66) */
        input(fx, 0x90, 64, 110);
        /* SELECT across the 64-step boundary (idx 63 + idx 66), copy, paste at page 7 row 121 (idx 120). */
        fx->setParameter(fx, param("select_mode"), 1);
        fx->setParameter(fx, param("select_mode"), 0);
        fx->setParameter(fx, param("page"), 3.0f / 7.0f);
        fx->setParameter(fx, param("cell_121"), 1); /* adds idx 63 to idx 66 */
        fx->setParameter(fx, param("copy_step"), 1);
        fx->setParameter(fx, param("select_mode"), 1);
        fx->setParameter(fx, param("select_mode"), 0);
        fx->setParameter(fx, param("page"), 7.0f / 7.0f);
        display(fx, "page", text); CHECK(!strcmp(text, "113-128"));
        fx->setParameter(fx, param("cell_65"), 1); /* row 121 (idx 120) */
        fx->setParameter(fx, param("paste_step"), 1);
        display(fx, "cell_65", text); CHECK(strstr(text, "C3"));
        display(fx, "cell_89", text); CHECK(strstr(text, "E3")); /* row 124 (idx 123) */
        /* Save in MIDI mode (TBF: + |MODE=MIDI), clear, and reload cleanly. */
        fx->setParameter(fx, param("bridge_mode"), 1);
        chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
        CHECK(len > 200 && len < TB_STATE_CAP);
        char saved128[TB_STATE_CAP];
        memcpy(saved128, chunk, (size_t)len); saved128[len] = '\0';
        CHECK(!memcmp(saved128 + 16, "TBF:", 4) && strstr(saved128, "|MODE=MIDI") != NULL);
        fx->setParameter(fx, param("clear_track"), 1);
        display(fx, "cell_65", text); CHECK(strstr(text, "---"));
        CHECK(fx->dispatcher(fx, 24, 0, len, saved128, 0));
        display(fx, "cell_65", text); CHECK(strstr(text, "C3"));
        display(fx, "cell_89", text); CHECK(strstr(text, "E3"));
        display(fx, "length", text); CHECK(!strcmp(text, "128"));
        CHECK(fx->getParameter(fx, param("bridge_mode")) == 1);
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
    }

    dlclose(fake);
    puts("VST host and fake ALSA integration passed");
    return 0;
}
