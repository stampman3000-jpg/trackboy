#ifndef TRACKERBOY_MPC_EXT_CLIENT_H
#define TRACKERBOY_MPC_EXT_CLIENT_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

#define TB_MPC_EXT_SOCK_DEFAULT "/run/mpc-ext.sock"
#define TB_MPC_EXT_MAX_COLS     32  /* dynamic project track columns (scrolled in 8-col window) */
#define TB_MPC_EXT_MAX_TRACKS   32  /* MPC tracks inspected per poll */
#define TB_MPC_EXT_MAX_VOICES   4   /* 4-voice polyphonic packing per step inside 1 column */
#define TB_MPC_EXT_MAX_STEPS    128 /* matches TB_STEPS */
#define TB_MPC_EXT_MAX_NOTES    2048 /* matches bridge CB_MAX_READ_NOTES */
#define TB_MPC_EXT_BATCH_LIMIT  512  /* matches bridge CB_MAX_BATCH_NOTES */
#define TB_MPC_EXT_MAX_SELF     64  /* cached host-track notes for ghost-note guard */
#define TB_MPC_EXT_WRITE_Q      128 /* async write FIFO slots (fits 32-track SET_LEN + REPLACE_CLIP switches) */
#define TB_MPC_EXT_NOTE_POOL    16384 /* pre-allocated ring for malloc-free REPLACE_CLIP/REGION queuing */

#define TB_MPC_VIEW_ONLY_LEN    1u  /* clip length > TB_MPC_EXT_MAX_STEPS or note at/past boundary */
#define TB_MPC_VIEW_ONLY_NOTES  2u  /* bridge reported more notes than read buffer capacity */

typedef struct TbMpcRawNote {
    int64_t tick;
    int64_t length;
    uint8_t note;
    uint8_t vel;
    uint8_t prob;
} TbMpcRawNote;

typedef enum {
    TB_MPC_OP_REPLACE        = 1,
    TB_MPC_OP_CLEAR          = 2,
    TB_MPC_OP_SET_LEN        = 3,
    TB_MPC_OP_REPLACE_CLIP   = 4,
    TB_MPC_OP_REPLACE_REGION = 5,
    TB_MPC_OP_PLAY_TOGGLE    = 6
} TbMpcOpKind;

typedef struct TbMpcWriteOp {
    TbMpcOpKind  kind;
    uint32_t     seq;
    uint32_t     col;
    uint32_t     row;
    uint32_t     if_epoch;
    int32_t      del_note; /* -1 = any note, else 0..127 */
    int64_t      del_t0;
    int64_t      del_t1;   /* del_t1 > del_t0 to delete */
    int64_t      len_ticks;/* for TB_MPC_OP_SET_LEN */
    uint8_t      add_count;/* 0..TB_MPC_EXT_MAX_VOICES (for TB_MPC_OP_REPLACE) */
    TbMpcRawNote add[TB_MPC_EXT_MAX_VOICES];
    uint32_t      batch_count; /* for TB_MPC_OP_REPLACE_CLIP / REPLACE_REGION */
    uint32_t      pool_off;    /* start index inside TbMpcExt::note_pool */
} TbMpcWriteOp;

typedef struct TbMpcVoice {
    int16_t  note;       /* 0..127 or -1 (rest) */
    uint16_t gate;       /* 1..3200 percent of a 16th step (up to 32 steps) */
    uint8_t  velocity;   /* 1..127 (0 if rest) */
    uint8_t  prob;       /* 0..100 */
    int8_t   timing;     /* -50..+50 percent of a 16th step */
    uint8_t  timing_set; /* 1 if non-zero micro-timing offset */
    int16_t  tick_off;   /* exact signed sub-step offset in ticks (-120..+119) */
    uint16_t len_ticks;  /* exact note length in 960 PPQ ticks when known (0 = derive from gate) */
} TbMpcVoice;

typedef struct TbMpcCell {
    uint8_t    count;    /* 0..TB_MPC_EXT_MAX_VOICES (4) */
    uint8_t    overflow; /* simultaneous notes on this step beyond 4-voice cap */
    TbMpcVoice voice[TB_MPC_EXT_MAX_VOICES];
} TbMpcCell;

