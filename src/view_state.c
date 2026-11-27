#define _POSIX_C_SOURCE 200809L
#include "view_state.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void sanitize_key(const char *in, char *out, size_t cap) {
    if (!out || cap < 2) return;
    size_t j = 0;
    if (in) {
        for (size_t i = 0; in[i] && j + 1 < cap; ++i) {
            unsigned char ch = (unsigned char)in[i];
            if (ch == '\r' || ch == '\n' || ch == '\t' || ch == '|') continue;
            if (ch >= 0x20 && ch < 0x7f) out[j++] = (char)ch;
        }
    }
    while (j > 0 && out[j - 1] == ' ') j--;
    out[j] = '\0';
}

void tb_view_make_key(const char *project_name, uint32_t epoch, char *out, size_t cap) {
    if (!out || cap < 2) return;
    char clean[TB_VIEW_KEY_CAP];
    sanitize_key(project_name, clean, sizeof clean);
    if (clean[0]) {
        snprintf(out, cap, "proj:%s", clean);
    } else if (epoch > 0) {
        snprintf(out, cap, "epoch:%u", epoch);
    } else {
        snprintf(out, cap, "default");
    }
}

void tb_view_defaults(TbProjectView *v, const char *key) {
    if (!v) return;
    memset(v, 0, sizeof *v);
    if (key) sanitize_key(key, v->key, sizeof v->key);
}

static void resolve_default_path(char *out, size_t cap) {
    const char *env = getenv("TB_VIEW_STATE_PATH");
    if (env && *env) {
        snprintf(out, cap, "%s", env);
        return;
    }
    const char *mpc_dir = "/media/EOS_DIGITAL/VST2 Plugins/Stampman3000 - VST - TrackBoy";
    if (access(mpc_dir, W_OK) == 0) {
        snprintf(out, cap, "%s/view_state.conf", mpc_dir);
        return;
    }
    const char *home = getenv("HOME");
    if (home && *home && access(home, W_OK) == 0) {
        snprintf(out, cap, "%s/.trackboy-view.conf", home);
        return;
    }
    snprintf(out, cap, "/tmp/trackboy-view.conf");
}

void tb_view_store_init(TbViewStore *store, const char *path_override) {
    if (!store) return;
    memset(store, 0, sizeof *store);
    if (path_override && *path_override) {
        snprintf(store->path, sizeof store->path, "%s", path_override);
    } else {
        resolve_default_path(store->path, sizeof store->path);
    }
    (void)tb_view_store_load(store);
}

int tb_view_store_get(const TbViewStore *store, const char *key, TbProjectView *out) {
    if (!out) return 0;
    tb_view_defaults(out, key);
    if (!store || !key || !*key) return 0;
    char clean[TB_VIEW_KEY_CAP];
    sanitize_key(key, clean, sizeof clean);
    for (uint32_t i = 0; i < store->count; ++i) {
        if (strcmp(store->entry[i].key, clean) == 0) {
            *out = store->entry[i];
            return 1;
        }
    }
    return 0;
}

int tb_view_store_put(TbViewStore *store, const TbProjectView *view) {
    if (!store || !view || !view->key[0]) return 0;
    TbProjectView copy = *view;
    sanitize_key(view->key, copy.key, sizeof copy.key);
    if (!copy.key[0]) return 0;

    int found = -1;
    for (uint32_t i = 0; i < store->count; ++i) {
        if (strcmp(store->entry[i].key, copy.key) == 0) {
            found = (int)i;
            break;
        }
    }
    if (found >= 0) {
        /* Move to index 0 (MRU). */
        for (int i = found; i > 0; --i) store->entry[i] = store->entry[i - 1];
        store->entry[0] = copy;
    } else {
        uint32_t limit = store->count < TB_VIEW_MAX_PROJECTS ? store->count : TB_VIEW_MAX_PROJECTS - 1;
        for (uint32_t i = limit; i > 0; --i) store->entry[i] = store->entry[i - 1];
        store->entry[0] = copy;
        if (store->count < TB_VIEW_MAX_PROJECTS) store->count++;
    }
    return tb_view_store_save(store);
}

