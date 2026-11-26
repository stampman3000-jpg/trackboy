#ifndef TRACKERBOY_VIEW_STATE_H
#define TRACKERBOY_VIEW_STATE_H

#include <stddef.h>
#include <stdint.h>

#define TB_VIEW_MAX_PROJECTS 16
#define TB_VIEW_MAX_TRACKS   32
#define TB_VIEW_KEY_CAP      64

typedef struct TbProjectView {
    char     key[TB_VIEW_KEY_CAP];
    uint8_t  col_scroll;
    uint8_t  row_scroll;
    uint8_t  col_width[TB_VIEW_MAX_TRACKS]; /* 0 = compact, 1 = wide */
    uint32_t collapsed_mask;                /* bit (1u << mpc_col) = collapsed */
} TbProjectView;

typedef struct TbViewStore {
    char          path[256];
    uint32_t      count;
    TbProjectView entry[TB_VIEW_MAX_PROJECTS];
} TbViewStore;

/* Build canonical project key from optional project name and bridge epoch. */
void tb_view_make_key(const char *project_name, uint32_t epoch, char *out, size_t cap);

/* Populate a TbProjectView with sensible defaults for an unknown project. */
void tb_view_defaults(TbProjectView *v, const char *key);

/* Initialize store, resolving persistence path (env TB_VIEW_STATE_PATH or default)
 * and loading any previously saved project views. */
void tb_view_store_init(TbViewStore *store, const char *path_override);

/* Look up a project view by key; fills sensible defaults and returns 0 if unknown,
 * returns 1 if restored from saved state. */
int tb_view_store_get(const TbViewStore *store, const char *key, TbProjectView *out);

/* Insert or update a project view (MRU eviction when full) and persist to disk. */
int tb_view_store_put(TbViewStore *store, const TbProjectView *view);

/* Explicit disk load/save helpers (atomic temp-file + rename). */
int tb_view_store_load(TbViewStore *store);
int tb_view_store_save(const TbViewStore *store);

/* Per-track collapse and column-width helpers. */
int  tb_view_is_collapsed(const TbProjectView *v, uint32_t mpc_col);
void tb_view_set_collapsed(TbProjectView *v, uint32_t mpc_col, int collapsed);
int  tb_view_col_width(const TbProjectView *v, uint32_t mpc_col);
void tb_view_set_col_width(TbProjectView *v, uint32_t mpc_col, int width);

#endif
