#define _POSIX_C_SOURCE 200809L
#include "mpc_ext_client.h"

#include <assert.h>
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

static void test_pack_chords_and_microtiming(void) {
    TbMpcRawNote notes[] = {
        { 0,   240, 42, 100, 75  }, /* unsorted order -> should sort ascending */
        { 0,   240, 36, 127, 100 }, /* Kick (lowest -> voice[0]) */
        { 0,   120, 46, 88,  100 }, /* Open hat */
        { 0,   240, 38, 115, 90  }, /* Snare */
        { 0,   240, 49, 99,  100 }, /* 5th note -> overflow */
        { 264, 240, 36, 110, 100 }, /* step 1, +24t (+10%) */
        { 456, 480, 42, 95,  50  }, /* step 2, -24t (-10%), gate 200% */
        { 720, 7680, 48, 100, 100 }, /* step 3, 32-step hold (3200%) */
    };
    TbMpcLane lane;
    tb_mpc_ext_pack_clip(1, 1, 4, 7680, notes, 8, &lane); /* 32 steps */
    assert(lane.valid && lane.mpc_col == 1 && lane.length == 32 && lane.overflow == 1);
    assert(lane.step[0].count == 4 && lane.step[0].overflow == 1);
    assert(lane.step[0].voice[0].note == 36 && lane.step[0].voice[0].velocity == 127);
    assert(lane.step[0].voice[1].note == 38 && lane.step[0].voice[1].prob == 90);
    assert(lane.step[0].voice[2].note == 42 && lane.step[0].voice[2].prob == 75);
    assert(lane.step[0].voice[3].note == 46 && lane.step[0].voice[3].gate == 50);
    assert(lane.step[1].count == 1 && lane.step[1].voice[0].note == 36 &&
           lane.step[1].voice[0].timing == 10 && lane.step[1].voice[0].tick_off == 24 &&
           lane.step[1].voice[0].timing_set == 1);
    assert(lane.step[2].count == 1 && lane.step[2].voice[0].note == 42 &&
           lane.step[2].voice[0].timing == -10 && lane.step[2].voice[0].tick_off == -24 &&
           lane.step[2].voice[0].gate == 200 && lane.step[2].voice[0].prob == 50);
    assert(lane.step[3].count == 1 && lane.step[3].voice[0].note == 48 &&
           lane.step[3].voice[0].gate == 3200);
}

typedef struct {
    int listen_fd;
    atomic_int stop;
    atomic_uint rev;
    atomic_uint list_calls;
    atomic_uint replace_calls;
    atomic_uint replace_notes;
    atomic_uint clear_calls;
    atomic_uint set_len_calls;
    atomic_long last_set_len;
    char path[96];
} MockServer;

static int send_str(int fd, const char *s) {
    size_t len = strlen(s), off = 0;
    while (off < len) {
        ssize_t n = send(fd, s + off, len - off, 0);
        if (n <= 0) return 0;
        off += (size_t)n;
    }
    return 1;
}

static int read_cmd(int fd, atomic_int *stop, char *buf, size_t cap) {
    size_t n = 0;
    while (n + 1 < cap && !atomic_load(stop)) {
        char ch = 0;
        ssize_t r = recv(fd, &ch, 1, 0);
        if (r < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return -1;
        }
        if (r == 0) return -1;
        if (ch == '\n') break;
        if (ch != '\r') buf[n++] = ch;
    }
    if (atomic_load(stop)) return -1;
    buf[n] = '\0';
    return (int)n;
}

