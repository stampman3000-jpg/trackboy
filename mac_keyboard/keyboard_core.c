#include "keyboard_core.h"
#include <string.h>

/* Physical ANSI key codes; the requested row is chromatic in this order. */
static const int piano[] = {0, 13, 1, 14, 2, 3, 17, 5, 16, 4, 32, 38, 40, 31, 37};
enum { KEY_Z = 6, KEY_X = 7, KEY_RETURN = 36, KEY_BACKSPACE = 51, KEY_ESCAPE = 53,
       KEY_ENTER = 76, KEY_DELETE = 117, KEY_LEFT = 123, KEY_RIGHT = 124, KEY_DOWN = 125, KEY_UP = 126 };

void tbkeys_init(TBKeys *k) { memset(k, 0, sizeof *k); k->base = 60; }

static int midi(TBKeysSend send, void *ctx, int status, int a, int b) {
    uint8_t msg[3] = {(uint8_t)status, (uint8_t)a, (uint8_t)b};
    return send && send(ctx, msg, 3);
}

void tbkeys_release(TBKeys *k, TBKeysSend send, void *ctx) {
    for (int i = 0; i < 128; ++i) if (k->held[i] && midi(send, ctx, 0x80, k->held[i] - 1, 0)) k->held[i] = 0;
    tbkeys_shift(k, 0, send, ctx);
    tbkeys_toggle(k, 0, send, ctx);
}

static int send_command(int command, TBKeysSend send, void *ctx) {
    return midi(send, ctx, TB_REMOTE_STATUS, TB_REMOTE_CC, TB_REMOTE_PREFIX) &&
           midi(send, ctx, TB_REMOTE_STATUS, TB_REMOTE_CC, command);
}

void tbkeys_command(int command, TBKeysSend send, void *ctx) {
    if (command >= TB_REMOTE_LEFT && command <= TB_REMOTE_TRANSPOSE_DOWN)
        (void)send_command(command, send, ctx);
}

void tbkeys_shift(TBKeys *k, int held, TBKeysSend send, void *ctx) {
    if (!held && !k->shift_sent) return;
    int command = held ? TB_REMOTE_SHIFT_DOWN : TB_REMOTE_SHIFT_UP;
    if (send_command(command, send, ctx)) k->shift_sent = held != 0;
}

void tbkeys_toggle(TBKeys *k, int held, TBKeysSend send, void *ctx) {
    if (!held && !k->toggle_sent) return;
    int command = held ? TB_REMOTE_TOGGLE_DOWN : TB_REMOTE_TOGGLE_UP;
    if (send_command(command, send, ctx)) k->toggle_sent = held != 0;
}

void tbkeys_key(TBKeys *k, int code, int down, int repeated, int allowed, TBKeysSend send, void *ctx) {
    if (code < 0 || code >= 128) return;
    if (!down) {
        if (k->held[code] && midi(send, ctx, 0x80, k->held[code] - 1, 0)) k->held[code] = 0;
        return;
    }
    if (!allowed) return;
    if (code == KEY_Z || code == KEY_X) {
        if (!repeated) { k->base += code == KEY_Z ? -12 : 12; if (k->base < 0) k->base = 0; if (k->base > 120) k->base = 120; }
        return;
    }
    int action = code == KEY_BACKSPACE || code == KEY_DELETE ? TB_REMOTE_CLEAR :
                 code == KEY_RETURN || code == KEY_ENTER ? TB_REMOTE_OPEN_STEP :
                 code == KEY_ESCAPE ? TB_REMOTE_CLOSE_POPUP : 0;
    if (action) {
        if (!repeated) tbkeys_command(action, send, ctx);
        return;
    }
    int nav = code == KEY_LEFT ? TB_REMOTE_LEFT : code == KEY_RIGHT ? TB_REMOTE_RIGHT :
              code == KEY_UP ? TB_REMOTE_UP : code == KEY_DOWN ? TB_REMOTE_DOWN : 0;
    if (nav) {
        tbkeys_command(nav, send, ctx);
        return;
    }
    if (repeated || k->held[code]) return;
    for (unsigned i = 0; i < sizeof piano / sizeof piano[0]; ++i) if (code == piano[i]) {
        int note = k->base + (int)i;
        if (note <= 127 && midi(send, ctx, 0x90, note, 100)) k->held[code] = (uint8_t)(note + 1);
        return;
    }
}

