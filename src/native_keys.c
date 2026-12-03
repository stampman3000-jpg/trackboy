#define _GNU_SOURCE
#include "native_keys.h"

#include <ctype.h>
#include <string.h>

#ifdef __linux__
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>
#endif

/* ---- Lock-free SPSC ring buffer ----------------------------------------- */

void tb_nkq_init(TbNativeKeyQueue *q) {
    if (!q) return;
    atomic_store_explicit(&q->head, 0u, memory_order_relaxed);
    atomic_store_explicit(&q->tail, 0u, memory_order_relaxed);
    memset(q->buf, 0, sizeof q->buf);
}

int tb_nkq_push(TbNativeKeyQueue *q, uint16_t code, uint8_t value) {
    if (!q) return 0;
    unsigned head = atomic_load_explicit(&q->head, memory_order_relaxed);
    unsigned next = (head + 1u) & (TB_NATIVE_KEY_QUEUE_CAP - 1u);
    unsigned tail = atomic_load_explicit(&q->tail, memory_order_acquire);
    if (next == tail) return 0; /* full: drop without blocking */
    q->buf[head].code = code;
    q->buf[head].value = value;
    q->buf[head].pad = 0;
    atomic_store_explicit(&q->head, next, memory_order_release);
    return 1;
}

int tb_nkq_pop(TbNativeKeyQueue *q, TbNativeKeyEvent *out) {
    if (!q || !out) return 0;
    unsigned tail = atomic_load_explicit(&q->tail, memory_order_relaxed);
    unsigned head = atomic_load_explicit(&q->head, memory_order_acquire);
    if (tail == head) return 0;
    *out = q->buf[tail];
    unsigned next = (tail + 1u) & (TB_NATIVE_KEY_QUEUE_CAP - 1u);
    atomic_store_explicit(&q->tail, next, memory_order_release);
    return 1;
}

/* ---- Key mapper (100% parity with v1.0.1 mac_keyboard + Space PLAY_TOGGLE) ---- */

enum {
    MOD_LSHIFT = 1u << 0,
    MOD_RSHIFT = 1u << 1,
    MOD_LCTRL  = 1u << 2,
    MOD_RCTRL  = 1u << 3,
    MOD_LALT   = 1u << 4,
    MOD_RALT   = 1u << 5,
    MOD_LMETA  = 1u << 6,
    MOD_RMETA  = 1u << 7,
};

static const uint16_t PIANO_KEYS[] = {
    TB_EVKEY_A, TB_EVKEY_W, TB_EVKEY_S, TB_EVKEY_E, TB_EVKEY_D,
    TB_EVKEY_F, TB_EVKEY_T, TB_EVKEY_G, TB_EVKEY_Y, TB_EVKEY_H,
    TB_EVKEY_U, TB_EVKEY_J, TB_EVKEY_K, TB_EVKEY_O, TB_EVKEY_L
};

static uint8_t mod_bit_for_code(uint16_t code) {
    switch (code) {
        case TB_EVKEY_LEFTSHIFT:  return MOD_LSHIFT;
        case TB_EVKEY_RIGHTSHIFT: return MOD_RSHIFT;
        case TB_EVKEY_LEFTCTRL:   return MOD_LCTRL;
        case TB_EVKEY_RIGHTCTRL:  return MOD_RCTRL;
        case TB_EVKEY_LEFTALT:    return MOD_LALT;
        case TB_EVKEY_RIGHTALT:   return MOD_RALT;
        case TB_EVKEY_LEFTMETA:   return MOD_LMETA;
        case TB_EVKEY_RIGHTMETA:  return MOD_RMETA;
        default:                  return 0;
    }
}

