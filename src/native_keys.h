#ifndef TRACKERBOY_NATIVE_KEYS_H
#define TRACKERBOY_NATIVE_KEYS_H

#include <stdatomic.h>
#include <stdint.h>

#include "mpc_ext_client.h"
#include "remote_keys.h"

/* Standard Linux evdev KEY_* codes (portable constants for host tests too). */
enum {
    TB_EVKEY_ESC        = 1,
    TB_EVKEY_BACKSPACE  = 14,
    TB_EVKEY_W          = 17,
    TB_EVKEY_E          = 18,
    TB_EVKEY_T          = 20,
    TB_EVKEY_Y          = 21,
    TB_EVKEY_U          = 22,
    TB_EVKEY_O          = 24,
    TB_EVKEY_ENTER      = 28,
    TB_EVKEY_LEFTCTRL   = 29,
    TB_EVKEY_A          = 30,
    TB_EVKEY_S          = 31,
    TB_EVKEY_D          = 32,
    TB_EVKEY_F          = 33,
    TB_EVKEY_G          = 34,
    TB_EVKEY_H          = 35,
    TB_EVKEY_J          = 36,
    TB_EVKEY_K          = 37,
    TB_EVKEY_L          = 38,
    TB_EVKEY_LEFTSHIFT  = 42,
    TB_EVKEY_Z          = 44,
    TB_EVKEY_X          = 45,
    TB_EVKEY_C          = 46,
    TB_EVKEY_V          = 47,
    TB_EVKEY_RIGHTSHIFT = 54,
    TB_EVKEY_LEFTALT    = 56,
    TB_EVKEY_SPACE      = 57,
    TB_EVKEY_KPENTER    = 96,
    TB_EVKEY_RIGHTCTRL  = 97,
    TB_EVKEY_RIGHTALT   = 100,
    TB_EVKEY_UP         = 103,
    TB_EVKEY_LEFT       = 105,
    TB_EVKEY_RIGHT      = 106,
    TB_EVKEY_DOWN       = 108,
    TB_EVKEY_DELETE     = 111,
    TB_EVKEY_LEFTMETA   = 125,
    TB_EVKEY_RIGHTMETA  = 126,
};

#define TB_NATIVE_KEY_QUEUE_CAP  64u     /* power of two */
#define TB_NATIVE_POLL_TTL_MS    600u
#define TB_NATIVE_FOCUS_STALE_MS 1500u
#define TB_MPC_MODE_PROGRAM_EDIT 0x2081u /* verified live on MPC OS 3.10.1.12 (0x2080 = Main) */

typedef struct {
    uint16_t code;
    uint8_t  value; /* 0 = release, 1 = press, 2 = autorepeat */
    uint8_t  pad;
} TbNativeKeyEvent;

/* Single-producer / single-consumer lock-free ring buffer. */
typedef struct {
    atomic_uint      head;
    atomic_uint      tail;
    TbNativeKeyEvent buf[TB_NATIVE_KEY_QUEUE_CAP];
} TbNativeKeyQueue;

void tb_nkq_init(TbNativeKeyQueue *q);
int  tb_nkq_push(TbNativeKeyQueue *q, uint16_t code, uint8_t value);
int  tb_nkq_pop(TbNativeKeyQueue *q, TbNativeKeyEvent *out);

/* Actions emitted by the key mapper (reuses TrackBoy's existing remote/MIDI actions). */
typedef struct {
    void (*on_command)(void *ctx, int remote_cmd);
    void (*on_note)(void *ctx, int note_on, uint8_t note, uint8_t vel);
} TbNativeKeySink;

typedef struct {
    int     base;        /* MIDI note at A (default 60 = C3) */
    uint8_t held[256];   /* sounded MIDI note + 1 for each held evdev keycode */
    uint8_t mod_mask;    /* bitmask of held modifiers */
    uint8_t shift_sent;  /* 1 if TB_REMOTE_SHIFT_DOWN is currently active */
    uint8_t toggle_sent; /* 1 if TB_REMOTE_TOGGLE_DOWN is currently active */
} TbNativeKeyMapper;

void tb_nk_mapper_init(TbNativeKeyMapper *m);
void tb_nk_mapper_event(TbNativeKeyMapper *m, uint16_t code, uint8_t value,
                        int focused, const TbNativeKeySink *sink, void *ctx);
void tb_nk_mapper_release(TbNativeKeyMapper *m, const TbNativeKeySink *sink, void *ctx);

/* Focus gate combining Clip Bridge FOCUS (when available) + effGetParamDisplay heartbeat. */
typedef struct {
    int      focused;
    uint64_t last_poll_ms;
} TbFocusGate;

void tb_focus_gate_init(TbFocusGate *g);
void tb_focus_gate_record_poll(TbFocusGate *g, uint64_t now_ms);
int  tb_focus_gate_eval(TbFocusGate *g, uint64_t now_ms, int is_active_instance,
                        const TbMpcFocus *bridge_focus);

/* Process-wide refcounted /dev/input keyboard reader singleton (no-op on non-Linux).
 * Each TrackBoy instance registers a slot; the reader routes events ONLY to the
 * currently active (most recently display-polled) instance to prevent double-actions. */
typedef struct TbNativeKeysClient {
    TbNativeKeyQueue      queue;
    TbNativeKeyMapper     mapper;
    TbFocusGate           gate;
    atomic_uint_least64_t last_poll_ms;
    int                   registered;
} TbNativeKeysClient;

void tb_native_keys_attach(TbNativeKeysClient *client);
void tb_native_keys_detach(TbNativeKeysClient *client);
void tb_native_keys_mark_display_poll(TbNativeKeysClient *client, uint64_t now_ms);
int  tb_native_keys_is_active_instance(const TbNativeKeysClient *client);
void tb_native_keys_drain(TbNativeKeysClient *client, uint64_t now_ms,
                          const TbMpcFocus *bridge_focus,
                          const TbNativeKeySink *sink, void *ctx);

#endif
