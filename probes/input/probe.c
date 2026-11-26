/* Isolated, silent probe for MPC touch release and data-wheel focus.
 * It does not use ALSA or touch TrackerBoy's patterns or project state. */
#include "engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int selected_track, selected_row, note;
    int down[3], presses[3], releases[3], writes[3], duration[3], max_duration[3], age[3], fired[3];
    int popup, changed_popup, changed_row, selection_age;
} Probe;

static void *create(const char *dir) {
    (void)dir;
    Probe *p = calloc(1, sizeof *p);
    if (p) { p->note = 60; p->selection_age = 44100; }
    return p;
}
static void destroy(void *p) { free(p); }
static void midi(void *p, const uint8_t *m, int n) { (void)p; (void)m; (void)n; }

static int indexed(const char *key, const char *prefix, int limit, int *on) {
    size_t n = strlen(prefix);
    if (strncmp(key, prefix, n)) return -1;
    char *end; long v = strtol(key + n, &end, 10);
    if (v < 1 || v > limit) return -1;
    if (!*end) *on = 0;
    else if (!strcmp(end, "_on")) *on = 1;
    else return -1;
    return (int)v - 1;
}

static void set_param(void *inst, const char *key, const char *value) {
    Probe *p = inst; int on = 0, n = atoi(value), cell = indexed(key, "cell_", 16, &on);
    if (cell >= 0 && !on) {
        p->selected_track = cell % 2; p->selected_row = cell / 2;
        p->selection_age = 0; p->changed_row = 1;
    } else if (!strcmp(key, "row_cursor")) {
        /* A touch on the native Button may also write the ends of the range.
         * Ignore just those immediate touch echoes, not subsequent wheel moves. */
        if ((n == 0 || n == 7) && p->selection_age < 8820) return;
        if (n < 0) n = 0;
        if (n > 7) n = 7;
        p->selected_row = n;
    } else if (!strcmp(key, "note")) {
        if (n < 0) n = 0;
        if (n > 127) n = 127;
        p->note = n;
    } else if (!strcmp(key, "hold_a") || !strcmp(key, "hold_b") || !strcmp(key, "hold_c")) {
        int i = key[5] - 'a', down = n != 0;
        ++p->writes[i];
        if (down && !p->down[i]) { p->down[i] = 1; p->age[i] = 0; p->fired[i] = 0; ++p->presses[i]; }
        else if (!down && p->down[i]) {
            p->down[i] = 0; p->duration[i] = (int)(p->age[i] * 1000LL / 44100);
            if (p->duration[i] > p->max_duration[i]) p->max_duration[i] = p->duration[i];
            ++p->releases[i];
        }
    } else if (!strcmp(key, "popup")) {
        p->popup = n != 0;
    } else if (!strcmp(key, "dismiss") && n) {
        p->popup = 0; p->changed_popup = 1;
    } else if (!strcmp(key, "reset") && n) {
        memset(p->down, 0, sizeof p->down); memset(p->presses, 0, sizeof p->presses);
        memset(p->releases, 0, sizeof p->releases); memset(p->writes, 0, sizeof p->writes);
        memset(p->duration, 0, sizeof p->duration); memset(p->max_duration, 0, sizeof p->max_duration);
        memset(p->age, 0, sizeof p->age);
        memset(p->fired, 0, sizeof p->fired); p->popup = 0; p->changed_popup = 1;
    }
}

static int get_param(void *inst, const char *key, char *buf, int n) {
    Probe *p = inst; int on = 0, cell = indexed(key, "cell_", 16, &on);
    if (cell >= 0) {
        if (on) return snprintf(buf, n, "%d", p->selected_track == cell % 2 && p->selected_row == cell / 2);
        return snprintf(buf, n, "T%d   ROW %02d", cell % 2 + 1, cell / 2 + 1);
    }
    if (!strcmp(key, "row_cursor")) return snprintf(buf, n, "%d", p->selected_row);
    if (!strcmp(key, "row_cursor_display")) return snprintf(buf, n, "ROW %02d", p->selected_row + 1);
    if (!strcmp(key, "note")) return snprintf(buf, n, "%d", p->note);
    if (!strcmp(key, "position")) return snprintf(buf, n, "TRACK %d   ROW %02d", p->selected_track + 1, p->selected_row + 1);
    if (!strcmp(key, "hold_a") || !strcmp(key, "hold_b") || !strcmp(key, "hold_c")) return snprintf(buf, n, "%d", p->down[key[5] - 'a']);
    if (!strcmp(key, "status_a") || !strcmp(key, "status_b") || !strcmp(key, "status_c")) {
        int i = key[7] - 'a';
        return snprintf(buf, n, "%s D%d U%d %dms%s", p->down[i] ? "DOWN" : "UP", p->presses[i], p->releases[i],
                        p->max_duration[i], p->fired[i] ? " *" : "");
    }
    if (!strcmp(key, "popup")) return snprintf(buf, n, "%d", p->popup);
    if (!strcmp(key, "dismiss") || !strcmp(key, "reset")) return snprintf(buf, n, "0");
    return 0;
}

static void render(void *inst, int16_t *out, int frames) {
    Probe *p = inst;
    memset(out, 0, (size_t)frames * 2 * sizeof *out);
    if (p->selection_age < 44100) p->selection_age += frames;
    for (int i = 0; i < 3; ++i) if (p->down[i] && !p->fired[i]) {
        p->age[i] += frames;
        if (p->age[i] >= 22050) { p->fired[i] = 1; p->popup = 1; p->changed_popup = 1; }
    } else if (p->down[i] && p->age[i] < 44100 * 60) p->age[i] += frames;
}

int mpc_engine_changed(void *inst, char *key, int n) {
    Probe *p = inst;
    if (p->changed_popup) { p->changed_popup = 0; snprintf(key, n, "popup"); return 1; }
    if (p->changed_row) { p->changed_row = 0; snprintf(key, n, "row_cursor"); return 1; }
    return 0;
}

static const mpc_engine_t API = {create, destroy, midi, set_param, get_param, render, NULL, NULL};
const mpc_engine_t *mpc_engine(void) { return &API; }