static void sync_modifier_state(TbNativeKeyMapper *m, int focused,
                                const TbNativeKeySink *sink, void *ctx) {
    int shift = (m->mod_mask & (MOD_LSHIFT | MOD_RSHIFT)) != 0;
    int ctrl_or_meta = (m->mod_mask & (MOD_LCTRL | MOD_RCTRL | MOD_LMETA | MOD_RMETA)) != 0;
    int alt = (m->mod_mask & (MOD_LALT | MOD_RALT)) != 0;

    int want_shift = focused && shift && !ctrl_or_meta && !alt;
    if (want_shift && !m->shift_sent) {
        if (sink && sink->on_command) sink->on_command(ctx, TB_REMOTE_SHIFT_DOWN);
        m->shift_sent = 1;
    } else if (!want_shift && m->shift_sent) {
        if (sink && sink->on_command) sink->on_command(ctx, TB_REMOTE_SHIFT_UP);
        m->shift_sent = 0;
    }

    int want_toggle = focused && ctrl_or_meta && !shift && !alt;
    if (want_toggle && !m->toggle_sent) {
        if (sink && sink->on_command) sink->on_command(ctx, TB_REMOTE_TOGGLE_DOWN);
        m->toggle_sent = 1;
    } else if (!want_toggle && m->toggle_sent) {
        if (sink && sink->on_command) sink->on_command(ctx, TB_REMOTE_TOGGLE_UP);
        m->toggle_sent = 0;
    }
}

void tb_nk_mapper_init(TbNativeKeyMapper *m) {
    if (!m) return;
    memset(m, 0, sizeof *m);
    m->base = 60; /* C3 in MPC naming */
}

void tb_nk_mapper_release(TbNativeKeyMapper *m, const TbNativeKeySink *sink, void *ctx) {
    if (!m) return;
    for (unsigned i = 0; i < 256u; ++i) {
        if (m->held[i]) {
            uint8_t note = (uint8_t)(m->held[i] - 1u);
            m->held[i] = 0;
            if (sink && sink->on_note) sink->on_note(ctx, 0, note, 0);
        }
    }
    if (m->shift_sent) {
        m->shift_sent = 0;
        if (sink && sink->on_command) sink->on_command(ctx, TB_REMOTE_SHIFT_UP);
    }
    if (m->toggle_sent) {
        m->toggle_sent = 0;
        if (sink && sink->on_command) sink->on_command(ctx, TB_REMOTE_TOGGLE_UP);
    }
}

