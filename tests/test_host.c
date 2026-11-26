/* End-to-end desktop host: real Open MPC wrapper, TrackerBoy adapter and fake ALSA. */
#include "params.h"
#include "tracker.h"
#include "remote_keys.h"
#include <dlfcn.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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
    fx->setParameter(fx, param("gate"), 119.0f / 199.0f);
    fx->setParameter(fx, param("bend"), 0.75f);
    display(fx, "pitch", text); CHECK(!strcmp(text, "D3"));
    display(fx, "velocity", text); CHECK(!strcmp(text, "111"));
    display(fx, "gate", text); CHECK(!strcmp(text, "120%"));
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
    fx->setParameter(fx, param("gate"), 79.0f / 199.0f);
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

    /* VST chunk carries the 64th row and restores without starting playback. */
    clock_available = 1; time_info.flags &= ~(1 << 1); process(fx);
    fx->setParameter(fx, param("length"), 1);
    fx->setParameter(fx, param("page"), 1);
    fx->setParameter(fx, param("cell_121"), 1); /* row 64, track 1 */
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
    time_info.flags |= 1 << 1; time_info.ppqPos = 15.75;
    process(fx); CHECK(count() == 6);
    time_info.flags &= ~(1 << 1); process(fx);
    time_info.flags |= 1 << 1; process(fx);
    CHECK(count() == 7 && type(6) == 6 && note(6) == 70);
    time_info.flags &= ~(1 << 1); process(fx);
    fx->setParameter(fx, param("track_select"), 5.0f / 7.0f); /* track 6 */
    fx->setParameter(fx, param("view"), 1);
    display(fx, "widehead_2", text); CHECK(strstr(text, "6:16") != NULL);
    fx->setParameter(fx, param("page"), 2.0f / 3.0f);
    fx->setParameter(fx, param("wide_1"), 1); /* track 5, row 33 */
    input(fx, 0x90, 72, 112);
    fx->setParameter(fx, param("gate"), 74.0f / 199.0f);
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
    CHECK(len > 60000 && len < 65536 && chunk);
    char bank[65536]; memcpy(bank, chunk, (size_t)len);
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
    wait_display(fx, "port_status", "MPC + Elektron Digitone II / CH 3");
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

    /* A relationship may swap destinations without losing the original
     * physical and shared note-off routes, including a failed direct off. */
    time_info.flags &= ~(1 << 1);
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("cell_2"), 1);
    fx->setParameter(fx, param("destination"), 3.0f / 25.0f);
    wait_display(fx, "destination", "Elektron Digitone II");
    fx->setParameter(fx, param("channel"), 6.0f / 15.0f);
    input(fx,0x90,67,100);
    fx->setParameter(fx,param("cell_1"),1);
    input(fx,0x90,60,100);
    fx->setParameter(fx,param("rule_target"),1.0f/7.0f);
    fx->setParameter(fx,param("rule_action"),5.0f/6.0f); /* neutral Avoid/Lock */
    fx->setParameter(fx,param("rule_enabled"),1);
    display(fx,"rule_groove_amount",text); CHECK(!strcmp(text,"ORIGINAL"));
    fx->setParameter(fx,param("rule_action"),3.0f/6.0f); /* Swap Routes should start at 100% */
    display(fx,"rule_amount",text); CHECK(!strcmp(text,"100"));
    display(fx,"rule_status",text); CHECK(!strcmp(text,"ACTIVE"));
    fx->setParameter(fx,param("rule_amount"),0);
    fx->setParameter(fx,param("rule_action"),3.0f/6.0f); /* automation echo preserves a chosen zero */
    display(fx,"rule_status",text); CHECK(!strcmp(text,"AMOUNT IS ZERO"));
    fx->setParameter(fx,param("rule_amount"),1);
    display(fx,"cell_1",text); CHECK(strstr(text,"C3") != NULL);
    display(fx,"cell_2",text); CHECK(strstr(text,"G3") != NULL);
    process(fx);
    time_info.flags |= 1 << 1; time_info.ppqPos=0; process(fx);
    CHECK(count()==3);
    int direct_on=0, shared_on=0, other_on=0;
    for (int i=0; i<count(); ++i) if (type(i)==6) {
        if (note(i)==60 && channel(i)==6 && dest_client(i)==24) ++direct_on;
        if (note(i)==60 && channel(i)==6 && dest_client(i)==254) ++shared_on;
        if (note(i)==67 && channel(i)==0 && dest_client(i)==254) ++other_on;
    }
    CHECK(direct_on==1 && shared_on==1 && other_on==1);
    time_info.ppqPos=.01; process(fx); CHECK(count()==3); /* no premature off */
    play_to_ppq(fx, .19); CHECK(count()==3);
    fail_note_off_dest(24); play_to_ppq(fx, .21);
    play_to_ppq(fx, .22); CHECK(count()==6);
    int direct_off=0, shared_off=0, other_off=0;
    for (int i=3; i<count(); ++i) if (type(i)==7) {
        if (note(i)==60 && channel(i)==6 && dest_client(i)==24) ++direct_off;
        if (note(i)==60 && channel(i)==6 && dest_client(i)==254) ++shared_off;
        if (note(i)==67 && channel(i)==0 && dest_client(i)==254) ++other_off;
    }
    CHECK(direct_off==1 && shared_off==1 && other_off==1);
    fx->dispatcher(fx,1,0,0,NULL,0);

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

    /* Shift-arrow pitch editing uses the selected note's scale, is undoable,
     * and cannot accidentally turn a rest into a note. */
    fx = VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx, param("advance"), 0);
    input(fx, 0x90, 60, 95);
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 8);  /* Shift down */
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 3);  /* Up */
    display(fx, "cell_1", text); CHECK(strstr(text, "C#3"));
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 4);  /* Down */
    display(fx, "cell_1", text); CHECK(strstr(text, "C3"));
    fx->setParameter(fx, param("undo"), 1);
    display(fx, "cell_1", text); CHECK(strstr(text, "C#3"));
    fx->setParameter(fx, param("scale"), 1.0f / 6.0f); /* C major */
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 3);
    display(fx, "cell_1", text); CHECK(strstr(text, "D3"));
    fx->setParameter(fx, param("cell_9"), 1);
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 3);
    display(fx, "cell_9", text); CHECK(strstr(text, "---"));
    fx->setParameter(fx, param("scale"), 0); /* chromatic at the MIDI limits */
    input(fx, 0x90, 0, 95);
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 4);
    display(fx, "cell_9", text); CHECK(strstr(text, "C-2"));
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 3);
    display(fx, "cell_9", text); CHECK(strstr(text, "C#-2"));
    input(fx, 0x90, 127, 95);
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 3);
    display(fx, "cell_9", text); CHECK(strstr(text, "G8"));
    input(fx, 0xb0, 119, 92); input(fx, 0xb0, 119, 9);  /* Shift up */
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
    keyboard(fx, TB_REMOTE_SHIFT_DOWN);
    keyboard(fx, TB_REMOTE_UP);
    display(fx, "cell_3", text); CHECK(strstr(text, "C#3"));
    keyboard(fx, TB_REMOTE_DOWN);
    keyboard(fx, TB_REMOTE_SHIFT_UP);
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
    display(fx, "selected", text); CHECK(!strcmp(text, "T3  ROW 64"));
    keyboard(fx, TB_REMOTE_CLOSE_POPUP);
    fx->setParameter(fx, param("popup_track"), 1);
    fx->setParameter(fx, param("head_2"), 1);
    CHECK(fx->getParameter(fx, param("screen_mode")) > .66f);
    display(fx, "selected", text); CHECK(!strcmp(text, "T2  ROW 64"));
    fx->setParameter(fx, param("track_select_next"), 1);
    display(fx, "selected", text); CHECK(!strcmp(text, "T3  ROW 64"));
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
    fx->setParameter(fx, param("eu_pulses"), 5.0f / 64.0f);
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
    fx->setParameter(fx, param("page"), 1); /* rows 49-64 */
    fx->setParameter(fx, param("cell_115"), 1); /* track 3, row 63 */
    for (int i = 0; i < 100; ++i) process(fx);
    fx->setParameter(fx, param("row_cursor"), 1);
    display(fx, "selected", text); CHECK(strstr(text, "T3") && strstr(text, "64"));
    fx->setParameter(fx, param("row_cursor"), 0.99f);
    display(fx, "selected", text); CHECK(strstr(text, "T3") && strstr(text, "63"));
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
    fx->setParameter(fx, param("page"), 1); /* page 4 */
    fx->setParameter(fx, param("cell_49"), 1); /* row 55 */
    for (int i = 0; i < 100; ++i) process(fx);
    fx->setParameter(fx, param("row_cursor"), 0); /* opposite endpoint on touch */
    fx->setParameter(fx, param("cell_17"), 1); /* row 51 */
    display(fx, "selected", text); CHECK(strstr(text, "T1") && strstr(text, "51"));
    display(fx, "page", text); CHECK(!strcmp(text, "49-64"));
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

    /* The real VST wrapper must carry the full rule bank plus the largest
     * eight-pattern state and its instance identity without truncation. */
    {
        TbEngine *generated = calloc(1, sizeof *generated), *check = calloc(1, sizeof *check);
        char *encoded = malloc(TB_STATE_CAP); CHECK(generated && check && encoded);
        tb_init(generated, NULL, NULL); tb_init(check, NULL, NULL);
        for (int slot = 1; slot < TB_PATTERNS; ++slot) {
            tb_select_pattern(generated, slot);
            generated->pattern.track[slot].step[0].note = (int16_t)(60 + slot);
            generated->pattern.track[slot].destination = UINT64_C(0x1234000000000000) + (unsigned)slot;
        }
        generated->launch_mode = 2;
        for (int i = 0; i < TB_REL_RULES; ++i) {
            TbRelRule *rule = &generated->relationships.desired.rule[i];
            rule->enabled = 1; rule->behaviour = TB_REL_INTERVAL; rule->seed = 1000 + (unsigned)i;
            rule->source_track = (uint8_t)(i%8); rule->target_track = (uint8_t)((i+1)%8);
            rule->interval = (int16_t)(i-8); rule->amount = (int8_t)(i*10-75);
        }
        size_t state_len = tb_save(generated, encoded, TB_STATE_CAP); CHECK(state_len && state_len + 17 < TB_STATE_CAP);
        fx = VSTPluginMain(master); CHECK(fx);
        CHECK(fx->dispatcher(fx, 24, 0, state_len + 1, encoded, 0));
        chunk = NULL; len = fx->dispatcher(fx, 23, 0, 0, &chunk, 0);
        CHECK(len == (intptr_t)state_len + 17 && !memcmp(chunk, "TBP:", 4) && !memcmp((char *)chunk+16, "TBE:", 4));
        CHECK(tb_load(check, (char *)chunk+16) && check->active_slot == 7);
        CHECK(check->relationships.desired.rule[15].seed == 1015 && check->pattern.track[7].step[0].note == 67);
        fx->dispatcher(fx, 1, 0, 0, NULL, 0);
        free(encoded); free(check); free(generated);
    }

    /* A saved rule with values outside the current screen's ranges
     * must survive selection and MPC-style automation echoes unchanged. */
    {
        TbEngine *original=calloc(1,sizeof *original), *restored=calloc(1,sizeof *restored);
        char *state=malloc(TB_STATE_CAP); CHECK(original && restored && state);
        tb_init(original,NULL,NULL); tb_init(restored,NULL,NULL);
        TbRelRule *x=&original->relationships.desired.rule[0];
        x->enabled=1; x->behaviour=TB_REL_INTERVAL; x->amount=-37; x->every=1000; x->duration=500;
        x->offset=300; x->variation_every=200; x->seed=UINT32_C(0x12345678);
        x=&original->relationships.desired.rule[1];
        x->enabled=1; x->behaviour=TB_REL_BORROW; x->amount=-70; x->seed=UINT32_C(0x87654321);
        size_t bytes=tb_save(original,state,TB_STATE_CAP); CHECK(bytes);
        time_info.flags &= ~(1<<1); fx=VSTPluginMain(master); CHECK(fx);
        CHECK(fx->dispatcher(fx,24,0,bytes+1,state,0));
        for (int i=0; i<100; ++i) process(fx);
        fx->setParameter(fx,param("rule_slot"),1.0f/15.0f);
        for (int i=0; i<100; ++i) process(fx);
        display(fx,"rule_status",text); CHECK(!strcmp(text,"CHOOSE DIFFERENT TRACKS"));
        chunk=NULL; len=fx->dispatcher(fx,23,0,0,&chunk,0); CHECK(len>16 && tb_load(restored,(char *)chunk+16));
        CHECK(tb_rel_rule_equal(&original->relationships.desired.rule[0],&restored->relationships.desired.rule[0]));
        CHECK(tb_rel_rule_equal(&original->relationships.desired.rule[1],&restored->relationships.desired.rule[1]));
        fx->dispatcher(fx,1,0,0,NULL,0); free(state); free(restored); free(original);
    }

    /* Rule controls edit the selected global rule and queue changes while
     * playing; host automation echoes must not change the selected rule. */
    time_info.flags &= ~(1 << 1);
    fx=VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx,param("rule_source"),1.0f/7.0f);
    fx->setParameter(fx,param("rule_target"),0);
    fx->setParameter(fx,param("rule_interval"),131.0f/254.0f); /* +4 scale degrees */
    fx->setParameter(fx,param("rule_amount"),1);
    fx->setParameter(fx,param("rule_enabled"),1);
    display(fx,"rule_status",text); CHECK(!strcmp(text,"ACTIVE"));
    display(fx,"ruleline_2",text); CHECK(!strcmp(text,"T2 > T1"));
    display(fx,"ruleline_3",text); CHECK(!strcmp(text,"INTERVAL +4"));
    display(fx,"ruleline_4",text); CHECK(!strcmp(text,"EVERY 1 STEP"));
    display(fx,"head_1",text); CHECK(!strcmp(text,"1:16 T"));
    display(fx,"head_2",text); CHECK(!strcmp(text,"2:16 S"));
    display(fx,"rule_summary",text); CHECK(!strcmp(text,"T1 follows T2 at +4 degrees"));
    display(fx,"rule_schedule",text); CHECK(!strcmp(text,"Every 1 step for 1 step"));
    display(fx,"rule_panel_status",text); CHECK(!strcmp(text,"READY"));
    fx->setParameter(fx,param("cell_1"),1); fx->setParameter(fx,param("scale"),1.0f/7.0f); input(fx,0x90,36,100);
    fx->setParameter(fx,param("cell_9"),1); input(fx,0x90,36,100);
    fx->setParameter(fx,param("cell_2"),1); input(fx,0x90,60,100);
    fx->setParameter(fx,param("rule_page"),1); CHECK(fx->getParameter(fx,param("rule_slot")) > .5f);
    for (int i=0; i<100; ++i) process(fx);
    display(fx,"ruleline_1",text); CHECK(!strcmp(text,"09  --"));
    CHECK(fx->getParameter(fx,param("rule_action")) < .01f);
    fx->setParameter(fx,param("ruleline_6"),1); CHECK(fx->getParameter(fx,param("rule_slot")) > .5f);
    fx->setParameter(fx,param("rule_page"),0); fx->setParameter(fx,param("rule_slot"),0);
    CHECK(fx->getParameter(fx,param("rule_enabled")) > .5f);
    for (int i=0; i<100; ++i) process(fx); /* includes host automation echoes */
    CHECK(fx->getParameter(fx,param("rule_enabled")) > .5f);
    time_info.flags |= 1 << 1; time_info.ppqPos=0; process(fx);
    display(fx,"rule_panel_status",text); CHECK(!strcmp(text,"IN WINDOW"));
    CHECK(fx->getParameter(fx,param("rule_lamp")) == .75f);
    int found_rule_note=0;
    for (int i=0; i<count(); ++i) if (type(i)==6 && channel(i)==0 && note(i)==67) ++found_rule_note;
    CHECK(found_rule_note==1);
    fx->setParameter(fx,param("rule_interval"),132.0f/254.0f); /* +5, next bar */
    display(fx,"rule_status",text); CHECK(!strcmp(text,"CHANGE QUEUED"));
    play_to_ppq(fx,.25);
    display(fx,"rule_panel_status",text); CHECK(!strcmp(text,"QUEUED / NEXT BAR"));
    display(fx,"rule_summary",text); CHECK(!strcmp(text,"Queued: T1 follows T2 at +5 degrees"));
    display(fx,"rule_schedule",text); CHECK(!strcmp(text,"Now: T1 follows T2 at +4 degrees"));
    CHECK(fx->getParameter(fx,param("rule_lamp")) == .5f);
    int second_rule_note=0;
    for (int i=0; i<count(); ++i) if (type(i)==6 && channel(i)==0 && note(i)==67) ++second_rule_note;
    CHECK(second_rule_note==2);
    play_to_ppq(fx,3.999);
    display(fx,"rule_status",text); CHECK(!strcmp(text,"ACTIVE"));
    int new_rule_note=0;
    for (int i=0; i<count(); ++i) if (type(i)==6 && channel(i)==0 && note(i)==69) ++new_rule_note;
    CHECK(new_rule_note==1);
    time_info.flags &= ~(1 << 1);
    process(fx);
    display(fx,"rule_panel_status",text); CHECK(!strcmp(text,"READY"));
    fx->setParameter(fx,param("pattern"),1.0f/7.0f);
    display(fx,"ruleline_2",text); CHECK(!strcmp(text,"T2 > T1"));
    fx->setParameter(fx,param("pattern"),0);
    display(fx,"ruleline_3",text); CHECK(!strcmp(text,"INTERVAL +5"));
    chunk=NULL; len=fx->dispatcher(fx,23,0,0,&chunk,0);
    CHECK(len>60000 && len<65536 && !memcmp((char *)chunk+16,"TBE:",4)); memcpy(bank,chunk,(size_t)len);
    fx->dispatcher(fx,1,0,0,NULL,0);
    fx=VSTPluginMain(master); CHECK(fx && fx->dispatcher(fx,24,0,len,bank,0));
    for (int i=0; i<100; ++i) process(fx);
    display(fx,"ruleline_2",text); CHECK(!strcmp(text,"T2 > T1"));
    display(fx,"ruleline_3",text); CHECK(!strcmp(text,"INTERVAL +5"));
    CHECK(fx->getParameter(fx,param("rule_enabled")) > .5f);
    display(fx,"cell_1",text); CHECK(strstr(text,"C1"));
    float interval_pos=fx->getParameter(fx,param("rule_interval"));
    fx->setParameter(fx,param("rule_interval"),interval_pos+.01f);
    display(fx,"ruleline_3",text); CHECK(!strcmp(text,"INTERVAL +6"));
    float seed_pos=fx->getParameter(fx,param("rule_seed"));
    fx->setParameter(fx,param("rule_seed"),seed_pos+.01f);
    display(fx,"rule_seed",text); CHECK(!strcmp(text,"2"));
    fx->setParameter(fx,param("rule_offset"),1.0f/64.0f);
    fx->setParameter(fx,param("rule_every_unit"),5.0f/6.0f);
    display(fx,"rule_status",text); CHECK(!strcmp(text,"OFFSET UNIT UNSUPPORTED"));
    fx->setParameter(fx,param("rule_offset_unit"),5.0f/6.0f);
    fx->setParameter(fx,param("rule_for_unit"),5.0f/6.0f);
    display(fx,"rule_status",text); CHECK(!strcmp(text,"ACTIVE"));
    fx->setParameter(fx,param("rule_offset"),0);
    fx->setParameter(fx,param("rule_every_unit"),2.0f/6.0f);
    display(fx,"rule_status",text); CHECK(!strcmp(text,"ACTIVE")); /* bars for source notes */
    fx->setParameter(fx,param("rule_offset"),1.0f/64.0f);
    display(fx,"rule_status",text); CHECK(!strcmp(text,"ACTIVE")); /* start after first source note */
    fx->setParameter(fx,param("rule_action"),4.0f/6.0f);
    display(fx,"rule_action",text); CHECK(!strcmp(text,"BORROW PITCH"));
    display(fx,"ruleline_3",text); CHECK(!strcmp(text,"BORROW PITCH"));
    time_info.flags |= 1<<1; time_info.ppqPos=0; process(fx);
    time_info.ppqPos=10; process(fx);
    display(fx,"rule_status",text); CHECK(!strcmp(text,"RESTART FOR HISTORY"));
    time_info.flags &= ~(1<<1); process(fx);
    display(fx,"rule_status",text); CHECK(!strcmp(text,"ACTIVE"));
    fx->dispatcher(fx,1,0,0,NULL,0);

    fx=VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx,param("rule_source"),1.0f/7.0f);
    fx->setParameter(fx,param("rule_enabled"),1);
    time_info.flags |= 1<<1; time_info.ppqPos=0; process(fx);
    display(fx,"rule_status",text); CHECK(!strcmp(text,"WAITING FOR SOURCE"));
    fx->setParameter(fx,param("cell_10"),1); input(fx,0x90,60,100);
    play_to_ppq(fx,.25);
    display(fx,"rule_status",text); CHECK(!strcmp(text,"ACTIVE"));
    time_info.flags &= ~(1<<1); process(fx); fx->dispatcher(fx,1,0,0,NULL,0);

    /* Select avoid/lock using the same controls as the skin and verify that
     * the real wrapper emits the bass note a step after the kick. */
    fx=VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx,param("rule_action"),5.0f/6.0f);
    fx->setParameter(fx,param("rule_target"),1.0f/7.0f);
    fx->setParameter(fx,param("rule_groove_amount"),0);
    fx->setParameter(fx,param("rule_direction"),1);
    fx->setParameter(fx,param("rule_enabled"),1);
    display(fx,"rule_action",text); CHECK(!strcmp(text,"AVOID / LOCK"));
    display(fx,"rule_groove_amount",text); CHECK(!strcmp(text,"AVOID 100%"));
    display(fx,"ruleline_3",text); CHECK(!strcmp(text,"AVOID 100%"));
    display(fx,"rule_direction",text); CHECK(!strcmp(text,"AFTER"));
    display(fx,"rule_status",text); CHECK(!strcmp(text,"ACTIVE"));
    fx->setParameter(fx,param("cell_1"),1); input(fx,0x90,36,100);
    fx->setParameter(fx,param("cell_2"),1); input(fx,0x90,52,100);
    int groove_first=count();
    time_info.flags |= 1<<1; time_info.ppqPos=0; process(fx);
    int bass_notes=0, kick_notes=0;
    for (int i=groove_first;i<count();++i) if (type(i)==6) {
        if (channel(i)==0 && note(i)==36) ++kick_notes;
        if (channel(i)==1 && note(i)==52) ++bass_notes;
    }
    CHECK(kick_notes==1 && !bass_notes);
    play_to_ppq(fx,.25);
    for (int i=groove_first;i<count();++i)
        if (type(i)==6 && channel(i)==1 && note(i)==52) ++bass_notes;
    CHECK(bass_notes==1);
    time_info.flags &= ~(1<<1); process(fx);
    chunk=NULL; len=fx->dispatcher(fx,23,0,0,&chunk,0);
    CHECK(len>16 && len<65536); memcpy(bank,chunk,(size_t)len);
    fx->dispatcher(fx,1,0,0,NULL,0);
    fx=VSTPluginMain(master); CHECK(fx && fx->dispatcher(fx,24,0,len,bank,0));
    for (int i=0;i<100;++i) process(fx);
    display(fx,"rule_groove_amount",text); CHECK(!strcmp(text,"AVOID 100%"));
    display(fx,"rule_direction",text); CHECK(!strcmp(text,"AFTER"));
    fx->dispatcher(fx,1,0,0,NULL,0);

    /* Borrow Rhythm is selectable on the same RULES page and replaces
     * target hits without sending the source pitch to the target route. */
    fx=VSTPluginMain(master); CHECK(fx);
    fx->setParameter(fx,param("cell_1"),1); input(fx,0x90,36,100);
    fx->setParameter(fx,param("cell_25"),1); input(fx,0x90,36,100);
    fx->setParameter(fx,param("cell_10"),1); input(fx,0x90,55,87);
    fx->setParameter(fx,param("cell_26"),1); input(fx,0x90,60,96);
    fx->setParameter(fx,param("rule_target"),1.0f/7.0f);
    fx->setParameter(fx,param("rule_action"),1);
    fx->setParameter(fx,param("rule_enabled"),1);
    display(fx,"rule_action",text); CHECK(!strcmp(text,"BORROW RHYTHM"));
    display(fx,"ruleline_3",text); CHECK(!strcmp(text,"BORROW RHY 100%"));
    display(fx,"rule_status",text); CHECK(!strcmp(text,"ACTIVE"));
    fx->setParameter(fx,param("rule_slot"),1.0f/15.0f);
    fx->setParameter(fx,param("rule_target"),1.0f/7.0f);
    fx->setParameter(fx,param("rule_action"),5.0f/6.0f);
    fx->setParameter(fx,param("rule_groove_amount"),0);
    fx->setParameter(fx,param("rule_enabled"),1);
    display(fx,"rule_status",text); CHECK(!strcmp(text,"TIMING SET BY RULE 01"));
    int borrowed_start=count();
    time_info.flags |= 1<<1; time_info.ppqPos=0; process(fx);
    int borrowed_pitches[4], borrowed_count=0;
    for (int i=borrowed_start;i<count();++i) if (type(i)==6 && channel(i)==1) {
        CHECK(borrowed_count<4); borrowed_pitches[borrowed_count++]=note(i);
    }
    CHECK(borrowed_count==1 && borrowed_pitches[0]==55);
    borrowed_start=count();
    play_to_ppq(fx,.25);
    for (int i=borrowed_start;i<count();++i) CHECK(type(i)!=6 || channel(i)!=1);
    borrowed_start=count();
    play_to_ppq(fx,.75);
    for (int i=borrowed_start;i<count();++i) if (type(i)==6 && channel(i)==1) {
        CHECK(borrowed_count<4); borrowed_pitches[borrowed_count++]=note(i);
    }
    CHECK(borrowed_count==2 && borrowed_pitches[1]==60);
    time_info.flags &= ~(1<<1); process(fx);
    fx->setParameter(fx,param("rule_slot"),0);
    chunk=NULL; len=fx->dispatcher(fx,23,0,0,&chunk,0);
    CHECK(len>16 && len<65536); memcpy(bank,chunk,(size_t)len);
    fx->dispatcher(fx,1,0,0,NULL,0);
    fx=VSTPluginMain(master); CHECK(fx && fx->dispatcher(fx,24,0,len,bank,0));
    display(fx,"rule_action",text); CHECK(!strcmp(text,"BORROW RHYTHM"));
    display(fx,"cell_10",text); CHECK(strstr(text,"G2"));
    fx->dispatcher(fx,1,0,0,NULL,0);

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

    /* Pattern-page settings survive a project chunk; the wrapper supplies
     * the host's meter so an end-of-bar launch works in 3/4. */
    time_info.flags = (1 << 9) | (1 << 10);
    fx = VSTPluginMain(master); CHECK(fx);
    input(fx, 0x90, 60, 100);
    fx->setParameter(fx, param("pattern"), 1.0f/7.0f); input(fx, 0x90, 72, 100);
    fx->setParameter(fx, param("pattern"), 0);
    fx->setParameter(fx, param("launch_mode"), 0.5f);
    fx->setParameter(fx, param("launch_bars"), 2.0f/3.0f);
    fx->setParameter(fx, param("launch_seed"), 41.0f/254.0f);
    chunk=NULL; len=fx->dispatcher(fx,23,0,0,&chunk,0);
    CHECK(len>60000 && len<(intptr_t)sizeof bank && !memcmp((char *)chunk+16,"TBD:",4));
    memcpy(bank,chunk,(size_t)len);
    fx->setParameter(fx, param("launch_mode"), 0);
    CHECK(fx->dispatcher(fx,24,0,len,bank,0)); process(fx);
    CHECK(fabsf(fx->getParameter(fx,param("launch_mode"))-.5f)<.001f);
    CHECK(fabsf(fx->getParameter(fx,param("launch_bars"))-2.0f/3.0f)<.001f);
    display(fx,"launch_seed",text); CHECK(!strcmp(text,"42"));
    time_info.flags |= (1 << 1) | (1 << 11) | (1 << 13);
    time_info.numerator=3; time_info.denominator=4; time_info.barStartPos=0; time_info.ppqPos=0;
    process(fx); fx->setParameter(fx,param("launch_go"),1);
    display(fx,"launch_status",text); CHECK(strstr(text,"QUEUED"));
    for(int i=1;i<12;++i) play_to_ppq(fx,i*.25);
    display(fx,"pattern",text); CHECK(!strcmp(text,"1 / 8"));
    play_to_ppq(fx,2.999);
    display(fx,"pattern",text); CHECK(!strcmp(text,"2 / 8"));
    fx->dispatcher(fx,1,0,0,NULL,0);
    time_info.flags = (1 << 9) | (1 << 10);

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
    dlclose(fake);
    puts("VST host and fake ALSA integration passed");
    return 0;
}
