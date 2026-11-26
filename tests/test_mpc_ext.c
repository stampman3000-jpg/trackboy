#define _POSIX_C_SOURCE 200809L
#include "mpc_ext_client.h"

#include <assert.h>
#include <errno.h>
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
    };
    TbMpcLane lane;
    tb_mpc_ext_pack_clip(1, 1, 4, 7680, notes, 7, &lane); /* 32 steps */
    assert(lane.valid && lane.mpc_col == 1 && lane.length == 32 && lane.overflow == 1);
    assert(lane.step[0].count == 4);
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

int main(void) {
    test_pack_chords_and_microtiming();
    test_v2_pinned_columns_chords_and_set_len();
    puts("MPC ext client mirror tests passed");
    return 0;
}
