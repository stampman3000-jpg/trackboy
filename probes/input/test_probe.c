/* Desktop VST host: test wheel focus parameter, hold timer and popup state. */
#include "params.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
extern AEffect *VSTPluginMain(Master);

static intptr_t master(AEffect *fx, int32_t op, int32_t index, intptr_t value, void *ptr, float opt) {
    (void)value; (void)ptr;
    if (op == 0) fx->setParameter(fx, index, opt);
    return 0;
}
static int param(const char *key) {
    for (int i = 0; i < NPARAMS; ++i) if (!strcmp(PARAMS[i].key, key)) return i;
    fprintf(stderr, "missing %s\n", key); exit(1);
}
static void display(AEffect *fx, const char *key, char *out) {
    memset(out, 0, 64); fx->dispatcher(fx, 7, param(key), 0, out, 0);
}
static void process(AEffect *fx, int count) {
    float left[128], right[128], *out[] = {left, right};
    for (int i = 0; i < count; ++i) {
        fx->processReplacing(fx, NULL, out, 128);
        for (int j = 0; j < 128; ++j) CHECK(left[j] == 0 && right[j] == 0);
    }
}
int main(void) {
    AEffect *fx = VSTPluginMain(master); CHECK(fx && fx->numParams == NPARAMS);
    char text[64];
    fx->setParameter(fx, param("cell_6"), 1);
    /* Ignore the native button's immediate end-of-range touch writes. */
    fx->setParameter(fx, param("row_cursor"), 1);
    fx->setParameter(fx, param("row_cursor"), 0);
    process(fx, 20);
    display(fx, "position", text); CHECK(!strcmp(text, "TRACK 2   ROW 03"));
    float row = fx->getParameter(fx, param("row_cursor"));
    fx->setParameter(fx, param("row_cursor"), row + 0.01f);
    display(fx, "position", text); CHECK(!strcmp(text, "TRACK 2   ROW 04"));
    CHECK(fx->getParameter(fx, param("note")) > 0.4f && fx->getParameter(fx, param("note")) < 0.6f);

    /* Once touch echoes have passed, both endpoints remain reachable. Reversal
     * starts immediately at the other side of each endpoint. */
    process(fx, 100);
    fx->setParameter(fx, param("row_cursor"), 1);
    display(fx, "position", text); CHECK(!strcmp(text, "TRACK 2   ROW 08"));
    fx->setParameter(fx, param("row_cursor"), 1.01f);
    fx->setParameter(fx, param("row_cursor"), 0.99f);
    display(fx, "position", text); CHECK(!strcmp(text, "TRACK 2   ROW 07"));
    fx->setParameter(fx, param("row_cursor"), 0);
    display(fx, "position", text); CHECK(!strcmp(text, "TRACK 2   ROW 01"));
    fx->setParameter(fx, param("row_cursor"), -0.01f);
    fx->setParameter(fx, param("row_cursor"), 0.01f);
    display(fx, "position", text); CHECK(!strcmp(text, "TRACK 2   ROW 02"));

    fx->setParameter(fx, param("hold_a"), 1);
    process(fx, 40); fx->setParameter(fx, param("hold_a"), 0); process(fx, 150);
    CHECK(fx->getParameter(fx, param("popup")) == 0);
    display(fx, "status_a", text); CHECK(strstr(text, "D1 U1") != NULL);
    fx->setParameter(fx, param("hold_b"), 1); process(fx, 180);
    CHECK(fx->getParameter(fx, param("popup")) == 1);
    fx->setParameter(fx, param("hold_b"), 0);
    display(fx, "status_b", text); CHECK(strstr(text, "D1 U1") != NULL);
    fx->setParameter(fx, param("dismiss"), 1); process(fx, 20);
    CHECK(fx->getParameter(fx, param("popup")) == 0);
    fx->dispatcher(fx, 1, 0, 0, NULL, 0);
    puts("Silent input probe host test passed");
    return 0;
}