void tb_nk_mapper_event(TbNativeKeyMapper *m, uint16_t code, uint8_t value,
                        int focused, const TbNativeKeySink *sink, void *ctx) {
    if (!m) return;
    int down = (value != 0);
    int repeated = (value == 2);

    uint8_t bit = mod_bit_for_code(code);
    if (bit) {
        if (down) m->mod_mask |= bit;
        else m->mod_mask &= (uint8_t)~bit;
        sync_modifier_state(m, focused, sink, ctx);
        return;
    }

    /* Always process key releases for held notes even after focus changes. */
    if (!down) {
        if (code < 256u && m->held[code]) {
            uint8_t note = (uint8_t)(m->held[code] - 1u);
            m->held[code] = 0;
            if (sink && sink->on_note) sink->on_note(ctx, 0, note, 0);
        }
        return;
    }

    if (!focused) return;

    int shift = (m->mod_mask & (MOD_LSHIFT | MOD_RSHIFT)) != 0;
    int ctrl_or_meta = (m->mod_mask & (MOD_LCTRL | MOD_RCTRL | MOD_LMETA | MOD_RMETA)) != 0;
    int alt = (m->mod_mask & (MOD_LALT | MOD_RALT)) != 0;

    /* Ctrl (PC) or Meta/Cmd (Apple USB) editing shortcuts, matching v1.0.1 Mac helper. */
    if (ctrl_or_meta && !alt) {
        if (!repeated && sink && sink->on_command) {
            if (code == TB_EVKEY_Z) {
                sink->on_command(ctx, shift ? TB_REMOTE_REDO : TB_REMOTE_UNDO);
            } else if (!shift && code == TB_EVKEY_C) {
                sink->on_command(ctx, TB_REMOTE_COPY);
            } else if (!shift && code == TB_EVKEY_V) {
                sink->on_command(ctx, TB_REMOTE_PASTE);
            } else if (!shift && code == TB_EVKEY_X) {
                sink->on_command(ctx, TB_REMOTE_CUT);
            } else if (!shift && code == TB_EVKEY_A) {
                sink->on_command(ctx, TB_REMOTE_SELECT_ALL);
            }
        }
        return;
    }

    /* Alt/Option + Up/Down: transpose pitch ±1 semitone (auto-repeat allowed). */
    if (alt) {
        if (!shift && !ctrl_or_meta && sink && sink->on_command) {
            if (code == TB_EVKEY_UP) sink->on_command(ctx, TB_REMOTE_TRANSPOSE_UP);
            else if (code == TB_EVKEY_DOWN) sink->on_command(ctx, TB_REMOTE_TRANSPOSE_DOWN);
        }
        return;
    }

    /* Keep Shift state synced before navigation so Shift+Up/Down extends range. */
    sync_modifier_state(m, focused, sink, ctx);

    /* Navigation arrows (allow auto-repeat). */
    int nav = code == TB_EVKEY_LEFT  ? TB_REMOTE_LEFT  :
              code == TB_EVKEY_RIGHT ? TB_REMOTE_RIGHT :
              code == TB_EVKEY_UP    ? TB_REMOTE_UP    :
              code == TB_EVKEY_DOWN  ? TB_REMOTE_DOWN  : 0;
    if (nav) {
        if (sink && sink->on_command) sink->on_command(ctx, nav);
        return;
    }

    /* Discrete actions (no auto-repeat). */
    int action = (code == TB_EVKEY_BACKSPACE || code == TB_EVKEY_DELETE) ? TB_REMOTE_CLEAR :
                 (code == TB_EVKEY_ENTER || code == TB_EVKEY_KPENTER)    ? TB_REMOTE_OPEN_STEP :
                 (code == TB_EVKEY_ESC)                                  ? TB_REMOTE_CLOSE_POPUP :
                 (code == TB_EVKEY_SPACE)                                ? TB_REMOTE_PLAY_TOGGLE : 0;
    if (action) {
        if (!repeated && sink && sink->on_command) sink->on_command(ctx, action);
        return;
    }

    /* Octave down / up (Z / X). */
    if (code == TB_EVKEY_Z || code == TB_EVKEY_X) {
        if (!repeated) {
            m->base += (code == TB_EVKEY_Z) ? -12 : 12;
            if (m->base < 0) m->base = 0;
            if (m->base > 120) m->base = 120;
        }
        return;
    }

    /* Piano keys (no auto-repeat, no double-trigger while held). */
    if (repeated || code >= 256u || m->held[code]) return;
    for (unsigned i = 0; i < (unsigned)(sizeof PIANO_KEYS / sizeof PIANO_KEYS[0]); ++i) {
        if (code == PIANO_KEYS[i]) {
            int note = m->base + (int)i;
            if (note >= 0 && note <= 127) {
                m->held[code] = (uint8_t)(note + 1);
                if (sink && sink->on_note) sink->on_note(ctx, 1, (uint8_t)note, 100);
            }
            return;
        }
    }
}

/* ---- Focus gate --------------------------------------------------------- */

static int str_contains_ci(const char *hay, const char *needle) {
    if (!hay || !needle || !*needle) return 0;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            ++i;
        }
        if (i == nlen) return 1;
    }
    return 0;
}

static int plugin_is_trackboy(const char *plugin) {
    return str_contains_ci(plugin, "trackboy") || str_contains_ci(plugin, "trackerboy");
}

void tb_focus_gate_init(TbFocusGate *g) {
    if (!g) return;
    memset(g, 0, sizeof *g);
}

void tb_focus_gate_record_poll(TbFocusGate *g, uint64_t now_ms) {
    if (!g || now_ms == 0) return;
    g->last_poll_ms = now_ms;
}

