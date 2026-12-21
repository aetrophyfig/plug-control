/* Plug Control - Amazon/Alexa logic, independent of Windows so it can be tested elsewhere.
   All network access goes through pc_platform.http; all engine work runs on one worker thread. */
#ifndef PC_ENGINE_H
#define PC_ENGINE_H
#include <stdint.h>
#include <stddef.h>
#include "pc_core.h"

#define PC_MAXH 16
typedef struct {
    const char *method, *host, *path;
    const char *hn[PC_MAXH], *hv[PC_MAXH];
    int nh;
    const char *body;
    size_t body_len;
    int timeout_ms;
} pc_http_req;

typedef struct {
    int status;          /* HTTP status; 0 when no response arrived */
    sbuf body;
    char **setc;         /* Set-Cookie header values */
    int nsetc;
    char *location;      /* Location header, or NULL */
} pc_http_resp;
void pc_resp_init(pc_http_resp *r);
void pc_resp_free(pc_http_resp *r);
void pc_resp_add_setcookie(pc_http_resp *r, const char *v);

typedef struct {
    void *ctx;
    int (*http)(void *ctx, const pc_http_req *rq, pc_http_resp *rs); /* 1 = got a response, 0 = transport error. Must NOT follow redirects. */
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
    void (*changed)(void *ctx);                 /* model changed: redraw (may be called with the lock NOT held) */
    void (*wake)(void *ctx);                    /* a job was queued */
    uint64_t (*mono_ms)(void *ctx);
    double (*wall_ms)(void *ctx);               /* milliseconds since 1970 */
    void (*sleep_ms)(void *ctx, unsigned ms);
    int (*random)(void *ctx, uint8_t *buf, size_t n);
    int (*read_file)(void *ctx, const char *name, sbuf *out);          /* data folder; 1 = ok */
    int (*write_file)(void *ctx, const char *name, const char *data, size_t n);
    int (*delete_file)(void *ctx, const char *name);
    void (*log)(void *ctx, const char *line);   /* only step names, counts, device names: never cookies/tokens */
    void (*local_now)(void *ctx, int *daykey, int *minute);   /* local date (yyyymmdd) and minute of the day; NULL = no clock-time rules */
} pc_platform;

enum { PH_STARTING, PH_SIGNED_OUT, PH_READY, PH_OFFLINE, PH_SIGNING_IN };

