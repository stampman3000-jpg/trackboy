#include "native_keys.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int     kind; /* 1 = command, 2 = note */
    int     cmd;
    int     note_on;
    uint8_t note;
    uint8_t vel;
} RecEvent;

typedef struct {
    RecEvent ev[64];
    int      count;
} Recorder;

static void rec_cmd(void *ctx, int cmd) {
    Recorder *r = ctx;
    assert(r->count < 64);
    r->ev[r->count++] = (RecEvent){ .kind = 1, .cmd = cmd };
}

static void rec_note(void *ctx, int note_on, uint8_t note, uint8_t vel) {
    Recorder *r = ctx;
    assert(r->count < 64);
    r->ev[r->count++] = (RecEvent){ .kind = 2, .note_on = note_on, .note = note, .vel = vel };
}

static const TbNativeKeySink REC_SINK = { rec_cmd, rec_note };

static void test_queue_spsc(void) {
    TbNativeKeyQueue q;
    TbNativeKeyEvent ev;
    tb_nkq_init(&q);
    assert(!tb_nkq_pop(&q, &ev));

    for (unsigned i = 0; i < TB_NATIVE_KEY_QUEUE_CAP - 1u; ++i) {
        assert(tb_nkq_push(&q, (uint16_t)(10 + i), (uint8_t)(i % 3)));
    }
    assert(!tb_nkq_push(&q, 99, 1));

    for (unsigned i = 0; i < 32u; ++i) {
        assert(tb_nkq_pop(&q, &ev));
        assert(ev.code == (uint16_t)(10 + i));
        assert(ev.value == (uint8_t)(i % 3));
    }
    for (unsigned i = 0; i < 32u; ++i) {
        assert(tb_nkq_push(&q, (uint16_t)(200 + i), 1));
    }
    assert(!tb_nkq_push(&q, 250, 1));

    for (unsigned i = 32u; i < TB_NATIVE_KEY_QUEUE_CAP - 1u; ++i) {
        assert(tb_nkq_pop(&q, &ev));
        assert(ev.code == (uint16_t)(10 + i));
    }
    for (unsigned i = 0; i < 32u; ++i) {
        assert(tb_nkq_pop(&q, &ev));
        assert(ev.code == (uint16_t)(200 + i));
        assert(ev.value == 1);
    }
    assert(!tb_nkq_pop(&q, &ev));
}

static void test_mapper_notes_and_octave(void) {
    TbNativeKeyMapper m;
    Recorder r = {0};
    tb_nk_mapper_init(&m);

    tb_nk_mapper_event(&m, TB_EVKEY_A, 1, 0, &REC_SINK, &r);
    assert(r.count == 0);

    tb_nk_mapper_event(&m, TB_EVKEY_A, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_A, 2, 1, &REC_SINK, &r);
    assert(r.count == 1 && r.ev[0].kind == 2 && r.ev[0].note_on == 1 && r.ev[0].note == 60 && r.ev[0].vel == 100);

    tb_nk_mapper_event(&m, TB_EVKEY_X, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_X, 2, 1, &REC_SINK, &r);
    assert(m.base == 72);
    tb_nk_mapper_event(&m, TB_EVKEY_A, 0, 0, &REC_SINK, &r);
    assert(r.count == 2 && r.ev[1].kind == 2 && r.ev[1].note_on == 0 && r.ev[1].note == 60);

    tb_nk_mapper_event(&m, TB_EVKEY_A, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_L, 1, 1, &REC_SINK, &r);
    assert(r.count == 4 && r.ev[2].note == 72 && r.ev[3].note == 86);

    for (int i = 0; i < 15; ++i) tb_nk_mapper_event(&m, TB_EVKEY_Z, 1, 1, &REC_SINK, &r);
    assert(m.base == 0);
    for (int i = 0; i < 15; ++i) tb_nk_mapper_event(&m, TB_EVKEY_X, 1, 1, &REC_SINK, &r);
    assert(m.base == 120);

    tb_nk_mapper_release(&m, &REC_SINK, &r);
    assert(r.count == 6 && r.ev[4].note_on == 0 && r.ev[5].note_on == 0);
}