int tb_focus_gate_eval(TbFocusGate *g, uint64_t now_ms, int is_active_instance,
                       const TbMpcFocus *bridge_focus) {
    if (!g || now_ms == 0 || !is_active_instance) {
        if (g) g->focused = 0;
        return 0;
    }

    int poll_fresh_standalone = (g->last_poll_ms > 0 && now_ms >= g->last_poll_ms &&
                                 (now_ms - g->last_poll_ms) <= TB_NATIVE_POLL_TTL_MS);

    int bridge_usable = (bridge_focus != NULL && bridge_focus->valid &&
                         bridge_focus->ts_ms > 0 && now_ms >= bridge_focus->ts_ms &&
                         (now_ms - bridge_focus->ts_ms) <= TB_NATIVE_FOCUS_STALE_MS);

    if (bridge_usable) {
        /* Exact host focus from Clip Bridge FOCUS: must be in Program/Plugin Edit
         * (0x2081), with zero modal dialogs/text overlays, on a TrackBoy track. */
        int ok = (bridge_focus->mode == TB_MPC_MODE_PROGRAM_EDIT &&
                  bridge_focus->modal == 0 &&
                  plugin_is_trackboy(bridge_focus->plugin));
        g->focused = ok ? 1 : 0;
        return g->focused;
    }

    /* Standalone fallback (no Clip Bridge or bridge without 'focus' cap):
     * rely on per-instance effGetParamDisplay heartbeat. */
    g->focused = poll_fresh_standalone ? 1 : 0;
    return g->focused;
}

/* ---- Shared process-wide /dev/input reader singleton -------------------- */

static _Atomic(TbNativeKeysClient *) g_active_client = NULL;

#ifdef __linux__

#define TB_NK_MAX_DEVS 16

typedef struct {
    int  fd;
    char path[64];
} EvDevSlot;

static pthread_mutex_t g_reader_mu = PTHREAD_MUTEX_INITIALIZER;
static int             g_reader_refs = 0;
static atomic_int      g_reader_running = 0;
static pthread_t       g_reader_thread;
static int             g_reader_started = 0;

static int test_bit(const uint8_t *bits, unsigned bit) {
    return (bits[bit / 8u] & (1u << (bit % 8u))) != 0;
}

/* Identify real keyboards (USB or Bluetooth HID) by capability bits.
 * Rejects touchscreens, gpio-keys (power button), and media-key-only interfaces. */
static int fd_is_keyboard(int fd) {
    uint8_t ev_bits[(EV_MAX + 7) / 8];
    uint8_t key_bits[(KEY_MAX + 7) / 8];
    memset(ev_bits, 0, sizeof ev_bits);
    memset(key_bits, 0, sizeof key_bits);

    if (ioctl(fd, EVIOCGBIT(0, sizeof ev_bits), ev_bits) < 0) return 0;
    if (!test_bit(ev_bits, EV_KEY)) return 0;
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof key_bits), key_bits) < 0) return 0;

    static const unsigned req[] = {
        KEY_A, KEY_Z, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_ENTER, KEY_ESC
    };
    for (unsigned i = 0; i < (unsigned)(sizeof req / sizeof req[0]); ++i) {
        if (!test_bit(key_bits, req[i])) return 0;
    }
    return 1;
}

static void close_slot(EvDevSlot *slot) {
    if (slot->fd >= 0) {
        close(slot->fd);
        slot->fd = -1;
        slot->path[0] = '\0';
    }
}