static void *mock_server_main(void *arg) {
    MockServer *ms = arg;
    while (!atomic_load(&ms->stop)) {
        struct pollfd pfd = { .fd = ms->listen_fd, .events = POLLIN };
        if (poll(&pfd, 1, 50) <= 0) continue;
        int cfd = accept(ms->listen_fd, NULL, NULL);
        if (cfd < 0) continue;
        struct timeval tv = { 0, 100000 };
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        char line[256];
        while (!atomic_load(&ms->stop)) {
            if (read_cmd(cfd, &ms->stop, line, sizeof line) < 0) break;
            if (!strcmp(line, "HELLO")) {
                char resp[256];
                snprintf(resp, sizeof resp,
                    "OK proto=2 fw=3.10.1.12 caps=native_clips_rw,tracks,epoch,set_len epoch=1 rev=%u ready=1 cols=4 rows=9 sel_col=1 sel_row=0 seq_mode=1\n",
                    atomic_load(&ms->rev));
                send_str(cfd, resp);
            } else if (!strcmp(line, "TRACKS")) {
                /* col=0 is TrackBoy host track (must skip + cache stray notes!), col=1 is Drum, col=2 is Jura plugin, col=3 is Audio (must skip!) */
                send_str(cfd,
                    "TRACK col=0 type=plugin name=\"Plugin 001\" plugin=\"TrackBoy\"\n"
                    "TRACK col=1 type=drum name=\"Drums\" plugin=\"\"\n"
                    "TRACK col=2 type=plugin name=\"Plugin 002\" plugin=\"Jura\"\n"
                    "TRACK col=3 type=audio name=\"Audio 001\" plugin=\"\"\n"
                    "END count=4\n");
            } else if (!strcmp(line, "LIST")) {
                atomic_fetch_add(&ms->list_calls, 1u);
                send_str(cfd,
                    "CLIP col=0 row=0 state=4 notes=1 len=7680 sel=0\n"
                    "CLIP col=1 row=0 state=4 notes=3 len=3840 sel=1\n"
                    "CLIP col=2 row=0 state=4 notes=1 len=7680 sel=0\n"
                    "CLIP col=3 row=0 state=4 notes=0 len=3840 sel=0\n"
                    "CLIP col=1 row=1 state=1 notes=1 len=2880 sel=0\n"
                    "END count=5\n");
            } else if (!strcmp(line, "READ 0 0")) {
                send_str(cfd,
                    "NOTE tick=720 note=67 vel=64 len=240 prob=100\n"
                    "END count=1\n");
            } else if (!strcmp(line, "READ 1 0")) {
                send_str(cfd,
                    "NOTE tick=0 note=36 vel=127 len=240 prob=100\n"
                    "NOTE tick=0 note=42 vel=100 len=120 prob=80\n"
                    "NOTE tick=984 note=38 vel=116 len=240 prob=100\n"
                    "END count=3\n");
            } else if (!strcmp(line, "READ 2 0")) {
                send_str(cfd,
                    "NOTE tick=480 note=48 vel=110 len=480 prob=100\n"
                    "END count=1\n");
            } else if (!strcmp(line, "READ 1 1")) {
                send_str(cfd,
                    "NOTE tick=0 note=60 vel=90 len=240 prob=100\n"
                    "END count=1\n");
            } else if (!strncmp(line, "REPLACE ", 8)) {
                unsigned col = 0, row = 0, cnt = 0;
                int nf = -1;
                long long t0 = 0, t1 = 0;
                (void)sscanf(line, "REPLACE %u %u %d %lld %lld %u", &col, &row, &nf, &t0, &t1, &cnt);
                for (unsigned i = 0; i < cnt; ++i) {
                    char note_line[128];
                    (void)read_cmd(cfd, &ms->stop, note_line, sizeof note_line);
                }
                atomic_fetch_add(&ms->replace_calls, 1u);
                atomic_fetch_add(&ms->replace_notes, cnt);
                atomic_fetch_add(&ms->rev, 1u);
                send_str(cfd, "OK removed=1 added=2\n");
            } else if (!strncmp(line, "CLEAR ", 6)) {
                atomic_fetch_add(&ms->clear_calls, 1u);
                atomic_fetch_add(&ms->rev, 1u);
                send_str(cfd, "OK deleted=1\n");
            } else if (!strncmp(line, "SET_LEN ", 8)) {
                unsigned col = 0, row = 0;
                long long lt = 0;
                (void)sscanf(line, "SET_LEN %u %u %lld", &col, &row, &lt);
                atomic_store(&ms->last_set_len, (long)lt);
                atomic_fetch_add(&ms->set_len_calls, 1u);
                atomic_fetch_add(&ms->rev, 1u);
                char r[64];
                snprintf(r, sizeof r, "OK len=%lld\n", lt);
                send_str(cfd, r);
            } else {
                send_str(cfd, "END count=0\n");
            }
        }
        close(cfd);
    }
    return NULL;
}