static void test_mapper_shortcuts_and_modifiers(void) {
    TbNativeKeyMapper m;
    Recorder r = {0};
    tb_nk_mapper_init(&m);

    /* Arrows allow repeat */
    tb_nk_mapper_event(&m, TB_EVKEY_LEFT, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_RIGHT, 2, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_UP, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_DOWN, 2, 1, &REC_SINK, &r);
    assert(r.count == 4);
    assert(r.ev[0].cmd == TB_REMOTE_LEFT);
    assert(r.ev[1].cmd == TB_REMOTE_RIGHT);
    assert(r.ev[2].cmd == TB_REMOTE_UP);
    assert(r.ev[3].cmd == TB_REMOTE_DOWN);

    /* Enter, Esc, Backspace, Delete, Space (no repeat) */
    r.count = 0;
    tb_nk_mapper_event(&m, TB_EVKEY_ENTER, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_ENTER, 2, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_KPENTER, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_ESC, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_BACKSPACE, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_DELETE, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_DELETE, 2, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_SPACE, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_SPACE, 2, 1, &REC_SINK, &r);
    assert(r.count == 6);
    assert(r.ev[0].cmd == TB_REMOTE_OPEN_STEP);
    assert(r.ev[1].cmd == TB_REMOTE_OPEN_STEP);
    assert(r.ev[2].cmd == TB_REMOTE_CLOSE_POPUP);
    assert(r.ev[3].cmd == TB_REMOTE_CLEAR);
    assert(r.ev[4].cmd == TB_REMOTE_CLEAR);
    assert(r.ev[5].cmd == TB_REMOTE_PLAY_TOGGLE);

    /* Shift + Up/Down (range select) */
    r.count = 0;
    tb_nk_mapper_event(&m, TB_EVKEY_LEFTSHIFT, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_UP, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_LEFTSHIFT, 0, 1, &REC_SINK, &r);
    assert(r.count == 3);
    assert(r.ev[0].cmd == TB_REMOTE_SHIFT_DOWN);
    assert(r.ev[1].cmd == TB_REMOTE_UP);
    assert(r.ev[2].cmd == TB_REMOTE_SHIFT_UP);

    /* PC Ctrl-C / Ctrl-V / Ctrl-X / Ctrl-A / Ctrl-Z / Shift+Ctrl-Z */
    r.count = 0;
    tb_nk_mapper_event(&m, TB_EVKEY_LEFTCTRL, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_C, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_V, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_X, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_A, 1, 1, &REC_SINK, &r); /* Select All, NOT note A */
    tb_nk_mapper_event(&m, TB_EVKEY_Z, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_LEFTSHIFT, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_Z, 1, 1, &REC_SINK, &r); /* Redo */
    tb_nk_mapper_event(&m, TB_EVKEY_LEFTSHIFT, 0, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_LEFTCTRL, 0, 1, &REC_SINK, &r);
    /* Sequence: TOGGLE_DOWN, COPY, PASTE, CUT, SELECT_ALL, UNDO, TOGGLE_UP(shift+ctrl), REDO, TOGGLE_DOWN(ctrl alone), TOGGLE_UP */
    assert(r.count == 10);
    assert(r.ev[0].cmd == TB_REMOTE_TOGGLE_DOWN);
    assert(r.ev[1].cmd == TB_REMOTE_COPY);
    assert(r.ev[2].cmd == TB_REMOTE_PASTE);
    assert(r.ev[3].cmd == TB_REMOTE_CUT);
    assert(r.ev[4].cmd == TB_REMOTE_SELECT_ALL);
    assert(r.ev[5].cmd == TB_REMOTE_UNDO);
    assert(r.ev[6].cmd == TB_REMOTE_TOGGLE_UP);
    assert(r.ev[7].cmd == TB_REMOTE_REDO);
    assert(r.ev[8].cmd == TB_REMOTE_TOGGLE_DOWN);
    assert(r.ev[9].cmd == TB_REMOTE_TOGGLE_UP);

    /* Apple USB Cmd (Meta) also works */
    r.count = 0;
    tb_nk_mapper_event(&m, TB_EVKEY_LEFTMETA, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_C, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_LEFTMETA, 0, 1, &REC_SINK, &r);
    assert(r.count == 3 && r.ev[1].cmd == TB_REMOTE_COPY);

    /* Alt/Option + Up/Down transposes pitch ±1 semitone; Alt+A is ignored */
    r.count = 0;
    tb_nk_mapper_event(&m, TB_EVKEY_LEFTALT, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_A, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_UP, 1, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_DOWN, 2, 1, &REC_SINK, &r);
    tb_nk_mapper_event(&m, TB_EVKEY_LEFTALT, 0, 1, &REC_SINK, &r);
    assert(r.count == 2);
    assert(r.ev[0].cmd == TB_REMOTE_TRANSPOSE_UP);
    assert(r.ev[1].cmd == TB_REMOTE_TRANSPOSE_DOWN);
}