#define PC_MAXP 32
#define PC_MAXE 32
typedef struct {
    char id[80], gql[160], name[128];
    int on;          /* 1 on, 0 off, -1 unknown */
    int reachable;   /* 0 = Alexa says not responding */
    int sending;
    int pending_on;  /* while sending: the state the newest press asked for */
    char msg[192];   /* last result / error for this plug, shown under its name */
    char label[128]; /* name shown in the panel and pop-ups: the user's own name for it, or the Alexa name */
    int hidden;      /* not shown in the panel */
    int dot;         /* tray icon gets a dot while this plug is on */
    int auto_min;    /* turn off after it has been on this many minutes (0 = never) */
    int off_at;      /* turn off at this minute of the day if on (-1 = never) */
    uint64_t on_since;   /* mono ms when it was seen turning on (0 = off or unknown) */
    uint64_t auto_try;   /* mono ms of the last automatic turn-off */
    int auto_due;        /* a time-of-day turn-off that hasn't worked yet: tries left */
} pc_plug;
typedef struct {
    char serial[80], type[48], customer[80], name[128], family[48];
    char label[128];     /* the user's own name for it, or the Alexa name */
    int online;
    int volume;          /* 0-100, -1 unknown */
    uint64_t vol_at;     /* mono ms when the volume above was last read or set by us, 0 = not trusted */
    int muted;
    int vsending;        /* a volume change for this Echo is queued or retrying */
    char vmsg[160];      /* last volume / player problem for this Echo */
    int np_state;        /* now playing: 0 nothing, 1 playing, 2 paused */
    char np_title[160], np_artist[160], np_source[64], np_art[400];
    int np_pp, np_next, np_prev;   /* which player buttons Amazon allows */
    int np_sending;      /* a player command is queued or retrying */
    char np_tgt[6][80], np_tgt_type[6][48];   /* other devices in the same playback session, group first */
    int np_tgt_cluster[6];
    int np_ntgt;
} pc_echo;
enum { PC_PLAY = 1, PC_PAUSE, PC_NEXT, PC_PREV };
enum { PC_TOAST_INFO = 0, PC_TOAST_PROBLEM, PC_TOAST_VOLUME, PC_TOAST_ON, PC_TOAST_OFF };   /* ON / OFF: a plug is being switched (green / red) */
#define PC_HOTKEYS 6     /* plug toggle keys */
#define PC_NKEYS (PC_HOTKEYS + 3)   /* toggles, then knob left, knob right, knob press */
#define PC_MAXV 4        /* volume sliders at most */
typedef struct {
    int phase;
    char status[256];            /* text for PH_OFFLINE / problems */
    pc_plug plugs[PC_MAXP]; int nplugs;
    pc_echo echos[PC_MAXE]; int nechos;
    char echo_sel[80];           /* serial chosen by the user, "" = default */
    char echo_used[128];         /* name of the Echo that commands go through */
    char echo_used_serial[80];
    int vol_echo[PC_MAXV];       /* volume sliders: indexes into echos[] (chosen ones, or the command Echo) */
    int nvol;
    int vol_linked;              /* moving one slider moves them all */
    uint64_t volume_read_at;     /* mono ms of the last volume read */
    unsigned settings_seq;       /* bumped when the settings were read or changed */
    unsigned toast_seq;          /* bumped for every new pop-up message (hotkeys, knob) */
    int toast_kind;              /* PC_TOAST_* */
    char toast_text[96];         /* the message, or the Echo's name for a volume pop-up */
    int toast_from, toast_to;    /* volume pop-up: the volume now and where it is going, -1 = still reading */
    uint64_t last_state_ok;      /* mono ms of last successful status check, 0 = never */
    uint64_t state_pause_until;  /* mono ms: no status checks before this */
    char login_error[256];
    int login_done;              /* set when a sign-in finished successfully */
    unsigned version;            /* bumped on every change */
} pc_model;

enum { J_NONE, J_STARTUP, J_STATES, J_SEND, J_RELOAD, J_LOGIN, J_SIGNOUT, J_REFRESH_IF_OLD, J_SAVE_ECHO, J_SAVE_ORDER, J_VOLUME, J_READ_VOLUME, J_SAVE_VOLSET, J_NOWPLAYING, J_MEDIA, J_TOGGLE, J_KNOB_PP, J_SAVE_SETTINGS };
typedef struct {
    int type; char plug_id[80]; int on; char *text;
    uint64_t not_before;   /* commands: not before this mono ms (retry after a refusal) */
    uint64_t first_ms;     /* commands: when the first try went out, 0 = not tried yet */
    int tries;
    int hot;               /* started by a hotkey: a failure also shows a pop-up */
} pc_job;

typedef struct pc_engine pc_engine;
pc_engine *pc_engine_new(const pc_platform *p);
void pc_engine_free(pc_engine *e);