static void wait_ms(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static void test_v2_pinned_columns_chords_and_set_len(void) {
    /* 1. Missing socket -> graceful fallback */
    setenv("TB_MPC_EXT_SOCK", "/tmp/tb-mpc-ext-missing.sock", 1);
    TbMpcExt client;
    tb_mpc_ext_init(&client);
    wait_ms(60);
    assert(!tb_mpc_ext_active(&client));
    tb_mpc_ext_close(&client);

    /* 2. Live v2 mock -> Pattern 1 defaults to Row 0 (Main), 1 pinned column per track! */
    MockServer ms;
    memset(&ms, 0, sizeof ms);
    atomic_store(&ms.rev, 5u);
    snprintf(ms.path, sizeof ms.path, "/tmp/tb-mpc-ext-v2-%ld.sock", (long)getpid());
    unlink(ms.path);
    ms.listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(ms.listen_fd >= 0);
    struct timeval tv = { 0, 100000 };
    setsockopt(ms.listen_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", ms.path);
    assert(bind(ms.listen_fd, (struct sockaddr *)&addr, sizeof addr) == 0);
    assert(listen(ms.listen_fd, 4) == 0);

    pthread_t sth;
    assert(pthread_create(&sth, NULL, mock_server_main, &ms) == 0);

    setenv("TB_MPC_EXT_SOCK", ms.path, 1);
    tb_mpc_ext_init(&client);

    TbMpcExtSnap snap;
    int ok = 0;
    for (int i = 0; i < 30; ++i) {
        if (tb_mpc_ext_snapshot(&client, &snap) && snap.row == 0 && snap.lane_count == 2) {
            ok = 1;
            break;
        }
        wait_ms(25);
    }
    assert(ok);
    assert(snap.proto == 2 && snap.epoch == 1 && snap.rev == 5);
    /* Host track stray note cached for ghost-note guard! */
    assert(snap.self_note_count == 1 && snap.self_len_ticks == 7680 &&
           snap.self_note[0].tick == 720 && snap.self_note[0].note == 67 && snap.self_note[0].vel == 64);
    /* Lane 0 = MPC col 1 ("Drums", 16 steps, 2 stacked voices on step 0 — 1 pinned column!) */
    assert(snap.lane[0].mpc_col == 1 && snap.lane[0].length == 16);
    assert(strcmp(snap.lane[0].track_name, "Drums") == 0 && strcmp(snap.lane[0].track_type, "drum") == 0);
    assert(snap.lane[0].step[0].count == 2 && snap.lane[0].step[0].voice[0].note == 36 &&
           snap.lane[0].step[0].voice[1].note == 42 && snap.lane[0].step[0].voice[1].prob == 80);
    assert(snap.lane[0].step[4].count == 1 && snap.lane[0].step[4].voice[0].note == 38 &&
           snap.lane[0].step[4].voice[0].timing == 10);
    /* Lane 1 = MPC col 2 ("Jura", 32 steps) — NOT pushed right by col 1's chord! */
    assert(snap.lane[1].mpc_col == 2 && snap.lane[1].length == 32);
    assert(strcmp(snap.lane[1].track_name, "Jura") == 0);
    assert(snap.lane[1].step[2].count == 1 && snap.lane[1].step[2].voice[0].note == 48 &&
           snap.lane[1].step[2].voice[0].gate == 200);

    /* 3. Verify cheap single-counter caching: waiting 450 ms (>2 polls) does NOT re-call LIST! */
    unsigned calls_before = atomic_load(&ms.list_calls);
    wait_ms(450);
    assert(atomic_load(&ms.list_calls) == calls_before);

    /* 4. Switch to Pattern 2 -> Row 1 (Clip Matrix Row 1) */
    tb_mpc_ext_set_row(&client, 1);
    ok = 0;
    for (int i = 0; i < 30; ++i) {
        if (tb_mpc_ext_snapshot(&client, &snap) && snap.row == 1 && snap.lane[0].length == 12) {
            ok = 1;
            break;
        }
        wait_ms(25);
    }
    assert(ok);
    assert(snap.lane[0].mpc_col == 1 && snap.lane[0].step[0].count == 1 &&
           snap.lane[0].step[0].voice[0].note == 60 && snap.lane[0].has_clip == 1);
    assert(snap.lane[1].mpc_col == 2 && snap.lane[1].has_clip == 0);

    /* 4b. Queue multi-note REPLACE + CLEAR + SET_LEN -> wakes background thread immediately */
    TbMpcRawNote chord[2] = {
        { .tick = 0, .length = 240, .note = 60, .vel = 110, .prob = 100 },
        { .tick = 0, .length = 240, .note = 64, .vel = 105, .prob = 100 }
    };
    assert(tb_mpc_ext_queue_replace(&client, 1, 1, 1, -1, 0, 120, 2, chord) == 1);
    assert(tb_mpc_ext_queue_clear(&client, 1, 1, 1) == 1);
    assert(tb_mpc_ext_queue_set_len(&client, 1, 0, 1, 1920) == 1);
    TbMpcRawNote clip_notes[3] = {
        { .tick = 0,   .length = 240, .note = 67, .vel = 100, .prob = 100 },
        { .tick = 480, .length = 240, .note = 71, .vel = 100, .prob = 100 },
        { .tick = 960, .length = 240, .note = 74, .vel = 100, .prob = 100 }
    };
    assert(tb_mpc_ext_queue_replace_clip(&client, 2, 0, 1, 0, 15360, clip_notes, 3) == 1);
    ok = 0;
    for (int i = 0; i < 30; ++i) {
        if (atomic_load(&ms.replace_calls) == 2 && atomic_load(&ms.replace_notes) == 5 &&
            atomic_load(&ms.clear_calls) == 1 && atomic_load(&ms.set_len_calls) == 1 &&
            atomic_load(&ms.last_set_len) == 1920) {
            ok = 1;
            break;
        }
        wait_ms(10);
    }
    assert(ok);

    /* 5. Disconnect -> falls back cleanly */
    atomic_store(&ms.stop, 1);
    shutdown(ms.listen_fd, SHUT_RDWR);
    close(ms.listen_fd);
    unlink(ms.path);
    pthread_join(sth, NULL);

    ok = 0;
    for (int i = 0; i < 40; ++i) {
        if (!tb_mpc_ext_active(&client)) { ok = 1; break; }
        wait_ms(25);
    }
    assert(ok);
    tb_mpc_ext_close(&client);
}

typedef struct {
    int listen_fd;
    atomic_int stop;
    atomic_uint rev;
    atomic_uint phase;
    char path[96];
} DynMockServer;

static void *dyn_mock_server_main(void *arg) {
    DynMockServer *ms = arg;
    while (!atomic_load(&ms->stop)) {
        struct pollfd pfd = { .fd = ms->listen_fd, .events = POLLIN };
        if (poll(&pfd, 1, 50) <= 0) continue;
        int cfd = accept(ms->listen_fd, NULL, NULL);
        if (cfd < 0) continue;
        struct timeval tv = { 0, 50000 };
        setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        char line[256];
        while (!atomic_load(&ms->stop)) {
            if (read_cmd(cfd, &ms->stop, line, sizeof line) < 0) break;
            unsigned ph = atomic_load(&ms->phase);
            if (!strcmp(line, "HELLO")) {
                char resp[256];
                snprintf(resp, sizeof resp,
                    "OK proto=2 fw=3.10.1.12 caps=native_clips_rw,tracks,epoch,set_len epoch=3 rev=%u project=\"Live Set\" ready=1 cols=%u rows=9 sel_col=1 sel_row=0 seq_mode=1\n",
                    atomic_load(&ms->rev), ph == 2 ? 11u : (ph == 3 ? 2u : 4u));
                send_str(cfd, resp);
            } else if (!strcmp(line, "TRACKS")) {
                if (ph == 0) {
                    send_str(cfd,
                        "TRACK col=0 type=plugin name=\"Plugin 001\" plugin=\"TrackBoy\"\n"
                        "TRACK col=1 type=drum name=\"Drums\" plugin=\"\"\n"
                        "TRACK col=2 type=keygroup name=\"Bass\" plugin=\"\"\n"
                        "TRACK col=3 type=midi name=\"Digi\" plugin=\"\"\n"
                        "END count=4\n");
                } else if (ph == 1) {
                    /* Rename col=2 Bass -> SubBass */
                    send_str(cfd,
                        "TRACK col=0 type=plugin name=\"Plugin 001\" plugin=\"TrackBoy\"\n"
                        "TRACK col=1 type=drum name=\"Drums\" plugin=\"\"\n"
                        "TRACK col=2 type=keygroup name=\"SubBass\" plugin=\"\"\n"
                        "TRACK col=3 type=midi name=\"Digi\" plugin=\"\"\n"
                        "END count=4\n");
                } else if (ph == 2) {
                    /* Expand to 10 real tracks (>8 columns -> 2 pages!) */
                    send_str(cfd,
                        "TRACK col=0 type=plugin name=\"Plugin 001\" plugin=\"TrackBoy\"\n"
                        "TRACK col=1 type=drum name=\"Drums\" plugin=\"\"\n"
                        "TRACK col=2 type=keygroup name=\"SubBass\" plugin=\"\"\n"
                        "TRACK col=3 type=midi name=\"Digi\" plugin=\"\"\n"
                        "TRACK col=4 type=plugin name=\"Plugin 002\" plugin=\"Jura\"\n"
                        "TRACK col=5 type=drum name=\"Perc\" plugin=\"\"\n"
                        "TRACK col=6 type=keygroup name=\"Keys\" plugin=\"\"\n"
                        "TRACK col=7 type=midi name=\"Peak\" plugin=\"\"\n"
                        "TRACK col=8 type=cv name=\"Modular\" plugin=\"\"\n"
                        "TRACK col=9 type=plugin name=\"Plugin 003\" plugin=\"Hype\"\n"
                        "TRACK col=10 type=drum name=\"Breaks\" plugin=\"\"\n"
                        "END count=11\n");
                } else {
                    /* Remove down to 1 real track */
                    send_str(cfd,
                        "TRACK col=0 type=plugin name=\"Plugin 001\" plugin=\"TrackBoy\"\n"
                        "TRACK col=1 type=drum name=\"Drums\" plugin=\"\"\n"
                        "END count=2\n");
                }
            } else if (!strcmp(line, "LIST")) {
                if (ph == 2) {
                    send_str(cfd,
                        "CLIP col=1 row=0 state=4 notes=5 len=3840 sel=1\n"
                        "CLIP col=10 row=0 state=4 notes=1 len=3840 sel=0\n"
                        "END count=2\n");
                } else {
                    send_str(cfd,
                        "CLIP col=1 row=0 state=4 notes=5 len=3840 sel=1\n"
                        "END count=1\n");
                }
            } else if (!strcmp(line, "READ 1 0")) {
                /* 5 simultaneous notes at tick 0 -> 4 packed + 1 overflow! */
                send_str(cfd,
                    "NOTE tick=0 note=36 vel=120 len=240 prob=100\n"
                    "NOTE tick=0 note=38 vel=110 len=240 prob=100\n"
                    "NOTE tick=0 note=42 vel=100 len=240 prob=100\n"
                    "NOTE tick=0 note=46 vel=95 len=240 prob=100\n"
                    "NOTE tick=0 note=49 vel=90 len=240 prob=100\n"
                    "END count=5\n");
            } else if (!strcmp(line, "READ 10 0")) {
                send_str(cfd,
                    "NOTE tick=0 note=60 vel=100 len=240 prob=100\n"
                    "END count=1\n");
            } else {
                send_str(cfd, "END count=0\n");
            }
        }
        close(cfd);
    }
    return NULL;
}

static void test_dynamic_tracks_add_rename_remove_and_overflow(void) {
    DynMockServer ms;
    memset(&ms, 0, sizeof ms);
    atomic_store(&ms.rev, 1u);
    atomic_store(&ms.phase, 0u);
    snprintf(ms.path, sizeof ms.path, "/tmp/tb-mpc-ext-dyn-%ld.sock", (long)getpid());
    unlink(ms.path);
    ms.listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(ms.listen_fd >= 0);
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof addr.sun_path, "%s", ms.path);
    assert(bind(ms.listen_fd, (struct sockaddr *)&addr, sizeof addr) == 0);
    assert(listen(ms.listen_fd, 4) == 0);

    pthread_t sth;
    assert(pthread_create(&sth, NULL, dyn_mock_server_main, &ms) == 0);
    setenv("TB_MPC_EXT_SOCK", ms.path, 1);

    TbMpcExt client;
    tb_mpc_ext_init(&client);

    TbMpcExtSnap snap;
    int ok = 0;
    for (int i = 0; i < 40; ++i) {
        if (tb_mpc_ext_snapshot(&client, &snap) && snap.lane_count == 3) { ok = 1; break; }
        wait_ms(25);
    }
    assert(ok);
    assert(strcmp(snap.project_name, "Live Set") == 0);
    assert(strcmp(snap.lane[0].track_name, "Drums") == 0 && strcmp(snap.lane[0].track_type, "drum") == 0);
    assert(strcmp(snap.lane[1].track_name, "Bass") == 0 && strcmp(snap.lane[1].track_type, "keygroup") == 0);
    assert(strcmp(snap.lane[2].track_name, "Digi") == 0 && strcmp(snap.lane[2].track_type, "midi") == 0);
    /* 5-note step overflow flagged without silent drop */
    assert(snap.lane[0].step[0].count == 4 && snap.lane[0].step[0].overflow == 1);
    assert(snap.lane[0].overflow == 1 && snap.total_overflow == 1);

    /* Phase 1: Rename col=2 -> updates within one poll */
    atomic_store(&ms.phase, 1u);
    atomic_store(&ms.rev, 2u);
    ok = 0;
    for (int i = 0; i < 40; ++i) {
        if (tb_mpc_ext_snapshot(&client, &snap) && snap.rev == 2u &&
            strcmp(snap.lane[1].track_name, "SubBass") == 0) { ok = 1; break; }
        wait_ms(25);
    }
    assert(ok);

    /* Phase 2: Add tracks up to 10 dynamic columns (>8 -> second page) */
    atomic_store(&ms.phase, 2u);
    atomic_store(&ms.rev, 3u);
    ok = 0;
    for (int i = 0; i < 40; ++i) {
        if (tb_mpc_ext_snapshot(&client, &snap) && snap.rev == 3u && snap.lane_count == 10) { ok = 1; break; }
        wait_ms(25);
    }
    assert(ok);
    assert(strcmp(snap.lane[7].track_name, "Modular") == 0 && strcmp(snap.lane[7].track_type, "cv") == 0);
    assert(strcmp(snap.lane[9].track_name, "Breaks") == 0 && snap.lane[9].mpc_col == 10);
    assert(snap.lane[9].step[0].count == 1 && snap.lane[9].step[0].voice[0].note == 60);

    /* Phase 3: Remove tracks back down to 1 */
    atomic_store(&ms.phase, 3u);
    atomic_store(&ms.rev, 4u);
    ok = 0;
    for (int i = 0; i < 40; ++i) {
        if (tb_mpc_ext_snapshot(&client, &snap) && snap.rev == 4u && snap.lane_count == 1) { ok = 1; break; }
        wait_ms(25);
    }
    assert(ok);
    assert(strcmp(snap.lane[0].track_name, "Drums") == 0 && !snap.lane[1].valid);

    tb_mpc_ext_close(&client);
    atomic_store(&ms.stop, 1);
    shutdown(ms.listen_fd, SHUT_RDWR);
    close(ms.listen_fd);
    unlink(ms.path);
    pthread_join(sth, NULL);
}

static void fill_cell(TbMpcLane *l, int step, const int *notes, int n) {
    TbMpcCell *mc = &l->step[step];
    memset(mc, 0, sizeof *mc);
    for (int k = 0; k < TB_MPC_EXT_MAX_VOICES; ++k) mc->voice[k].note = -1;
    for (int k = 0; k < n; ++k) { mc->voice[k].note = (int16_t)notes[k]; mc->voice[k].velocity = 90; mc->voice[k].gate = 50; }
    mc->count = (uint8_t)n;
}

static void test_euclid_overwrite_and_layer(void) {
    /* 4 pulses over 16 steps land on 0, 4, 8, 12. */
    TbMpcLane lane; memset(&lane, 0, sizeof lane);
    const int bd[] = {36}, chord[] = {48, 52, 55}, full[] = {40, 41, 42, 43};
    for (int i = 0; i < TB_MPC_EXT_MAX_STEPS; ++i) fill_cell(&lane, i, NULL, 0);
    fill_cell(&lane, 1, bd, 1);        /* off-pulse note */
    fill_cell(&lane, 4, chord, 3);     /* pulse step with one free voice */
    fill_cell(&lane, 8, full, 4);      /* pulse step with all four voices taken */
    fill_cell(&lane, 12, bd, 1);       /* pulse step that already holds the pulse note */
    TbMpcLane base = lane;

    /* Layer mode: keeps everything, adds into free voices, skips and counts the full step. */
    unsigned added = 99;
    unsigned skipped = tb_mpc_euclid_fill(&lane, 16, 4, 0, 36, 100, 80, 1, &added);
    assert(skipped == 1 && added == 2); /* steps 0 and 4 written, 8 skipped, 12 already present */
    assert(lane.step[0].count == 1 && lane.step[0].voice[0].note == 36 && lane.step[0].voice[0].velocity == 100);
    assert(lane.step[1].count == 1 && lane.step[1].voice[0].note == 36);   /* untouched */
    assert(lane.step[4].count == 4 && lane.step[4].voice[0].note == 36 && lane.step[4].voice[1].note == 48 &&
           lane.step[4].voice[3].note == 55);                              /* sorted, chord intact */
    assert(lane.step[8].count == 4 && lane.step[8].voice[0].note == 40);   /* skipped, unchanged */
    assert(lane.step[12].count == 1);
    assert(lane.step[2].count == 0);

    /* Layering twice is idempotent: the pulse note is already present, only the full step skips. */
    skipped = tb_mpc_euclid_fill(&lane, 16, 4, 0, 36, 100, 80, 1, &added);
    assert(skipped == 1 && added == 0);
    /* A different note on the now-full chord step (4 voices) is skipped as well. */
    skipped = tb_mpc_euclid_fill(&lane, 16, 4, 0, 60, 100, 80, 1, &added);
    assert(skipped == 2 && added == 2); /* steps 0 and 12 had room, steps 4 and 8 are full */

    /* Overwrite (the default) wipes the lane and writes one voice per pulse. */
    lane = base;
    skipped = tb_mpc_euclid_fill(&lane, 16, 4, 0, 36, 100, 80, 0, &added);
    assert(skipped == 0 && added == 4);
    for (int i = 0; i < 16; ++i) {
        int on = (i % 4) == 0;
        assert(lane.step[i].count == (on ? 1 : 0));
        if (on) assert(lane.step[i].voice[0].note == 36);
    }
    /* Rotation moves the pulses in both modes. */
    lane = base;
    (void)tb_mpc_euclid_fill(&lane, 16, 4, 2, 60, 100, 80, 0, &added);
    assert(lane.step[2].count == 1 && lane.step[0].count == 0 && lane.step[6].count == 1);
}

static void test_selection_queue_keeps_edits_separate(void) {
    TbMpcExt *c = calloc(1, sizeof *c);
    assert(c);
    c->note_pool = calloc(TB_MPC_EXT_NOTE_POOL, sizeof *c->note_pool);
    assert(c->note_pool);
    assert(!pthread_mutex_init(&c->q_lock, NULL));
    assert(!pthread_cond_init(&c->wake_cond, NULL));
    atomic_init(&c->pending_writes, 0);
    TbMpcRawNote note = { .tick = 0, .length = 240, .note = 60, .vel = 90, .prob = 100 };
    assert(tb_mpc_ext_queue_replace_clip(c, 1, 0, 1, 0, 15360, &note, 1));
    assert(tb_mpc_ext_queue_replace_clip(c, 1, 0, 1, 0, 15360, &note, 1));
    assert(c->q_count == 1 && c->pool_used == 1);
    assert(tb_mpc_ext_queue_replace_region(c, 1, 0, 1, 0, 600, &note, 1));
    assert(tb_mpc_ext_queue_replace_region(c, 1, 0, 1, 720, 1200, &note, 1));
    assert(tb_mpc_ext_queue_replace_clip(c, 1, 0, 1, 0, 15360, &note, 1));
    assert(c->q_count == 4 && c->pool_used == 4 && atomic_load(&c->pending_writes) == 4);
    assert(c->q[1].kind == TB_MPC_OP_REPLACE_REGION && c->q[1].del_t0 == 0);
    assert(c->q[2].kind == TB_MPC_OP_REPLACE_REGION && c->q[2].del_t0 == 720);
    assert(c->q[3].kind == TB_MPC_OP_REPLACE_CLIP);
    free(c->note_pool);
    pthread_cond_destroy(&c->wake_cond);
    pthread_mutex_destroy(&c->q_lock);
    free(c);
}

static void test_pack_view_only_boundaries(void) {
    TbMpcLane lane;
    int64_t max_ticks = (int64_t)TB_MPC_EXT_MAX_STEPS * 240;

    /* Exact max length + note at last representable tick (max_ticks - 121): editable. */
    TbMpcRawNote ok_note = { .tick = max_ticks - 121, .length = 240, .note = 60, .vel = 100, .prob = 100 };
    tb_mpc_ext_pack_clip(1, 1, 4, max_ticks, &ok_note, 1, &lane);
    assert(lane.view_only == 0);
    assert(lane.length == TB_MPC_EXT_MAX_STEPS);
    assert(lane.step[TB_MPC_EXT_MAX_STEPS - 1].count == 1);

    /* Clip longer than max_steps -> view_only LEN. */
    tb_mpc_ext_pack_clip(1, 1, 4, max_ticks + 240, &ok_note, 1, &lane);
    assert((lane.view_only & TB_MPC_VIEW_ONLY_LEN) != 0);
    assert(lane.length == TB_MPC_EXT_MAX_STEPS);

    /* Exact max length, but note at max_ticks - 120 rounds to step == max_steps -> view_only LEN. */
    TbMpcRawNote edge_note = { .tick = max_ticks - 120, .length = 240, .note = 64, .vel = 90, .prob = 100 };
    tb_mpc_ext_pack_clip(1, 1, 4, max_ticks, &edge_note, 1, &lane);
    assert((lane.view_only & TB_MPC_VIEW_ONLY_LEN) != 0);
}

static void test_replace_chunk_split(void) {
    MockServer ms;
    memset(&ms, 0, sizeof ms);
    atomic_store(&ms.rev, 1u);
    snprintf(ms.path, sizeof ms.path, "/tmp/tb_mpc_ext_chunk_%d.sock", (int)getpid());
    unlink(ms.path);
    ms.listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    assert(ms.listen_fd >= 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    snprintf(sa.sun_path, sizeof sa.sun_path, "%s", ms.path);
    assert(bind(ms.listen_fd, (struct sockaddr *)&sa, sizeof sa) == 0);
    assert(listen(ms.listen_fd, 4) == 0);
    struct timeval tv = { 0, 50000 };
    setsockopt(ms.listen_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

    pthread_t srv;
    assert(pthread_create(&srv, NULL, mock_server_main, &ms) == 0);
    setenv("TB_MPC_EXT_SOCK", ms.path, 1);

    TbMpcExt *c = calloc(1, sizeof *c);
    assert(c);
    tb_mpc_ext_init(c);
    for (int i = 0; i < 60 && !tb_mpc_ext_active(c); ++i) {
        struct timespec ts = { 0, 20000000L };
        nanosleep(&ts, NULL);
    }
    assert(tb_mpc_ext_active(c));

    /* Queue 700 notes (> TB_MPC_EXT_BATCH_LIMIT = 512): must split into 2 REPLACE RPCs. */
    TbMpcRawNote *notes = calloc(700, sizeof *notes);
    assert(notes);
    for (int i = 0; i < 700; ++i) {
        notes[i].tick = (int64_t)(i % 128) * 240;
        notes[i].length = 240;
        notes[i].note = (uint8_t)(36 + (i / 128));
        notes[i].vel = 100;
        notes[i].prob = 100;
    }
    assert(tb_mpc_ext_queue_replace_clip(c, 1, 0, 7, 0, 128 * 240, notes, 700));
    free(notes);
    for (int i = 0; i < 100 && atomic_load(&ms.replace_calls) < 2u; ++i) {
        struct timespec ts = { 0, 20000000L };
        nanosleep(&ts, NULL);
    }
    assert(atomic_load(&ms.replace_calls) == 2u);
    assert(atomic_load(&ms.replace_notes) == 700u);

    tb_mpc_ext_close(c);
    free(c);
    atomic_store(&ms.stop, 1);
    shutdown(ms.listen_fd, SHUT_RDWR);
    close(ms.listen_fd);
    pthread_join(srv, NULL);
    unlink(ms.path);
    unsetenv("TB_MPC_EXT_SOCK");
}

int main(void) {
    test_pack_chords_and_microtiming();
    test_pack_view_only_boundaries();
    test_euclid_overwrite_and_layer();
    test_selection_queue_keeps_edits_separate();
    test_v2_pinned_columns_chords_and_set_len();
    test_dynamic_tracks_add_rename_remove_and_overflow();
    test_replace_chunk_split();
    puts("MPC ext client mirror tests passed");
    return 0;
}