typedef struct TbMpcLane {
    int      valid;          /* 1 if mapped to an MPC track */
    uint32_t mpc_col;        /* MPC MpcClipLanes column index (0-based) */
    uint8_t  has_clip;       /* 1 if a native clip exists at (mpc_col, row) */
    uint8_t  length;         /* 1..TB_MPC_EXT_MAX_STEPS native clip length in 16th steps */
    uint8_t  view_only;      /* bitmask: TB_MPC_VIEW_ONLY_* when clip can't be losslessly represented */
    uint8_t  follows_sequence; /* row 0 with no independent track loop */
    uint32_t state;          /* native MPC clip playback state */
    uint32_t note_count;     /* total notes in native clip */
    uint32_t overflow;       /* notes dropped because >4 simultaneous hits on one step */
    char     track_type[12]; /* "drum", "plugin", "keygroup", "midi", "cv", ... */
    char     track_name[32]; /* display label (Track name or Plugin name) */
    TbMpcCell step[TB_MPC_EXT_MAX_STEPS];
} TbMpcLane;

typedef struct TbMpcSelfNote {
    int64_t tick;
    uint8_t note;
    uint8_t vel;
} TbMpcSelfNote;

typedef struct TbMpcExtSnap {
    int      connected;     /* 1 if /run/mpc-ext.sock answered HELLO ready=1 */
    uint32_t proto;         /* bridge protocol version (1 or 2) */
    uint32_t epoch;         /* project epoch (bumps on project load/new) */
    uint32_t rev;           /* monotonic change counter from bridge */
    uint32_t mpc_cols;      /* total columns reported by MPC */
    uint32_t mpc_rows;      /* total rows reported by MPC */
    int32_t  sel_col;       /* currently selected MPC column (-1 if none) */
    int32_t  sel_row;       /* currently selected MPC row */
    uint32_t row;           /* mirrored row: 0 = Main/Seq (live row), 1..7 = Clip Matrix */
    uint32_t row_clips;     /* count of existing clips on this row (excluding skipped tracks) */
    uint32_t lane_count;    /* number of populated entries in lane[] (0..TB_MPC_EXT_MAX_COLS) */
    uint32_t total_overflow;/* sum of overflow notes (>4 voices/step) across all tracks */
    char     fw[24];        /* firmware string e.g. "3.10.1.12" */
    char     project_name[48]; /* optional project name from HELLO (empty if absent) */
    int64_t  self_len_ticks;/* host TrackBoy track length in ticks (for ghost-note filter) */
    uint32_t self_note_count;
    TbMpcSelfNote self_note[TB_MPC_EXT_MAX_SELF];
    TbMpcLane lane[TB_MPC_EXT_MAX_COLS];
} TbMpcExtSnap;

typedef struct {
    int      valid;      /* 1 if bridge advertises 'focus' and FOCUS succeeded */
    uint32_t mode;       /* EngineMode current screen/mode ID */
    int32_t  modal;      /* active JUCE modal component count (0 = none) */
    int32_t  col;        /* current track col (-1 if unknown) */
    uint32_t epoch;      /* project epoch */
    uint64_t ts_ms;      /* CLOCK_MONOTONIC ms when sampled */
    char     plugin[32]; /* current track plugin name (empty if non-plugin) */
} TbMpcFocus;

typedef struct TbMpcExt {
    pthread_mutex_t lock;
    pthread_mutex_t q_lock;
    pthread_cond_t  wake_cond;
    pthread_t       thread;
    atomic_int      running;
    atomic_int      active;      /* 1 when connected + ready */
    atomic_int      has_focus;   /* 1 when bridge advertises 'focus' capability */
    atomic_uint     generation;     /* increments only when snapshot content changes */
    atomic_uint     pending_writes; /* queued + in-flight writes awaiting readback */
    atomic_uint     write_seq;      /* monotonic counter incremented on each queued/coalesced write */
    atomic_uint     snap_write_seq; /* highest write_seq reflected in snap after a successful poll */
    atomic_uint     target_row;     /* 0 = Main/Seq (live row), 1..7 = Clip Matrix */
    int             threaded;
    int             fd;
    char            sock_path[104];
    TbMpcExtSnap    snap;
    TbMpcFocus      focus;
    TbMpcExtSnap   *poll_scratch;
    TbMpcRawNote   *read_scratch;
    TbMpcRawNote   *write_scratch;
    TbMpcRawNote   *note_pool;
    TbMpcWriteOp    q[TB_MPC_EXT_WRITE_Q];
    unsigned        q_head;
    unsigned        q_count;
    unsigned        pool_head;
    unsigned        pool_used;
} TbMpcExt;