/* thread-safe calls (any thread) */
void pc_post(pc_engine *e, int type);                       /* duplicates of the same type are merged */
void pc_post_send(pc_engine *e, const char *plug_id, int on); /* newer press for the same plug replaces the queued one */
void pc_post_login(pc_engine *e, const char *pasted_url);
void pc_post_volume(pc_engine *e, const char *serial, int volume); /* 0-100 for one Echo; a newer value replaces a queued one */
void pc_post_volumes(pc_engine *e, const char *const *serials, int n, int volume); /* the same volume on several (linked sliders), in one request */
void pc_set_volume_echos(pc_engine *e, const char *const *serials, int n); /* which Echos get a volume slider (n = 0: the command Echo) */
void pc_set_volume_linked(pc_engine *e, int on);
/* everything the Settings window shows */
typedef struct { char id[80], name[128], label[128]; int hidden, dot, auto_min, off_at; } pc_plugset;
typedef struct { char serial[80], name[128], label[128]; int online, slider; } pc_echoset;
typedef struct {
    char echo_sel[80];                         /* "" = automatic */
    int vol_linked, show_np;
    pc_plugset plugs[PC_MAXP]; int nplugs;     /* the current plugs, in panel order */
    pc_echoset echos[PC_MAXE]; int nechos;     /* slider = has a volume slider (at most PC_MAXV, kept in their order) */
    char hk_plug[PC_HOTKEYS][128];             /* plug (Alexa name) for each toggle key; "" = unused */
    int hk_key[PC_NKEYS];                      /* virtual key | (MOD_ flags << 8); 0 = no key */
    char knob_name[128];                       /* Echo name for the knob */
    int knob_step;
    int auto_update;                           /* look for a new version on GitHub and install it */
    int toast_on, toast_len, toast_sound;      /* toast_len: 0 short, 1 normal, 2 long */
    int theme;                                 /* 0 follow Windows, 1 light, 2 dark */
    int poll_s;                                /* plug status check, seconds (5-60) */
    int gap_ms;                                /* wait between commands (1500-5000) */
    int debug_log;
} pc_settings;
void pc_get_settings(pc_engine *e, pc_settings *s);
void pc_apply_settings(pc_engine *e, const pc_settings *s);   /* updates everything now and saves settings.json */

/* keypad: F16-F19 toggle a plug (checks its status first), the knob steps one Echo's volume, its press plays / pauses */
int  pc_hotkey_plug(pc_engine *e, int idx, char *out, size_t sz);   /* plug name for toggle key idx, 0 = key unused */
void pc_hotkey_toggle(pc_engine *e, int idx);
void pc_knob_turn(pc_engine *e, int dir);                           /* -1 down, +1 up; quick turns are gathered into one change */
void pc_knob_press(pc_engine *e);                                   /* checks what the knob's Echo is playing, then pauses or plays */
int  pc_busy(pc_engine *e);                                         /* a command is queued or on its way (an update waits for this) */
void pc_post_media(pc_engine *e, const char *serial, int cmd);     /* PC_PLAY / PC_PAUSE / PC_NEXT / PC_PREV */
int  pc_get_art(pc_engine *e, const char *url, unsigned char **data, size_t *n);  /* cover picture, if downloaded: caller frees */
void pc_snapshot(pc_engine *e, pc_model *out);
int  pc_login_url(pc_engine *e, char *out, size_t outsz);   /* new sign-in attempt; returns 0 on failure */
void pc_set_order(pc_engine *e, const char *const *ids, int n);  /* new plug order: applied now, saved on the worker */
void pc_set_echo(pc_engine *e, const char *serial);          /* updates the model now, saves on the worker */
int  pc_looks_like_login_url(const char *s);

/* worker thread */
int  pc_next_job(pc_engine *e, pc_job *job, uint64_t *wait_ms); /* 1 = job returned; 0 = wait (wait_ms 0 = until woken) */
void pc_run_job(pc_engine *e, pc_job *job);                     /* also frees job->text */

/* rate test: one status request with no automatic retry; reports exactly what Amazon answered */
enum { PROBE_OK = 1, PROBE_EMPTY, PROBE_THROTTLED, PROBE_NET, PROBE_AUTH, PROBE_BAD };
typedef struct { int result, http, powered, nerr, renewed; char detail[160]; } pc_probe;
int pc_probe_states(pc_engine *e, pc_probe *out);
int pc_probe_command(pc_engine *e, const char *plug_name, int on, pc_probe *out);
int pc_probe_command_via(pc_engine *e, const char *plug_name, int on, const char *echo_name, pc_probe *out);  /* echo_name NULL = usual Echo */
int pc_read_plug(pc_engine *e, const char *plug_name);   /* 1 on, 0 off, -1 unknown, -2 not responding */

/* updates: version compare and the update/latest.json file on GitHub */
int pc_ver_cmp(const char *a, const char *b);   /* <0, 0, >0 like strcmp; "1.10.0" > "1.9.2" */
int pc_parse_update(const char *json, char *ver, size_t vsz, char *file, size_t fsz, char *sha, size_t ssz, long *size);   /* 1 = valid */

/* constants shared with tests */
extern const char *PC_DEVICE_QUERY;
#define PC_DEFAULT_ECHO "AE Trophy Alexa"

#endif