static void test_focus_gate_and_multi_instance(void) {
    /* 1. Standalone display-poll heartbeat fallback (no Clip Bridge) */
    TbFocusGate g;
    tb_focus_gate_init(&g);
    assert(tb_focus_gate_eval(&g, 1000, 1, NULL) == 0);
    tb_focus_gate_record_poll(&g, 1000);
    assert(tb_focus_gate_eval(&g, 1000, 1, NULL) == 1);
    assert(tb_focus_gate_eval(&g, 1600, 1, NULL) == 1);
    assert(tb_focus_gate_eval(&g, 1601, 1, NULL) == 0);
    assert(tb_focus_gate_eval(&g, 1200, 0, NULL) == 0);

    /* 2. Bridge FOCUS: exact mode (0x2081), modal == 0, TrackBoy plugin */
    tb_focus_gate_init(&g);
    TbMpcFocus f = {
        .valid = 1, .mode = TB_MPC_MODE_PROGRAM_EDIT, .modal = 0, .col = 0,
        .epoch = 1, .ts_ms = 2000, .plugin = "TrackBoy"
    };
    assert(tb_focus_gate_eval(&g, 2050, 1, &f) == 1);

    /* Modal dialog opens (file chooser / naming screen) -> immediate 0 */
    f.modal = 1;
    assert(tb_focus_gate_eval(&g, 2060, 1, &f) == 0);
    f.modal = 0;
    assert(tb_focus_gate_eval(&g, 2070, 1, &f) == 1);

    /* Screen switches to Main (0x2080) -> immediate 0 */
    f.mode = 0x2080u;
    assert(tb_focus_gate_eval(&g, 2080, 1, &f) == 0);
    f.mode = TB_MPC_MODE_PROGRAM_EDIT;
    assert(tb_focus_gate_eval(&g, 2090, 1, &f) == 1);

    /* Current track changes to Hype -> immediate 0 */
    snprintf(f.plugin, sizeof f.plugin, "Hype");
    assert(tb_focus_gate_eval(&g, 2100, 1, &f) == 0);

    /* 3. Multi-instance arbitration + focus-loss release */
    TbNativeKeysClient c1, c2;
    Recorder r1 = {0}, r2 = {0};
    tb_native_keys_attach(&c1);
    tb_native_keys_attach(&c2);

    tb_native_keys_mark_display_poll(&c1, 5000);
    assert(tb_native_keys_is_active_instance(&c1) == 1);
    assert(tb_native_keys_is_active_instance(&c2) == 0);

    assert(tb_nkq_push(&c1.queue, TB_EVKEY_LEFTSHIFT, 1));
    assert(tb_nkq_push(&c1.queue, TB_EVKEY_A, 1));
    tb_native_keys_drain(&c1, 5050, NULL, &REC_SINK, &r1);
    assert(r1.count == 2 && r1.ev[0].cmd == TB_REMOTE_SHIFT_DOWN && r1.ev[1].note == 60);

    tb_native_keys_mark_display_poll(&c2, 5100);
    assert(tb_native_keys_is_active_instance(&c1) == 0);
    assert(tb_native_keys_is_active_instance(&c2) == 1);

    r1.count = 0;
    tb_native_keys_drain(&c1, 5120, NULL, &REC_SINK, &r1);
    assert(r1.count == 2);
    assert(r1.ev[0].kind == 2 && r1.ev[0].note_on == 0 && r1.ev[0].note == 60);
    assert(r1.ev[1].kind == 1 && r1.ev[1].cmd == TB_REMOTE_SHIFT_UP);

    assert(tb_nkq_push(&c2.queue, TB_EVKEY_DOWN, 1));
    tb_native_keys_drain(&c2, 5120, NULL, &REC_SINK, &r2);
    assert(r2.count == 1 && r2.ev[0].cmd == TB_REMOTE_DOWN);

    tb_native_keys_detach(&c1);
    tb_native_keys_detach(&c2);
}

int main(void) {
    test_queue_spsc();
    test_mapper_notes_and_octave();
    test_mapper_shortcuts_and_modifiers();
    test_focus_gate_and_multi_instance();
    printf("test_native_keys: ALL PASSED\n");
    return 0;
}