/* Lifecycle: starts low-priority ~5 Hz background poller thread.
 * Safe to call when /run/mpc-ext.sock does not exist (falls back cleanly). */
void tb_mpc_ext_init(TbMpcExt *c);
void tb_mpc_ext_close(TbMpcExt *c);

/* Select which row to mirror: 0 = Main/Seq (used by TrackBoy's P1..P8 bank), 1..7 = Clip Matrix. */
void tb_mpc_ext_set_row(TbMpcExt *c, unsigned row);

/* Queue atomic surgical edits (never blocks on socket I/O; wakes background thread immediately). */
int tb_mpc_ext_queue_replace(TbMpcExt *c, uint32_t col, uint32_t row, uint32_t if_epoch,
                             int32_t del_note, int64_t del_t0, int64_t del_t1,
                             unsigned add_count, const TbMpcRawNote *adds);
int tb_mpc_ext_queue_clear(TbMpcExt *c, uint32_t col, uint32_t row, uint32_t if_epoch);
int tb_mpc_ext_queue_set_len(TbMpcExt *c, uint32_t col, uint32_t row, uint32_t if_epoch,
                             int64_t len_ticks);
int tb_mpc_ext_queue_replace_clip(TbMpcExt *c, uint32_t col, uint32_t row, uint32_t if_epoch,
                                  int64_t del_t0, int64_t del_t1,
                                  const TbMpcRawNote *notes, uint32_t note_count);
int tb_mpc_ext_queue_replace_region(TbMpcExt *c, uint32_t col, uint32_t row, uint32_t if_epoch,
                                    int64_t del_t0, int64_t del_t1,
                                    const TbMpcRawNote *notes, uint32_t note_count);
int tb_mpc_ext_queue_play_toggle(TbMpcExt *c);

/* Lock-free fast checks safe from audio or UI threads. */
int      tb_mpc_ext_active(const TbMpcExt *c);
unsigned tb_mpc_ext_generation(const TbMpcExt *c);
unsigned tb_mpc_ext_pending_writes(const TbMpcExt *c);
int      tb_mpc_ext_writes_synced(const TbMpcExt *c);

/* Non-blocking snapshot copy for UI rendering (uses trylock, never blocks).
 * Returns 1 if snapshot copied and connected, 0 otherwise. */
int tb_mpc_ext_snapshot(TbMpcExt *c, TbMpcExtSnap *out);

/* Non-blocking focus copy (uses trylock, never blocks).
 * Returns 1 if focus was copied and valid, 0 otherwise. */
int tb_mpc_ext_focus(TbMpcExt *c, TbMpcFocus *out);

/* Pure helper exposed for unit testing: packs raw 960 PPQ notes from one clip
 * into 1 fixed column with up to TB_MPC_EXT_MAX_VOICES (4) sorted chord voices per step. */
void tb_mpc_ext_pack_clip(uint32_t mpc_col, int has_clip, uint32_t state,
                          int64_t len_ticks, const TbMpcRawNote *notes,
                          uint32_t note_count, TbMpcLane *out_lane);

/* Euclidean fill of one lane (pure, unit-tested). Pulses are spread over `length` steps and
 * rotated. layer == 0 overwrites the lane (pulse steps get one voice, other steps are cleared).
 * layer != 0 adds the pulse note into a free voice (of TB_MPC_EXT_MAX_VOICES) on each pulse step
 * and leaves every other step and voice alone; a pulse step whose voices are all taken by other
 * notes is skipped. A pulse step that already holds `note` counts as present, not as a skip.
 * Returns the number of skipped steps. *added (optional) receives how many voices were written. */
unsigned tb_mpc_euclid_fill(TbMpcLane *lane, int length, int pulses, int rotate, int note,
                            int velocity, int gate_pct, int layer, unsigned *added);

#endif
