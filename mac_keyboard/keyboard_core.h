#ifndef TRACKERBOY_MAC_KEYBOARD_CORE_H
#define TRACKERBOY_MAC_KEYBOARD_CORE_H
#include <stdint.h>
#include "../src/remote_keys.h"
typedef int (*TBKeysSend)(void *context, const uint8_t *bytes, int count);
typedef struct {
    int base;             /* MIDI note at A; C3 = 60 in MPC naming */
    uint8_t held[128];    /* actual sounded note + 1 */
    uint8_t shift_sent;   /* a live range-selection modifier was sent */
    uint8_t toggle_sent;
} TBKeys;
void tbkeys_init(TBKeys *keys);
void tbkeys_key(TBKeys *keys, int code, int down, int repeated, int allowed, TBKeysSend send, void *context);
void tbkeys_command(int command, TBKeysSend send, void *context);
void tbkeys_shift(TBKeys *keys, int held, TBKeysSend send, void *context);
void tbkeys_toggle(TBKeys *keys, int held, TBKeysSend send, void *context);
void tbkeys_release(TBKeys *keys, TBKeysSend send, void *context);
#endif