static void scan_input_devices(EvDevSlot slots[TB_NK_MAX_DEVS]) {
    DIR *dir = opendir("/dev/input");
    if (!dir) return;

    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (strncmp(de->d_name, "event", 5) != 0) continue;
        if (strlen(de->d_name) > 52u) continue;
        char path[64];
        snprintf(path, sizeof path, "/dev/input/%.52s", de->d_name);

        int already = 0;
        for (int i = 0; i < TB_NK_MAX_DEVS; ++i) {
            if (slots[i].fd >= 0 && strcmp(slots[i].path, path) == 0) {
                already = 1;
                break;
            }
        }
        if (already) continue;

        /* Always O_RDONLY | O_NONBLOCK | O_CLOEXEC, NEVER EVIOCGRAB. */
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        if (!fd_is_keyboard(fd)) {
            close(fd);
            continue;
        }
        int placed = 0;
        for (int i = 0; i < TB_NK_MAX_DEVS; ++i) {
            if (slots[i].fd < 0) {
                slots[i].fd = fd;
                snprintf(slots[i].path, sizeof slots[i].path, "%s", path);
                placed = 1;
                break;
            }
        }
        if (!placed) close(fd);
    }
    closedir(dir);
}

static uint64_t reader_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void *evdev_reader_main(void *arg) {
    (void)arg;
    EvDevSlot slots[TB_NK_MAX_DEVS];
    for (int i = 0; i < TB_NK_MAX_DEVS; ++i) {
        slots[i].fd = -1;
        slots[i].path[0] = '\0';
    }

    int inot_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (inot_fd >= 0) {
        if (inotify_add_watch(inot_fd, "/dev/input", IN_CREATE | IN_ATTRIB | IN_DELETE) < 0) {
            close(inot_fd);
            inot_fd = -1;
        }
    }

    scan_input_devices(slots);
    uint64_t last_scan_ms = reader_monotonic_ms();

    while (atomic_load_explicit(&g_reader_running, memory_order_acquire)) {
        struct pollfd pfds[TB_NK_MAX_DEVS + 1];
        int slot_for_pfd[TB_NK_MAX_DEVS + 1];
        int nfds = 0;

        if (inot_fd >= 0) {
            pfds[nfds].fd = inot_fd;
            pfds[nfds].events = POLLIN;
            pfds[nfds].revents = 0;
            slot_for_pfd[nfds] = -1;
            nfds++;
        }
        for (int i = 0; i < TB_NK_MAX_DEVS; ++i) {
            if (slots[i].fd >= 0) {
                pfds[nfds].fd = slots[i].fd;
                pfds[nfds].events = POLLIN;
                pfds[nfds].revents = 0;
                slot_for_pfd[nfds] = i;
                nfds++;
            }
        }

        int rc = poll(pfds, (nfds_t)nfds, 250);
        int need_rescan = 0;
        if (rc > 0) {
            for (int k = 0; k < nfds; ++k) {
                if (pfds[k].revents == 0) continue;
                int si = slot_for_pfd[k];
                if (si < 0) {
                    char ibuf[512];
                    while (read(inot_fd, ibuf, sizeof ibuf) > 0) {}
                    need_rescan = 1;
                    continue;
                }
                if (pfds[k].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                    close_slot(&slots[si]);
                    continue;
                }
                if (pfds[k].revents & POLLIN) {
                    struct input_event ev[16];
                    ssize_t n;
                    while ((n = read(slots[si].fd, ev, sizeof ev)) > 0) {
                        size_t count = (size_t)n / sizeof ev[0];
                        TbNativeKeysClient *dst = atomic_load_explicit(&g_active_client, memory_order_acquire);
                        for (size_t e = 0; e < count; ++e) {
                            if (ev[e].type == EV_KEY && ev[e].value >= 0 && ev[e].value <= 2 && dst) {
                                (void)tb_nkq_push(&dst->queue, ev[e].code, (uint8_t)ev[e].value);
                            }
                        }
                    }
                    if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                        close_slot(&slots[si]);
                    }
                }
            }
        }

        uint64_t now = reader_monotonic_ms();
        if (need_rescan || (now > 0 && now - last_scan_ms >= 2000u)) {
            scan_input_devices(slots);
            last_scan_ms = now;
        }
    }

    for (int i = 0; i < TB_NK_MAX_DEVS; ++i) close_slot(&slots[i]);
    if (inot_fd >= 0) close(inot_fd);
    return NULL;
}