static int parse_line(const char *line, TbProjectView *out) {
    /* Format: key|col_scroll|row_scroll|collapsed_hex|widths_32_digits */
    const char *p1 = strchr(line, '|');
    if (!p1 || p1 == line) return 0;
    const char *p2 = strchr(p1 + 1, '|');
    if (!p2) return 0;
    const char *p3 = strchr(p2 + 1, '|');
    if (!p3) return 0;
    const char *p4 = strchr(p3 + 1, '|');
    if (!p4) return 0;

    TbProjectView v;
    memset(&v, 0, sizeof v);
    size_t klen = (size_t)(p1 - line);
    if (klen >= sizeof v.key) klen = sizeof v.key - 1;
    memcpy(v.key, line, klen);
    v.key[klen] = '\0';
    sanitize_key(v.key, v.key, sizeof v.key);
    if (!v.key[0]) return 0;

    unsigned cs = 0, rs = 0;
    unsigned long cm = 0;
    if (sscanf(p1 + 1, "%u|%u|%lx", &cs, &rs, &cm) != 3) return 0;
    v.col_scroll = (uint8_t)(cs < TB_VIEW_MAX_TRACKS ? cs : 0);
    v.row_scroll = (uint8_t)(rs < 4 ? rs : 0);
    v.collapsed_mask = (uint32_t)cm;

    const char *w = p4 + 1;
    for (int i = 0; i < TB_VIEW_MAX_TRACKS && w[i] && w[i] != '\n' && w[i] != '\r'; ++i) {
        v.col_width[i] = (uint8_t)(w[i] == '1' ? 1 : 0);
    }
    *out = v;
    return 1;
}

int tb_view_store_load(TbViewStore *store) {
    if (!store || !store->path[0]) return 0;
    FILE *fp = fopen(store->path, "r");
    if (!fp) return 0;
    store->count = 0;
    char line[256];
    while (fgets(line, sizeof line, fp) && store->count < TB_VIEW_MAX_PROJECTS) {
        if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
        TbProjectView v;
        if (parse_line(line, &v)) {
            store->entry[store->count++] = v;
        }
    }
    fclose(fp);
    return 1;
}

int tb_view_store_save(const TbViewStore *store) {
    if (!store || !store->path[0]) return 0;
    char tmp[280];
    snprintf(tmp, sizeof tmp, "%s.tmp.%ld", store->path, (long)getpid());
    FILE *fp = fopen(tmp, "w");
    if (!fp) return 0;
    fprintf(fp, "# TrackBoy per-project view state v1\n");
    for (uint32_t i = 0; i < store->count; ++i) {
        const TbProjectView *v = &store->entry[i];
        char widths[TB_VIEW_MAX_TRACKS + 1];
        for (int t = 0; t < TB_VIEW_MAX_TRACKS; ++t) {
            widths[t] = v->col_width[t] ? '1' : '0';
        }
        widths[TB_VIEW_MAX_TRACKS] = '\0';
        fprintf(fp, "%s|%u|%u|%08x|%s\n",
                v->key, (unsigned)v->col_scroll, (unsigned)v->row_scroll,
                (unsigned)v->collapsed_mask, widths);
    }
    if (fclose(fp) != 0) {
        unlink(tmp);
        return 0;
    }
    if (rename(tmp, store->path) != 0) {
        unlink(tmp);
        return 0;
    }
    return 1;
}

int tb_view_is_collapsed(const TbProjectView *v, uint32_t mpc_col) {
    if (!v || mpc_col >= TB_VIEW_MAX_TRACKS) return 0;
    return (v->collapsed_mask & (UINT32_C(1) << mpc_col)) != 0;
}

void tb_view_set_collapsed(TbProjectView *v, uint32_t mpc_col, int collapsed) {
    if (!v || mpc_col >= TB_VIEW_MAX_TRACKS) return;
    if (collapsed) v->collapsed_mask |= (UINT32_C(1) << mpc_col);
    else v->collapsed_mask &= ~(UINT32_C(1) << mpc_col);
}

int tb_view_col_width(const TbProjectView *v, uint32_t mpc_col) {
    if (!v || mpc_col >= TB_VIEW_MAX_TRACKS) return 0;
    return v->col_width[mpc_col] != 0;
}

void tb_view_set_col_width(TbProjectView *v, uint32_t mpc_col, int width) {
    if (!v || mpc_col >= TB_VIEW_MAX_TRACKS) return;
    v->col_width[mpc_col] = (uint8_t)(width ? 1 : 0);
}
