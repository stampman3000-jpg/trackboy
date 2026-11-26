#define _POSIX_C_SOURCE 200809L
#include "view_state.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void test_make_key_and_defaults(void) {
    char key[TB_VIEW_KEY_CAP];
    tb_view_make_key("Live Set|1\n", 7, key, sizeof key);
    assert(strcmp(key, "proj:Live Set1") == 0);

    tb_view_make_key("", 42, key, sizeof key);
    assert(strcmp(key, "epoch:42") == 0);

    tb_view_make_key(NULL, 0, key, sizeof key);
    assert(strcmp(key, "default") == 0);

    TbProjectView v;
    tb_view_defaults(&v, key);
    assert(strcmp(v.key, "default") == 0);
    assert(v.col_scroll == 0);
    assert(v.row_scroll == 0);
    assert(v.collapsed_mask == 0u);
    for (int i = 0; i < TB_VIEW_MAX_TRACKS; ++i) assert(v.col_width[i] == 0);
}

static void test_persist_roundtrip_and_unknown(void) {
    char path[128];
    snprintf(path, sizeof path, "/tmp/tb_view_state_test_%ld.conf", (long)getpid());
    unlink(path);

    TbViewStore store;
    tb_view_store_init(&store, path);
    assert(store.count == 0);

    /* Unknown project -> sensible defaults, returns 0 */
    TbProjectView v;
    assert(tb_view_store_get(&store, "UnknownProj#1", &v) == 0);
    assert(v.col_scroll == 0 && v.row_scroll == 0 && v.collapsed_mask == 0u);

    /* Save project A with scroll, widths, and collapsed tracks */
    TbProjectView a;
    tb_view_defaults(&a, "ClubSet#5");
    a.col_scroll = 8;
    a.row_scroll = 2;
    tb_view_set_col_width(&a, 1, 1);
    tb_view_set_col_width(&a, 9, 1);
    tb_view_set_collapsed(&a, 3, 1);
    tb_view_set_collapsed(&a, 11, 1);
    assert(tb_view_store_put(&store, &a) == 1);

    /* Reload into a fresh store from disk */
    TbViewStore reloaded;
    tb_view_store_init(&reloaded, path);
    assert(reloaded.count == 1);

    TbProjectView out;
    assert(tb_view_store_get(&reloaded, "ClubSet#5", &out) == 1);
    assert(out.col_scroll == 8);
    assert(out.row_scroll == 2);
    assert(tb_view_col_width(&out, 1) == 1);
    assert(tb_view_col_width(&out, 2) == 0);
    assert(tb_view_col_width(&out, 9) == 1);
    assert(tb_view_is_collapsed(&out, 3) == 1);
    assert(tb_view_is_collapsed(&out, 4) == 0);
    assert(tb_view_is_collapsed(&out, 11) == 1);

    /* Still returns defaults for another unknown project */
    assert(tb_view_store_get(&reloaded, "BrandNew#9", &out) == 0);
    assert(out.col_scroll == 0 && out.row_scroll == 0 && out.collapsed_mask == 0u);

    /* Un-collapse and update existing entry in-place */
    tb_view_set_collapsed(&a, 3, 0);
    a.col_scroll = 16;
    assert(tb_view_store_put(&reloaded, &a) == 1);
    assert(reloaded.count == 1);

    TbViewStore reloaded2;
    tb_view_store_init(&reloaded2, path);
    assert(tb_view_store_get(&reloaded2, "ClubSet#5", &out) == 1);
    assert(out.col_scroll == 16);
    assert(tb_view_is_collapsed(&out, 3) == 0);
    assert(tb_view_is_collapsed(&out, 11) == 1);

    unlink(path);
}

static void test_mru_eviction(void) {
    char path[128];
    snprintf(path, sizeof path, "/tmp/tb_view_state_mru_%ld.conf", (long)getpid());
    unlink(path);

    TbViewStore store;
    tb_view_store_init(&store, path);

    for (int i = 0; i < TB_VIEW_MAX_PROJECTS + 4; ++i) {
        char key[32];
        snprintf(key, sizeof key, "Proj%d#%d", i, i + 1);
        TbProjectView v;
        tb_view_defaults(&v, key);
        v.col_scroll = (uint8_t)(i % 3) * 8u;
        assert(tb_view_store_put(&store, &v) == 1);
    }
    assert(store.count == TB_VIEW_MAX_PROJECTS);

    TbProjectView out;
    /* Oldest 4 evicted */
    assert(tb_view_store_get(&store, "Proj0#1", &out) == 0);
    assert(tb_view_store_get(&store, "Proj3#4", &out) == 0);
    /* Newest retained */
    assert(tb_view_store_get(&store, "Proj19#20", &out) == 1);
    assert(out.col_scroll == (uint8_t)(19 % 3) * 8u);

    unlink(path);
}

int main(void) {
    test_make_key_and_defaults();
    test_persist_roundtrip_and_unknown();
    test_mru_eviction();
    puts("View state persistence tests passed");
    return 0;
}