#endif /* __linux__ */

void tb_native_keys_attach(TbNativeKeysClient *client) {
    if (!client) return;
    tb_nkq_init(&client->queue);
    tb_nk_mapper_init(&client->mapper);
    tb_focus_gate_init(&client->gate);
    atomic_store_explicit(&client->last_poll_ms, 0u, memory_order_relaxed);
    client->registered = 1;

    TbNativeKeysClient *expected = NULL;
    (void)atomic_compare_exchange_strong_explicit(
        &g_active_client, &expected, client,
        memory_order_acq_rel, memory_order_relaxed);

#ifdef __linux__
    pthread_mutex_lock(&g_reader_mu);
    g_reader_refs++;
    if (g_reader_refs == 1 && !g_reader_started) {
        atomic_store_explicit(&g_reader_running, 1, memory_order_release);
        pthread_attr_t attr;
        if (pthread_attr_init(&attr) == 0) {
            (void)pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
            (void)pthread_attr_setschedpolicy(&attr, SCHED_OTHER);
            if (pthread_create(&g_reader_thread, &attr, evdev_reader_main, NULL) == 0) {
                g_reader_started = 1;
            }
            pthread_attr_destroy(&attr);
        } else if (pthread_create(&g_reader_thread, NULL, evdev_reader_main, NULL) == 0) {
            g_reader_started = 1;
        }
    }
    pthread_mutex_unlock(&g_reader_mu);
#endif
}

void tb_native_keys_detach(TbNativeKeysClient *client) {
    if (!client || !client->registered) return;
    client->registered = 0;

    TbNativeKeysClient *expected = client;
    (void)atomic_compare_exchange_strong_explicit(
        &g_active_client, &expected, NULL,
        memory_order_acq_rel, memory_order_relaxed);

#ifdef __linux__
    pthread_t th;
    int join = 0;
    pthread_mutex_lock(&g_reader_mu);
    if (g_reader_refs > 0) g_reader_refs--;
    if (g_reader_refs == 0 && g_reader_started) {
        atomic_store_explicit(&g_reader_running, 0, memory_order_release);
        th = g_reader_thread;
        g_reader_started = 0;
        join = 1;
    }
    pthread_mutex_unlock(&g_reader_mu);
    if (join) pthread_join(th, NULL);
#endif
}

void tb_native_keys_mark_display_poll(TbNativeKeysClient *client, uint64_t now_ms) {
    if (!client || !client->registered || now_ms == 0) return;
    atomic_store_explicit(&client->last_poll_ms, now_ms, memory_order_release);
    atomic_store_explicit(&g_active_client, client, memory_order_release);
}

int tb_native_keys_is_active_instance(const TbNativeKeysClient *client) {
    if (!client || !client->registered) return 0;
    return atomic_load_explicit(&g_active_client, memory_order_acquire) == client;
}

void tb_native_keys_drain(TbNativeKeysClient *client, uint64_t now_ms,
                          const TbMpcFocus *bridge_focus,
                          const TbNativeKeySink *sink, void *ctx) {
    if (!client || !client->registered) return;

    uint64_t polled = atomic_load_explicit(&client->last_poll_ms, memory_order_acquire);
    if (polled > 0) tb_focus_gate_record_poll(&client->gate, polled);

    int was_focused = client->gate.focused;
    int active_inst = tb_native_keys_is_active_instance(client);
    int focused = tb_focus_gate_eval(&client->gate, now_ms, active_inst, bridge_focus);

    if (was_focused && !focused) {
        tb_nk_mapper_release(&client->mapper, sink, ctx);
    }

    TbNativeKeyEvent ev;
    int budget = 32;
    while (budget-- > 0 && tb_nkq_pop(&client->queue, &ev)) {
        tb_nk_mapper_event(&client->mapper, ev.code, ev.value, focused, sink, ctx);
    }
}
