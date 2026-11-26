#ifndef TRACKERBOY_EXT_H
#define TRACKERBOY_EXT_H

#include <stddef.h>
#include <stdint.h>

typedef struct TbEngine TbEngine;
typedef struct TbClock TbClock;
typedef struct TbStep TbStep;
typedef struct TbTrack TbTrack;
typedef struct TbGroup TbGroup;
typedef struct TbMpcExt TbMpcExt;
typedef struct TbMpcExtSnap TbMpcExtSnap;
typedef struct TbMpcLane TbMpcLane;

typedef size_t (*TbSaveLegacyFn)(const TbEngine *engine, char *out, size_t cap, int include_extra);
typedef int (*TbLoadLegacyFn)(TbEngine *engine, const char *text, size_t len);

/* Optional engine extension hooks (default no-op in core builds). */
typedef struct TbExtHooks {
    void (*init)(TbEngine *engine);
    void (*destroy)(TbEngine *engine);
    void (*on_stop)(TbEngine *engine);
    void (*on_select_pattern)(TbEngine *engine, int slot, int preserve_clock, int frame);
    const TbStep *(*play_step)(const TbEngine *engine, int track, int row,
                               double nominal, double duration,
                               const TbTrack **velocity_track);
    void (*on_source_boundary)(TbEngine *engine, int track, long long k, double dur);
    void (*on_hit)(TbEngine *engine, int track, TbGroup *group, double at);
    void (*on_process_stopped)(TbEngine *engine, const TbClock *clock);
    void (*on_process_invalid)(TbEngine *engine);
    void (*on_process_seek)(TbEngine *engine, const TbClock *clock);
    void (*on_process_block)(TbEngine *engine, const TbClock *clock, int was_running);
    /* Return 1 if the extension dispatched the span, 0 to run core span(). */
    int (*process_span)(TbEngine *engine, double start, double end,
                        double base, double spb, int frames);
    /* State persistence hooks. */
    size_t (*save_ext)(const TbEngine *engine, char *out, size_t cap,
                       TbSaveLegacyFn save_legacy);
    int (*save_extra)(const TbEngine *engine, uint8_t out4[4]);
    int (*load_ext)(TbEngine *engine, const char *text, size_t len,
                    TbLoadLegacyFn load_legacy);
    void (*on_load_legacy)(TbEngine *engine, int has_extra, const uint8_t extra4[4]);
} TbExtHooks;

/* Core engine callbacks exposed for extension modules. */
int tb_core_select_pattern_ex(TbEngine *engine, int slot, int preserve_clock, int frame);
int tb_core_release(TbEngine *engine, int track, int frame);
int tb_core_offset_for(double at, double start, double base, double spb, int frames);
double tb_core_swung_grid(long long k, double dur, int swing);
double tb_core_step_time(const TbEngine *engine, int track, long long k, double dur, int swing);
int tb_core_step_condition(const TbStep *step, long long cycle);
void tb_core_boundary(TbEngine *engine, int track, long long k, double at, double dur, int frame);
void tb_core_hit(TbEngine *engine, int track, double at, int frame);
void tb_core_span(TbEngine *engine, double start, double end, double base, double spb, int frames);

/* Adapter context passed to optional UI/native extension hooks. */
typedef struct TbAdapterCtx {
    TbEngine *engine;
    TbMpcExt *mpc_ext;
    TbMpcExtSnap *mpc_snap;
    int *mpc_playing;
    double *mpc_ppq;
    uint64_t *frames;
    int *bar_valid;
    double *bar_start;
    int *time_sig_numerator;
    int *time_sig_denominator;
    uint64_t *changed;
    uint64_t changed_all;
    int *range_active;
    void *adapter;
    void (*audition_off)(void *adapter);
    void (*note_name)(int note, char *buf, int n);
    void (*switch_native_pattern)(void *adapter, int slot);
    const TbMpcLane *(*get_native_slot_lane)(void *adapter, int slot, int track);
} TbAdapterCtx;

typedef struct TbAdapterExtHooks {
    void *(*create)(TbAdapterCtx *ctx);
    void (*destroy)(void *ui);
    int (*set_param)(void *ui, TbAdapterCtx *ctx, const char *key, int value);
    int (*get_param)(void *ui, TbAdapterCtx *ctx, const char *key, char *buf, int n);
    void (*header_badges)(void *ui, const TbAdapterCtx *ctx, int track,
                          int *out_source, int *out_target);
    void (*on_song_pos)(void *ui, TbAdapterCtx *ctx, double ppq, double bpm,
                        int playing, int frames, int native);
    void (*on_native_sync)(void *ui, TbAdapterCtx *ctx, int context_reset);
    void (*on_native_edit)(void *ui, TbAdapterCtx *ctx, int track, int step, int cleared_track);
    int (*get_clean_lane)(void *ui, const TbAdapterCtx *ctx, int track, TbMpcLane *out);
    void (*on_load_state)(void *ui, TbAdapterCtx *ctx);
    int (*next_changed)(void *ui, char *key, int n);
} TbAdapterExtHooks;

/* Link-time hook providers (no-op in core, experimental impl in lab). */
const TbExtHooks *tb_ext_hooks_get(void);
const TbAdapterExtHooks *tb_adapter_ext_hooks_get(void);

#endif
