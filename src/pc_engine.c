/* Plug Control - Amazon/Alexa logic. Requests mirror what the working Node version sent
   (alexa-remote2 9.0.0 / alexa-cookie2 5.0.7); see the comments at each request. */
#include "pc_engine.h"
#include "cJSON.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#define UA_API "AppleWebKit PitanguiBridge/2.2.595606.0-[HARDWARE=iPhone14_7][SOFTWARE=17.4.1][DEVICE=iPhone] AlexaRemote/9.0.0"
#define UA_APP "AmazonWebView/Amazon Alexa/2.2.651540.0/iOS/18.3.1/iPhone"
#define UA_WEB "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/103.0.0.0 Safari/537.36"
#define APP_VERSION "2.2.651540.0"
#define OLD_APP_NAME "ioBroker Alexa2"   /* alexa-cookie2 default, used by sign-ins made with the old Node version */
#define NEW_APP_NAME "Plug Control"      /* name for new sign-ins; shows on the Amazon account's device list */
#define BASE_PAGE "amazon.com"           /* alexa-cookie2 baseAmazonPage default */
#define SEND_GAP_MS 1500       /* gap test: the spacing made no difference, so only a short courtesy gap */
#define RETRY_WINDOW_MS 45000  /* gap test: every refused command went through within 26 s when retried every 5-10 s */
static const unsigned RETRY_DELAYS_MS[] = { 5000, 5000, 5000, 10000, 10000, 10000 };
#define STATE_GAP_MS 4500     /* background checks run every 5 s (rate test: no limit found even at ~6/s) */
#define STATE_FAIL_PAUSE_MS 60000
#define STATE_RATE_PAUSE_MS 150000
#define REFRESH_AGE_MS (12.0 * 3600 * 1000)
#define KNOB_DEBOUNCE_MS 450      /* keypad knob: quick turns are gathered; the change goes out this long after the last click */
#define KNOB_FRESH_MS 20000       /* a volume read or set this recent is trusted as the starting point */
#define KNOB_READ_TIMEOUT_MS 4000
#define AUTO_RETRY_MS 120000     /* an automatic turn-off that didn't work is tried again after this */
#define TOGGLE_CACHE_MS 7000      /* if the fresh status check fails, a check this recent still counts */
#define REFRESH_AGE_RUNNING_MS (2.0 * 24 * 3600 * 1000)

enum { R_OK = 0, R_NET = -1, R_AUTH = -2, R_RATE = -3, R_BAD = -4, R_LOGIN = -5 };

const char *PC_DEVICE_QUERY =
    /* a subset of the fields alexa-remote2's getSmarthomeDevicesV2() query asks for */
    "query Endpoints {\n  endpoints {\n    items {\n      endpointId\n      id\n      friendlyName\n"
    "      displayCategories {\n        primary {\n          value\n        }\n      }\n"
    "      legacyAppliance {\n        applianceTypes\n        friendlyName\n        entityId\n        actions\n"
    "        capabilities\n        applianceNetworkState\n      }\n    }\n  }\n}";

static const char *CSRF_PATHS[] = { "/api/language", "/spa/index.html", "/api/devices-v2/device?cached=false",
                                    "/templates/oobe/d-device-pick.handlebars", "/api/strings" };

struct pc_engine {
    pc_platform p;
    cJSON *login;               /* data/login.json, NULL if not signed in */
    cJSON *settings;            /* data/settings.json, never NULL */
    char *cookie, *csrf;
    char page[64], lang[24], api_host[128], app_name[64];
    char li_device_id[160], li_verifier[64], li_serial[40];
    int li_ready;
    pc_model m;
    pc_job q[24];
    int qn;
    uint64_t next_send_ok;
    uint64_t np_last;           /* last now-playing check */
    int np_logged;
    struct { char url[400]; unsigned char *data; size_t n; } art[8];   /* downloaded cover pictures */
    int art_next;
    char vol_sel[PC_MAXV][80];  /* Echos chosen for volume sliders (settings "volumeEchos") */
    int nvol_sel;
    int no_retry;               /* rate test: never repeat a request by itself */
    /* keypad (all under the lock) */
    char hk_plug[PC_HOTKEYS][128];   /* plug names for F16..F19; "" = key unused (settings "hotkeyPlugs") */
    char knob_name[128];             /* Echo the knob controls (settings "knobEcho"); "" or unknown = the command Echo */
    int knob_step;                   /* volume points per knob click (settings "knobStep") */
    int knob_active, knob_wait, knob_from, knob_delta;
    int kpp_n;                       /* knob presses not looked at yet (play / pause) */
    char kpp_serial[80];
    uint64_t np_ok_at;               /* mono ms of the last now-playing check that worked */
    uint64_t knob_last, knob_read_req;
    char klog[160];                  /* a line for the log, written after the lock is released */
    int hk_key[PC_NKEYS];            /* settings "hotkeyKeys" */
    int auto_update, toast_on, toast_len, toast_sound, theme, poll_s, gap_ms, debug_log, show_np;
    struct { char id[80], label[128]; int hidden, dot, auto_min, off_at; } popt[64];   /* settings "plugs" */
    int npopt;
    struct { char serial[80], label[128]; } elab[PC_MAXE];   /* settings "echoLabels" */
    int nelab;
    int eval_day, eval_min, eval_set;   /* when the clock-time rules were last looked at */
    unsigned knob_read_gen, vol_reads;   /* vol_reads counts finished volume reads; vol_read_good = the latest one worked */
    int vol_read_good;
    char knob_serial[80];
    int no_bundle;               /* Amazon refused a joint volume request: send them one by one until restart */
    int running;                 /* type of the job the worker is running now, 0 = none */
};

/* ---------- small helpers ---------- */
static void L(pc_engine *e) { if (e->p.lock) e->p.lock(e->p.ctx); }
static void U(pc_engine *e) { if (e->p.unlock) e->p.unlock(e->p.ctx); }
static uint64_t now(pc_engine *e) { return e->p.mono_ms(e->p.ctx); }
static void notify(pc_engine *e) { if (e->p.changed) e->p.changed(e->p.ctx); }
static void logf_(pc_engine *e, const char *fmt, ...) {
    char buf[4200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (e->p.log) e->p.log(e->p.ctx, buf);
}
#define LOG(...) logf_(e, __VA_ARGS__)

static const char *jstr(const cJSON *o, const char *k) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : NULL;
}
static const cJSON *jget(const cJSON *o, const char *path) {   /* "a.b.c" */
    char key[64];
    const cJSON *cur = o;
    while (cur && *path) {
        size_t n = strcspn(path, ".");
        if (n >= sizeof key) return NULL;
        memcpy(key, path, n); key[n] = 0;
        cur = cJSON_GetObjectItemCaseSensitive(cur, key);
        path += n;
        if (*path == '.') path++;
    }
    return cur;
}
static void set_jstr(cJSON *o, const char *k, const char *v) {
    if (!o) return;
    cJSON *n = cJSON_CreateString(v ? v : "");
    if (!n) return;
    if (cJSON_GetObjectItemCaseSensitive(o, k)) cJSON_ReplaceItemInObjectCaseSensitive(o, k, n);
    else cJSON_AddItemToObject(o, k, n);
}
static void set_jnum(cJSON *o, const char *k, double v) {
    if (!o) return;
    cJSON *n = cJSON_CreateNumber(v);
    if (!n) return;
    if (cJSON_GetObjectItemCaseSensitive(o, k)) cJSON_ReplaceItemInObjectCaseSensitive(o, k, n);
    else cJSON_AddItemToObject(o, k, n);
}
static cJSON *load_json(pc_engine *e, const char *name) {
    sbuf b; sb_init(&b);
    cJSON *j = NULL;
    if (e->p.read_file(e->p.ctx, name, &b) && b.len) j = cJSON_ParseWithLength(b.data, b.len);
    sb_free(&b);
    if (j && !cJSON_IsObject(j)) { cJSON_Delete(j); j = NULL; }
    return j;
}
static int save_json(pc_engine *e, const char *name, const cJSON *j) {
    char *s = cJSON_PrintUnformatted(j);
    if (!s) return 0;
    int ok = e->p.write_file(e->p.ctx, name, s, strlen(s));
    cJSON_free(s);
    if (!ok) LOG("NOTE could not save %s", name);
    return ok;
}
static void set_status(pc_engine *e, int phase, const char *msg) {
    L(e);
    e->m.phase = phase;
    xstrlcpy(e->m.status, msg ? msg : "", sizeof e->m.status);
    e->m.version++;
    U(e);
    notify(e);
}
static void ascii_lower(char *s) { for (; *s; s++) if (*s >= 'A' && *s <= 'Z') *s = (char)(*s - 'A' + 'a'); }
static int ci_cmp(const char *a, const char *b) {
    for (;; a++, b++) {
        int ca = (unsigned char)*a, cb = (unsigned char)*b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb || !ca) return ca - cb;
    }
}

/* ---------- HTTP responses ---------- */
void pc_resp_init(pc_http_resp *r) { r->status = 0; sb_init(&r->body); r->setc = NULL; r->nsetc = 0; r->location = NULL; }
void pc_resp_free(pc_http_resp *r) {
    sb_free(&r->body);
    for (int i = 0; i < r->nsetc; i++) free(r->setc[i]);
    free(r->setc);
    free(r->location);
    pc_resp_init(r);
}
void pc_resp_add_setcookie(pc_http_resp *r, const char *v) {
    char **n = (char **)realloc(r->setc, sizeof(char *) * (size_t)(r->nsetc + 1));
    if (!n) return;
    r->setc = n;
    r->setc[r->nsetc] = xstrdup(v);
    if (r->setc[r->nsetc]) r->nsetc++;
}
static void hdr(pc_http_req *rq, const char *n, const char *v) {
    if (rq->nh < PC_MAXH && n && v && *v) { rq->hn[rq->nh] = n; rq->hv[rq->nh] = v; rq->nh++; }
}
static int do_http(pc_engine *e, const pc_http_req *rq, pc_http_resp *rs) {
    pc_resp_init(rs);
    int ok = e->p.http(e->p.ctx, rq, rs);
    if (!ok) rs->status = 0;
    return ok && rs->status > 0;
}
static int is_rate_text(const char *b) {
    return b && (strstr(b, "ThrottlingException") || strstr(b, "Rate exceeded") || strstr(b, "Too many requests"));
}

/* alexa-remote2 httpsGetCall(): one Alexa API request with the app's headers.
   Differences on purpose: no automatic one-minute retry when Amazon says "too many requests"
   (the caller decides), and HTTP errors with a JSON body count as errors. */
static int api_call(pc_engine *e, const char *host, const char *method, const char *path,
                    const char *body, int timeout, cJSON **out, int *status) {
    char referer[160], origin[160];
    snprintf(referer, sizeof referer, "https://alexa.%s/spa/index.html", e->page);
    snprintf(origin, sizeof origin, "https://alexa.%s", e->page);
    if (out) *out = NULL;
    if (status) *status = 0;
    for (int attempt = 0; attempt < 2; attempt++) {
        pc_http_req rq; memset(&rq, 0, sizeof rq);
        rq.method = method; rq.host = host ? host : e->api_host; rq.path = path;
        rq.body = body; rq.body_len = body ? strlen(body) : 0; rq.timeout_ms = timeout;
        hdr(&rq, "User-Agent", UA_API);
        if (body || (strcmp(method, "GET") != 0 && strcmp(method, "DELETE") != 0))
            hdr(&rq, "Content-Type", "application/json; charset=utf-8");
        hdr(&rq, "Accept", "application/json; charset=utf-8");
        hdr(&rq, "Accept-Language", e->lang);
        hdr(&rq, "Referer", referer);
        hdr(&rq, "Origin", origin);
        hdr(&rq, "csrf", e->csrf);
        hdr(&rq, "Cookie", e->cookie);
        pc_http_resp rs;
        if (!do_http(e, &rq, &rs)) { pc_resp_free(&rs); return R_NET; }
        int st = rs.status;
        if (status) *status = st;
        if (st == 401) { pc_resp_free(&rs); return R_AUTH; }
        if (st == 503 && attempt == 0 && !e->no_retry) { pc_resp_free(&rs); e->p.sleep_ms(e->p.ctx, 750); continue; }
        const char *b = sb_str(&rs.body);
        int rate = is_rate_text(b) || st == 429;
        if (rs.body.len == 0) {
            int r = (st >= 200 && st < 300) ? R_OK : rate ? R_RATE : R_BAD;
            pc_resp_free(&rs);
            return r;
        }
        cJSON *j = cJSON_ParseWithLength(b, rs.body.len);
        pc_resp_free(&rs);
        if (rate) { cJSON_Delete(j); return R_RATE; }
        if (!j || st < 200 || st >= 300) { cJSON_Delete(j); return R_BAD; }
        if (out) *out = j; else cJSON_Delete(j);
        return R_OK;
    }
    return R_BAD;
}

/* alexa-cookie2 request(): follows redirects itself and collects cookies on the way */
static int cookie_request(pc_engine *e, pc_http_req *rq0, char **cookie, pc_http_resp *rs) {
    char host[256], path[2048];
    xstrlcpy(host, rq0->host, sizeof host);
    xstrlcpy(path, rq0->path, sizeof path);
    pc_http_req rq = *rq0;
    for (int hop = 0; hop < 8; hop++) {
        rq.host = host; rq.path = path;
        int ci = -1;
        for (int i = 0; i < rq.nh; i++) if (strcmp(rq.hn[i], "Cookie") == 0) ci = i;
        if (cookie && *cookie && **cookie) {
            if (ci >= 0) rq.hv[ci] = *cookie; else hdr(&rq, "Cookie", *cookie);
        }
        if (!do_http(e, &rq, rs)) return 0;
        if (rs->status >= 300 && rs->status < 400 && rs->location && *rs->location) {
            if (cookie) {
                char *c = add_cookies(*cookie ? *cookie : "", rs->setc, rs->nsetc);
                if (c) { free(*cookie); *cookie = c; }
            }
            const char *loc = rs->location;
            if (strncmp(loc, "https://", 8) == 0 || strncmp(loc, "http://", 7) == 0) {
                const char *h = strstr(loc, "//") + 2;
                size_t hl = strcspn(h, "/?#");
                if (hl >= sizeof host) return 0;
                memcpy(host, h, hl); host[hl] = 0;
                xstrlcpy(path, h[hl] ? h + hl : "/", sizeof path);
                if (path[0] != '/') {           /* "?a=b" -> "/?a=b" */
                    size_t l = strlen(path);
                    if (l + 2 > sizeof path) return 0;
                    memmove(path + 1, path, l + 1);
                    path[0] = '/';
                }
            } else if (loc[0] == '/') {
                xstrlcpy(path, loc, sizeof path);
            } else return 1;   /* odd redirect: hand back as is */
            rq.method = "GET"; rq.body = NULL; rq.body_len = 0;
            pc_resp_free(rs);
            continue;
        }
        return 1;
    }
    return 1;
}

/* ---------- sign-in data ---------- */
static void update_echo_used(pc_engine *e);
static void hotkey_defaults(pc_engine *e);
static void key_defaults(pc_engine *e);
static void apply_opts_locked(pc_engine *e);
static int clampi(int v, int lo, int hi);
static int jnum_set(const cJSON *o, const char *k, int dflt, int lo, int hi) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? clampi(v->valueint, lo, hi) : dflt;
}
static int jbool_set(const cJSON *o, const char *k, int dflt) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsBool(v) ? cJSON_IsTrue(v) : dflt;
}
static void ensure_keypad_settings(pc_engine *e);
static void load_settings(pc_engine *e) {
    cJSON_Delete(e->settings);
    e->settings = load_json(e, "settings.json");
    if (!e->settings) e->settings = cJSON_CreateObject();
    const char *pg = jstr(e->settings, "amazonPage");
    const char *lg = jstr(e->settings, "language");
    const char *sel = jstr(e->settings, "echo");
    L(e);
    xstrlcpy(e->page, pg && *pg ? pg : "amazon.com", sizeof e->page);
    xstrlcpy(e->lang, lg && *lg ? lg : "en-US", sizeof e->lang);
    xstrlcpy(e->m.echo_sel, sel ? sel : "", sizeof e->m.echo_sel);
    e->nvol_sel = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(e->settings, "volumeEchos"))
        if (cJSON_IsString(it) && e->nvol_sel < PC_MAXV) xstrlcpy(e->vol_sel[e->nvol_sel++], it->valuestring, sizeof e->vol_sel[0]);
    e->m.vol_linked = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(e->settings, "volumeLinked"));
    const cJSON *hk = cJSON_GetObjectItemCaseSensitive(e->settings, "hotkeyPlugs");
    if (cJSON_IsArray(hk)) {
        for (int k = 0; k < PC_HOTKEYS; k++) {
            const cJSON *hi = cJSON_GetArrayItem(hk, k);
            xstrlcpy(e->hk_plug[k], cJSON_IsString(hi) && hi->valuestring ? hi->valuestring : "", sizeof e->hk_plug[k]);
        }
    } else hotkey_defaults(e);
    const char *kn = jstr(e->settings, "knobEcho");
    xstrlcpy(e->knob_name, kn ? kn : PC_DEFAULT_ECHO, sizeof e->knob_name);
    const cJSON *ks = cJSON_GetObjectItemCaseSensitive(e->settings, "knobStep");
    e->knob_step = cJSON_IsNumber(ks) && ks->valueint >= 1 && ks->valueint <= 25 ? ks->valueint : 5;
    cJSON_DeleteItemFromObjectCaseSensitive(e->settings, "mutePrev");       /* from 1.8.0, when the knob press muted */
    cJSON_DeleteItemFromObjectCaseSensitive(e->settings, "unmuteVolume");
    const cJSON *kk = cJSON_GetObjectItemCaseSensitive(e->settings, "hotkeyKeys");
    key_defaults(e);
    if (cJSON_IsArray(kk))
        for (int k = 0; k < PC_NKEYS; k++) {
            const cJSON *v = cJSON_GetArrayItem(kk, k);
            if (cJSON_IsNumber(v) && v->valueint >= 0 && v->valueint < 0x10000) e->hk_key[k] = v->valueint;
        }
    #define NUMSET(key, dflt, lo, hi) jnum_set(e->settings, key, dflt, lo, hi)
    #define BOOLSET(key, dflt) jbool_set(e->settings, key, dflt)
    e->auto_update = BOOLSET("autoUpdate", 1);
    e->toast_on = BOOLSET("toasts", 1);
    e->toast_len = NUMSET("toastLength", 1, 0, 2);
    e->toast_sound = BOOLSET("toastSound", 0);
    e->theme = NUMSET("theme", 0, 0, 2);
    e->poll_s = NUMSET("pollSeconds", 5, 5, 60);
    e->gap_ms = NUMSET("commandGapMs", SEND_GAP_MS, 1500, 5000);
    e->debug_log = BOOLSET("debugLog", 0);
    e->show_np = BOOLSET("showNowPlaying", 1);
    #undef NUMSET
    #undef BOOLSET
    e->npopt = 0;
    const cJSON *po;
    cJSON_ArrayForEach(po, cJSON_GetObjectItemCaseSensitive(e->settings, "plugs")) {
        if (!po->string || !cJSON_IsObject(po) || e->npopt >= (int)(sizeof e->popt / sizeof *e->popt)) continue;
        int k = e->npopt++;
        memset(&e->popt[k], 0, sizeof e->popt[k]);
        xstrlcpy(e->popt[k].id, po->string, sizeof e->popt[k].id);
        xstrlcpy(e->popt[k].label, jstr(po, "label"), sizeof e->popt[k].label);
        e->popt[k].hidden = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(po, "hidden"));
        e->popt[k].dot = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(po, "dot"));
        const cJSON *am = cJSON_GetObjectItemCaseSensitive(po, "autoOffMin"), *oa = cJSON_GetObjectItemCaseSensitive(po, "offAt");
        e->popt[k].auto_min = cJSON_IsNumber(am) ? clampi(am->valueint, 0, 24 * 60) : 0;
        e->popt[k].off_at = cJSON_IsNumber(oa) && oa->valueint >= 0 && oa->valueint < 24 * 60 ? oa->valueint : -1;
    }
    e->nelab = 0;
    cJSON_ArrayForEach(po, cJSON_GetObjectItemCaseSensitive(e->settings, "echoLabels")) {
        if (!po->string || !cJSON_IsString(po) || e->nelab >= PC_MAXE) continue;
        xstrlcpy(e->elab[e->nelab].serial, po->string, sizeof e->elab[0].serial);
        xstrlcpy(e->elab[e->nelab].label, po->valuestring, sizeof e->elab[0].label);
        e->nelab++;
    }
    apply_opts_locked(e);
    update_echo_used(e);
    e->m.settings_seq++;
    e->m.version++;
    U(e);
}
static void clear_session(pc_engine *e) {
    free(e->cookie); e->cookie = NULL;
    free(e->csrf); e->csrf = NULL;
}
static void load_session(pc_engine *e) {
    clear_session(e);
    cJSON_Delete(e->login);
    e->login = load_json(e, "login.json");
    if (!e->login) return;
    const char *lc = jstr(e->login, "localCookie");
    if (lc && *lc) {
        e->cookie = xstrdup(lc);
        e->csrf = cookie_find_csrf(lc);     /* alexa-remote2 setCookie() takes csrf from the cookie */
        if (!e->csrf && jstr(e->login, "csrf")) e->csrf = xstrdup(jstr(e->login, "csrf"));
    }
    const char *pg = jstr(e->login, "amazonPage");
    if (pg && *pg) xstrlcpy(e->page, pg, sizeof e->page);
    const char *an = jstr(e->login, "deviceAppName");
    xstrlcpy(e->app_name, an && *an ? an : OLD_APP_NAME, sizeof e->app_name);
}
static int have_session(pc_engine *e) { return e->cookie && e->csrf; }

/* alexa-cookie2 getLocalCookies(): trade the refresh token for website cookies */
static int get_local_cookies(pc_engine *e, const char *refresh_token, char **out) {
    *out = NULL;
    char *tok = url_encode_component(refresh_token), *app = url_encode_component(e->app_name);
    char *dom = url_encode_component(e->page);
    if (!tok || !app || !dom) { free(tok); free(app); free(dom); return R_BAD; }
    sbuf body; sb_init(&body);
    sb_addf(&body, "di.os.name=iOS&app_version=%s&domain=.", APP_VERSION);
    sb_adds(&body, dom);
    sb_adds(&body, "&source_token="); sb_adds(&body, tok);
    sb_adds(&body, "&requested_token_type=auth_cookies&source_token_type=refresh_token&di.hw.version=iPhone&di.sdk.version=6.12.4&app_name=");
    sb_adds(&body, app);
    sb_adds(&body, "&di.os.version=16.6");
    free(tok); free(app); free(dom);
    char host[96], authdom[96], key[80];
    snprintf(host, sizeof host, "www.%s", e->page);
    snprintf(authdom, sizeof authdom, "api.%s", e->page);
    snprintf(key, sizeof key, ".%s", e->page);
    pc_http_req rq; memset(&rq, 0, sizeof rq);
    rq.method = "POST"; rq.host = host; rq.path = "/ap/exchangetoken/cookies";
    rq.body = sb_str(&body); rq.body_len = body.len; rq.timeout_ms = 20000;
    hdr(&rq, "User-Agent", UA_APP);
    hdr(&rq, "Accept-Language", e->lang);
    hdr(&rq, "Accept-Charset", "utf-8");
    hdr(&rq, "Content-Type", "application/x-www-form-urlencoded");
    hdr(&rq, "Accept", "*/*");
    hdr(&rq, "x-amzn-identity-auth-domain", authdom);
    char *ck = xstrdup("");
    pc_http_resp rs;
    int ok = cookie_request(e, &rq, &ck, &rs);
    sb_free(&body);
    if (!ok) { pc_resp_free(&rs); free(ck); LOG("NOTE cookie exchange: no connection"); return R_NET; }
    int st = rs.status;
    cJSON *j = cJSON_ParseWithLength(sb_str(&rs.body), rs.body.len);
    const cJSON *arr = j ? jget(j, "response.tokens.cookies") : NULL;
    arr = arr ? cJSON_GetObjectItemCaseSensitive(arr, key) : NULL;
    if (!cJSON_IsArray(arr)) {
        const char *code = j ? jstr(jget(j, "response.error"), "code") : NULL;
        int busy = st >= 500 || st == 429 || is_rate_text(sb_str(&rs.body));
        LOG("NOTE cookie exchange failed: HTTP %d %s", st, code ? code : "");
        cJSON_Delete(j); pc_resp_free(&rs); free(ck);
        if (busy) return R_NET;
        return (st == 400 || st == 401 || st == 403) ? R_LOGIN : R_BAD;
    }
    char *c1 = add_cookies(ck, rs.setc, rs.nsetc);
    free(ck);
    cookiejar jar; jar_init(&jar);
    jar_parse(&jar, c1 ? c1 : "");
    free(c1);
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        const char *n = jstr(it, "Name"), *v = jstr(it, "Value");
        if (n && v) jar_set(&jar, n, v);
    }
    *out = jar_str(&jar);
    jar_free(&jar);
    cJSON_Delete(j);
    pc_resp_free(&rs);
    return *out ? R_OK : R_BAD;
}

/* alexa-cookie2 getCSRFFromCookies(): visit a few Alexa pages until Amazon sets the csrf cookie */
static int get_csrf(pc_engine *e, char **cookie, char **csrf) {
    *csrf = NULL;
    char host[96], referer[160], origin[160];
    snprintf(host, sizeof host, "alexa.%s", e->page);
    snprintf(referer, sizeof referer, "https://alexa.%s/spa/index.html", e->page);
    snprintf(origin, sizeof origin, "https://alexa.%s", e->page);
    int any_response = 0;
    for (size_t i = 0; i < sizeof CSRF_PATHS / sizeof *CSRF_PATHS; i++) {
        pc_http_req rq; memset(&rq, 0, sizeof rq);
        rq.method = "GET"; rq.host = host; rq.path = CSRF_PATHS[i]; rq.timeout_ms = 20000;
        hdr(&rq, "DNT", "1");
        hdr(&rq, "User-Agent", UA_WEB);
        hdr(&rq, "Referer", referer);
        hdr(&rq, "Accept", "*/*");
        hdr(&rq, "Origin", origin);
        pc_http_resp rs;
        int ok = cookie_request(e, &rq, cookie, &rs);
        if (ok) {
            any_response = 1;
            char *c = add_cookies(*cookie, rs.setc, rs.nsetc);
            if (c) { free(*cookie); *cookie = c; }
        }
        pc_resp_free(&rs);
        *csrf = cookie_find_csrf(*cookie);
        if (*csrf) return R_OK;
    }
    LOG("NOTE csrf not found");
    return any_response ? R_BAD : R_NET;
}

static void store_session(pc_engine *e, const char *cookie, const char *csrf) {
    clear_session(e);
    e->cookie = xstrdup(cookie);
    e->csrf = xstrdup(csrf);
    if (!e->login) e->login = cJSON_CreateObject();
    set_jstr(e->login, "localCookie", cookie);
    set_jstr(e->login, "csrf", csrf);
    set_jstr(e->login, "amazonPage", e->page);
    set_jnum(e->login, "tokenDate", e->p.wall_ms(e->p.ctx));
    set_jnum(e->login, "dataVersion", 2);
    save_json(e, "login.json", e->login);
}

/* exchange the saved refresh token for fresh cookies (what alexa-remote2's cookie refresh ends with) */
static int refresh_cookies(pc_engine *e) {
    const char *rt = e->login ? jstr(e->login, "refreshToken") : NULL;
    if (!rt || !*rt) return R_LOGIN;
    char *cookie = NULL, *csrf = NULL;
    int r = get_local_cookies(e, rt, &cookie);
    if (r == R_OK) r = get_csrf(e, &cookie, &csrf);
    if (r == R_OK) { store_session(e, cookie, csrf); LOG("NOTE sign-in refreshed"); }
    else LOG("NOTE sign-in refresh failed (%d)", r);
    free(cookie); free(csrf);
    return r;
}

static void go_signed_out(pc_engine *e, const char *why) {
    clear_session(e);
    L(e);
    e->m.nplugs = 0;
    e->m.last_state_ok = 0;
    U(e);
    set_status(e, PH_SIGNED_OUT, why);
}

/* an API request that renews the sign-in once if Amazon says it expired */
static int api(pc_engine *e, const char *host, const char *method, const char *path, const char *body, int timeout, cJSON **out) {
    int r = api_call(e, host, method, path, body, timeout, out, NULL);
    if (r != R_AUTH) return r;
    LOG("NOTE Amazon said the sign-in expired; refreshing");
    int rr = refresh_cookies(e);
    if (rr != R_OK) return rr == R_LOGIN ? R_LOGIN : rr;
    r = api_call(e, host, method, path, body, timeout, out, NULL);
    return r == R_AUTH ? R_LOGIN : r;
}

/* ---------- devices ---------- */
static void apply_saved_order(pc_engine *e, pc_plug *list, int n);
static int queued_send_for(pc_engine *e, const char *id) {  /* lock held */
    for (int i = 0; i < e->qn; i++) if (e->q[i].type == J_SEND && strcmp(e->q[i].plug_id, id) == 0) return 1;
    return 0;
}
static int load_plugs(pc_engine *e) {
    cJSON *q = cJSON_CreateObject();
    if (!q || !cJSON_AddStringToObject(q, "query", PC_DEVICE_QUERY)) { cJSON_Delete(q); return R_BAD; }
    char *body = cJSON_PrintUnformatted(q);
    cJSON_Delete(q);
    if (!body) return R_BAD;
    cJSON *res = NULL;
    int r = api(e, NULL, "POST", "/nexus/v1/graphql", body, 30000, &res);
    cJSON_free(body);
    if (r != R_OK) { LOG("NOTE device list failed (%d)", r); return r; }
    const cJSON *items = jget(res, "data.endpoints.items");
    if (!cJSON_IsArray(items)) { cJSON_Delete(res); LOG("NOTE device list: unexpected answer"); return R_BAD; }
    static pc_plug out[PC_MAXP];
    int n = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, items) {
        if (n >= PC_MAXP) break;
        const cJSON *la = cJSON_GetObjectItemCaseSensitive(it, "legacyAppliance");
        const char *eid = jstr(la, "entityId");
        if (!eid || !*eid) continue;
        const char *cat = jstr(jget(it, "displayCategories.primary"), "value");
        if (!cat) cat = "";
        sbuf types; sb_init(&types); sb_add(&types, "", 0);
        const cJSON *t;
        cJSON_ArrayForEach(t, cJSON_GetObjectItemCaseSensitive(la, "applianceTypes")) {
            if (types.len) sb_adds(&types, ",");
            if (cJSON_IsString(t)) sb_adds(&types, t->valuestring);
        }
        /* JSON.stringify(la.capabilities || []) + (la.actions || []).join(',') */
        sbuf pw; sb_init(&pw); sb_add(&pw, "", 0);
        const cJSON *caps = cJSON_GetObjectItemCaseSensitive(la, "capabilities");
        if (caps && !cJSON_IsNull(caps)) { char *s = cJSON_PrintUnformatted(caps); sb_adds(&pw, s); cJSON_free(s); }
        else sb_adds(&pw, "[]");
        int first = 1;
        cJSON_ArrayForEach(t, cJSON_GetObjectItemCaseSensitive(la, "actions")) {
            if (!first) sb_adds(&pw, ",");
            first = 0;
            if (cJSON_IsString(t)) sb_adds(&pw, t->valuestring);
        }
        const char *name = jstr(it, "friendlyName");
        if (!name || !*name) name = jstr(la, "friendlyName");
        if (!name || !*name) name = eid;
        int can_power = ci_contains(sb_str(&pw), "PowerController") || ci_contains(sb_str(&pw), "turnOn");
        int voice = strstr(cat, "ALEXA_VOICE_ENABLED") || strstr(cat, "ECHO_DEVICE");
        sbuf ct; sb_init(&ct); sb_adds(&ct, cat); sb_adds(&ct, " "); sb_adds(&ct, sb_str(&types));
        const char *c2 = sb_str(&ct);
        int looks = ci_contains(c2, "SMARTPLUG") || ci_contains(c2, "SWITCH") || ci_contains(c2, "LIGHT") || ci_contains(c2, "OUTLET") ||
                    ci_contains(name, "plug") || ci_contains(name, "switch") || ci_contains(name, "outlet");
        sb_free(&types); sb_free(&pw); sb_free(&ct);
        if (!can_power || voice || !looks) continue;
        pc_plug *p = &out[n++];
        memset(p, 0, sizeof *p);
        xstrlcpy(p->id, eid, sizeof p->id);
        const char *g = jstr(it, "id");
        if (!g || !*g) g = jstr(it, "endpointId");
        xstrlcpy(p->gql, g ? g : "", sizeof p->gql);
        xstrlcpy(p->name, name, sizeof p->name);
        const char *reach = jstr(cJSON_GetObjectItemCaseSensitive(la, "applianceNetworkState"), "reachability");
        p->reachable = !(reach && strcmp(reach, "NOT_REACHABLE") == 0);
        p->on = -1;
    }
    cJSON_Delete(res);
    /* sort by name (insertion sort; the list is short) */
    for (int i = 1; i < n; i++) {
        pc_plug tmp = out[i];
        int k = i - 1;
        while (k >= 0 && ci_cmp(out[k].name, tmp.name) > 0) { out[k + 1] = out[k]; k--; }
        out[k + 1] = tmp;
    }
    apply_saved_order(e, out, n);
    L(e);
    for (int i = 0; i < n; i++) {           /* keep what we already knew about each plug */
        for (int k = 0; k < e->m.nplugs; k++) {
            if (strcmp(e->m.plugs[k].id, out[i].id) == 0) {
                out[i].on = e->m.plugs[k].on;
                out[i].sending = e->m.plugs[k].sending;
                out[i].pending_on = e->m.plugs[k].pending_on;
                out[i].on_since = e->m.plugs[k].on_since;
                out[i].auto_try = e->m.plugs[k].auto_try;
                out[i].auto_due = e->m.plugs[k].auto_due;
                xstrlcpy(out[i].msg, e->m.plugs[k].msg, sizeof out[i].msg);
            }
        }
        out[i].sending = out[i].sending || queued_send_for(e, out[i].id);
    }
    memcpy(e->m.plugs, out, sizeof(pc_plug) * (size_t)n);
    e->m.nplugs = n;
    apply_opts_locked(e);
    e->m.version++;
    U(e);
    sbuf names; sb_init(&names);
    for (int i = 0; i < n; i++) { if (i) sb_adds(&names, ", "); sb_adds(&names, out[i].name); }
    LOG("NOTE plugs found: %s", sb_str(&names));
    sb_free(&names);
    notify(e);
    return R_OK;
}

/* the order the user dragged the plugs into (settings "order"); new plugs go at the end, by name */
static void apply_saved_order(pc_engine *e, pc_plug *list, int n) {
    const cJSON *ord = cJSON_GetObjectItemCaseSensitive(e->settings, "order");
    if (!cJSON_IsArray(ord) || n < 2) return;
    int rank[PC_MAXP];
    for (int i = 0; i < n; i++) {
        rank[i] = 1000 + i;                 /* not in the saved order: after the others, keeping name order */
        int k = 0;
        const cJSON *it;
        cJSON_ArrayForEach(it, ord) {
            if (cJSON_IsString(it) && !strcmp(it->valuestring, list[i].id)) { rank[i] = k; break; }
            k++;
        }
    }
    for (int i = 1; i < n; i++) {           /* stable insertion sort by rank */
        pc_plug tmp = list[i];
        int r = rank[i], k = i - 1;
        while (k >= 0 && rank[k] > r) { list[k + 1] = list[k]; rank[k + 1] = rank[k]; k--; }
        list[k + 1] = tmp; rank[k + 1] = r;
    }
}
static int is_echo_family(const char *f) { return f && (strstr(f, "ECHO") || strstr(f, "KNIGHT") || strstr(f, "ROOK")); }
static const pc_echo *pick_echo(const pc_model *m) {   /* same rule as the Node version */
    const pc_echo *chosen = NULL;
    for (int i = 0; i < m->nechos && !chosen; i++) if (m->echo_sel[0] && strcmp(m->echos[i].serial, m->echo_sel) == 0) chosen = &m->echos[i];
    for (int i = 0; i < m->nechos && !chosen; i++) if (!m->echo_sel[0] && strcmp(m->echos[i].name, PC_DEFAULT_ECHO) == 0) chosen = &m->echos[i];
    if (chosen && chosen->online) return chosen;
    for (int i = 0; i < m->nechos; i++) if (m->echos[i].online) return &m->echos[i];
    return NULL;
}
static int echo_index(const pc_model *m, const char *serial) {
    for (int i = 0; i < m->nechos; i++) if (!strcmp(m->echos[i].serial, serial)) return i;
    return -1;
}
static void rebuild_vols(pc_engine *e) {   /* lock held: which Echos get a volume slider */
    e->m.nvol = 0;
    for (int k = 0; k < e->nvol_sel; k++) {
        int i = echo_index(&e->m, e->vol_sel[k]);
        if (i >= 0 && e->m.nvol < PC_MAXV) e->m.vol_echo[e->m.nvol++] = i;
    }
    if (!e->m.nvol && e->m.echo_used_serial[0]) {
        int i = echo_index(&e->m, e->m.echo_used_serial);
        if (i >= 0) e->m.vol_echo[e->m.nvol++] = i;
    }
}
static void update_echo_used(pc_engine *e) {   /* lock held */
    const pc_echo *ec = pick_echo(&e->m);
    xstrlcpy(e->m.echo_used, ec ? (ec->label[0] ? ec->label : ec->name) : "", sizeof e->m.echo_used);
    xstrlcpy(e->m.echo_used_serial, ec ? ec->serial : "", sizeof e->m.echo_used_serial);
    rebuild_vols(e);
}

/* ---------- keypad: pop-up messages, queue helpers ---------- */
static void toast_locked(pc_engine *e, int kind, const char *text, int from, int to) {   /* lock held; the caller notifies */
    e->m.toast_seq++;
    e->m.toast_kind = kind;
    xstrlcpy(e->m.toast_text, text, sizeof e->m.toast_text);
    e->m.toast_from = from; e->m.toast_to = to;
    e->m.version++;
}
static void say(pc_engine *e, int kind, const char *fmt, ...) {   /* lock NOT held */
    char buf[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    L(e);
    toast_locked(e, kind, buf, -1, -1);
    U(e);
    notify(e);
}
static void post_locked(pc_engine *e, int type) {   /* lock held: queue a job unless one of that type is waiting */
    for (int i = 0; i < e->qn; i++) if (e->q[i].type == type) return;
    if (e->qn < (int)(sizeof e->q / sizeof *e->q)) {
        memset(&e->q[e->qn], 0, sizeof e->q[0]);
        e->q[e->qn++].type = type;
    }
}
static void post_send_locked(pc_engine *e, const char *plug_id, int on, int hot) {   /* lock held */
    int found = 0;
    for (int i = 0; i < e->qn; i++)
        if (e->q[i].type == J_SEND && strcmp(e->q[i].plug_id, plug_id) == 0) { e->q[i].on = on; e->q[i].first_ms = 0; e->q[i].tries = 0; e->q[i].hot = hot; found = 1; }
    if (!found && e->qn < (int)(sizeof e->q / sizeof *e->q)) {
        pc_job *j = &e->q[e->qn++];
        memset(j, 0, sizeof *j);
        j->type = J_SEND; j->on = on; j->hot = hot;
        xstrlcpy(j->plug_id, plug_id, sizeof j->plug_id);
    }
    for (int i = 0; i < e->m.nplugs; i++)
        if (strcmp(e->m.plugs[i].id, plug_id) == 0) { e->m.plugs[i].sending = 1; e->m.plugs[i].pending_on = on ? 1 : 0; e->m.plugs[i].msg[0] = 0; }
    e->m.version++;
}
static void post_volume_locked(pc_engine *e, const char *serial, int volume, int hot) {   /* lock held */
    int found = 0;
    for (int i = 0; i < e->qn; i++)
        if (e->q[i].type == J_VOLUME && !strcmp(e->q[i].plug_id, serial)) { e->q[i].on = volume; e->q[i].first_ms = 0; e->q[i].tries = 0; e->q[i].hot = hot; found = 1; }
    if (!found && e->qn < (int)(sizeof e->q / sizeof *e->q)) {
        pc_job *j = &e->q[e->qn++];
        memset(j, 0, sizeof *j);
        j->type = J_VOLUME; j->on = volume; j->hot = hot;
        xstrlcpy(j->plug_id, serial, sizeof j->plug_id);
    }
    int i = echo_index(&e->m, serial);
    if (i >= 0) {                      /* show it right away */
        e->m.echos[i].volume = volume;
        e->m.echos[i].vsending = 1;
        e->m.echos[i].vmsg[0] = 0;
    }
    e->m.version++;
}
static const char *const HK_PLUG_DEFAULT[PC_HOTKEYS] = { "Heat Press", "Fan", "Exhaust", "", "", "" };
static const int HK_KEY_DEFAULT[PC_NKEYS] = { 0x7F, 0x80, 0x81, 0x82, 0, 0, 0x85, 0x86, 0x87 };   /* F16-F19, -, -, F22, F23, F24 */
static void hotkey_defaults(pc_engine *e) {   /* lock held or not yet shared */
    for (int k = 0; k < PC_HOTKEYS; k++) xstrlcpy(e->hk_plug[k], HK_PLUG_DEFAULT[k], sizeof e->hk_plug[k]);
}
static void key_defaults(pc_engine *e) {
    for (int k = 0; k < PC_NKEYS; k++) e->hk_key[k] = HK_KEY_DEFAULT[k];
}
static const char *plabel(const pc_plug *p) { return p->label[0] ? p->label : p->name; }
static const char *elabel(const pc_echo *ec) { return ec->label[0] ? ec->label : ec->name; }
static void apply_opts_locked(pc_engine *e) {   /* lock held: the user's names and choices onto the plugs and Echos */
    for (int i = 0; i < e->m.nplugs; i++) {
        pc_plug *p = &e->m.plugs[i];
        xstrlcpy(p->label, p->name, sizeof p->label);
        p->hidden = 0; p->dot = 0; p->auto_min = 0; p->off_at = -1;
        for (int k = 0; k < e->npopt; k++) {
            if (strcmp(e->popt[k].id, p->id) != 0) continue;
            if (e->popt[k].label[0]) xstrlcpy(p->label, e->popt[k].label, sizeof p->label);
            p->hidden = e->popt[k].hidden; p->dot = e->popt[k].dot;
            p->auto_min = e->popt[k].auto_min; p->off_at = e->popt[k].off_at;
        }
    }
    for (int i = 0; i < e->m.nechos; i++) {
        pc_echo *ec = &e->m.echos[i];
        xstrlcpy(ec->label, ec->name, sizeof ec->label);
        for (int k = 0; k < e->nelab; k++)
            if (!strcmp(e->elab[k].serial, ec->serial) && e->elab[k].label[0]) xstrlcpy(ec->label, e->elab[k].label, sizeof ec->label);
    }
}
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static int load_echos(pc_engine *e) {
    char path[96];
    snprintf(path, sizeof path, "/api/devices-v2/device?cached=true&_=%.0f", e->p.wall_ms(e->p.ctx));
    cJSON *res = NULL;
    int r = api(e, NULL, "GET", path, NULL, 10000, &res);
    if (r != R_OK) { LOG("NOTE Echo list failed (%d)", r); return r; }
    const cJSON *devs = cJSON_GetObjectItemCaseSensitive(res, "devices");
    if (!cJSON_IsArray(devs)) { cJSON_Delete(res); return R_BAD; }
    static pc_echo out[PC_MAXE];
    int n = 0;
    for (int pass = 0; pass < 2 && n == 0; pass++) {
        const cJSON *d;
        cJSON_ArrayForEach(d, devs) {
            if (n >= PC_MAXE) break;
            const char *fam = jstr(d, "deviceFamily");
            int ok = 0;
            if (pass == 0) ok = is_echo_family(fam);
            else {
                const cJSON *c;
                cJSON_ArrayForEach(c, cJSON_GetObjectItemCaseSensitive(d, "capabilities"))
                    if (cJSON_IsString(c) && strcmp(c->valuestring, "MICROPHONE") == 0) ok = 1;
            }
            const char *sn = jstr(d, "serialNumber");
            if (!ok || !sn) continue;
            pc_echo *x = &out[n++];
            memset(x, 0, sizeof *x);
            xstrlcpy(x->serial, sn, sizeof x->serial);
            xstrlcpy(x->type, jstr(d, "deviceType"), sizeof x->type);
            xstrlcpy(x->customer, jstr(d, "deviceOwnerCustomerId"), sizeof x->customer);
            const char *nm = jstr(d, "accountName");
            xstrlcpy(x->name, nm ? nm : sn, sizeof x->name);
            xstrlcpy(x->family, fam, sizeof x->family);
            x->online = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d, "online"));
            x->volume = -1;
        }
    }
    cJSON_Delete(res);
    L(e);
    for (int i = 0; i < n; i++) {                 /* keep what we know about each Echo's volume */
        int o = echo_index(&e->m, out[i].serial);
        if (o >= 0) {
            out[i].volume = e->m.echos[o].volume; out[i].muted = e->m.echos[o].muted;
            out[i].vsending = e->m.echos[o].vsending;
            out[i].np_state = e->m.echos[o].np_state; out[i].np_sending = e->m.echos[o].np_sending;
            out[i].np_pp = e->m.echos[o].np_pp; out[i].np_next = e->m.echos[o].np_next; out[i].np_prev = e->m.echos[o].np_prev;
            xstrlcpy(out[i].np_title, e->m.echos[o].np_title, sizeof out[i].np_title);
            xstrlcpy(out[i].np_artist, e->m.echos[o].np_artist, sizeof out[i].np_artist);
            xstrlcpy(out[i].np_source, e->m.echos[o].np_source, sizeof out[i].np_source);
            xstrlcpy(out[i].np_art, e->m.echos[o].np_art, sizeof out[i].np_art);
            memcpy(out[i].np_tgt, e->m.echos[o].np_tgt, sizeof out[i].np_tgt);
            memcpy(out[i].np_tgt_type, e->m.echos[o].np_tgt_type, sizeof out[i].np_tgt_type);
            memcpy(out[i].np_tgt_cluster, e->m.echos[o].np_tgt_cluster, sizeof out[i].np_tgt_cluster);
            out[i].np_ntgt = e->m.echos[o].np_ntgt;
            xstrlcpy(out[i].vmsg, e->m.echos[o].vmsg, sizeof out[i].vmsg);
        }
    }
    memcpy(e->m.echos, out, sizeof(pc_echo) * (size_t)n);
    e->m.nechos = n;
    apply_opts_locked(e);
    update_echo_used(e);
    e->m.version++;
    char used[128]; xstrlcpy(used, e->m.echo_used, sizeof used);
    U(e);
    LOG("NOTE %d Echo devices; commands go through %s", n, used[0] ? used : "(none online)");
    notify(e);
    return R_OK;
}

static char *state_body(const pc_plug *list, int n) {   /* the status query that worked in the Node version */
    sbuf q; sb_init(&q);
    sb_adds(&q, "query PlugStates { ");
    for (int k = 0; k < n; k++) {
        cJSON *idj = cJSON_CreateString(list[k].gql);
        char *ids = idj ? cJSON_PrintUnformatted(idj) : NULL;
        cJSON_Delete(idj);
        if (!ids) { sb_free(&q); return NULL; }
        if (k) sb_adds(&q, " ");
        sb_addf(&q, "e%d: endpoint(id: ", k);
        sb_adds(&q, ids);
        sb_adds(&q, ") { features { name properties { name __typename ... on Power { powerStateValue } ... on Reachability { reachabilityStatusValue } } } }");
        cJSON_free(ids);
    }
    sb_adds(&q, " }");
    cJSON *qo = cJSON_CreateObject();
    char *body = NULL;
    if (qo && cJSON_AddStringToObject(qo, "query", sb_str(&q))) body = cJSON_PrintUnformatted(qo);
    cJSON_Delete(qo);
    sb_free(&q);
    return body;
}
static int query_states(pc_engine *e) {
    pc_plug list[PC_MAXP];
    int n;
    L(e);
    n = e->m.nplugs;
    memcpy(list, e->m.plugs, sizeof(pc_plug) * (size_t)n);
    U(e);
    if (!n) return R_OK;
    char *body = state_body(list, n);
    if (!body) return R_BAD;
    cJSON *res = NULL;
    int r = api(e, NULL, "POST", "/nexus/v1/graphql", body, 20000, &res);
    cJSON_free(body);
    if (r != R_OK) return r;
    int on[PC_MAXP], unreach[PC_MAXP], got = 0;
    const cJSON *data = cJSON_GetObjectItemCaseSensitive(res, "data");
    for (int k = 0; k < n; k++) {
        on[k] = -1; unreach[k] = 0;
        char key[16]; snprintf(key, sizeof key, "e%d", k);
        const cJSON *ep = cJSON_GetObjectItemCaseSensitive(data, key), *f, *pr;
        cJSON_ArrayForEach(f, cJSON_GetObjectItemCaseSensitive(ep, "features")) {
            cJSON_ArrayForEach(pr, cJSON_GetObjectItemCaseSensitive(f, "properties")) {
                const char *pv = jstr(pr, "powerStateValue"), *rv = jstr(pr, "reachabilityStatusValue");
                if (pv) { on[k] = strcmp(pv, "ON") == 0; got++; }
                if (rv && (ci_contains(rv, "UNREACH") || ci_contains(rv, "OFFLINE") || ci_contains(rv, "NOT_"))) unreach[k] = 1;
            }
        }
    }
    const cJSON *errs = cJSON_GetObjectItemCaseSensitive(res, "errors");
    int nerr = cJSON_GetArraySize(errs);
    cJSON_Delete(res);
    LOG("NOTE gql states Power power=%d errors=%d", got, nerr);
    if (!got) return R_BAD;
    L(e);
    for (int k = 0; k < n; k++) {
        for (int i = 0; i < e->m.nplugs; i++) {
            pc_plug *p = &e->m.plugs[i];
            if (strcmp(p->id, list[k].id) != 0) continue;
            if (on[k] >= 0) {
                if (on[k] == 1 && (p->on != 1 || !p->on_since)) p->on_since = now(e);   /* the auto-off clock starts when it is first seen on */
                if (on[k] == 0) { p->on_since = 0; p->auto_try = 0; p->auto_due = 0; }
                p->on = on[k]; p->reachable = 1;
            }
            if (unreach[k]) p->reachable = 0;
        }
    }
    e->m.version++;
    U(e);
    notify(e);
    return R_OK;
}

/* alexa-remote2 sendSequenceCommand(echo, 'textCommand', text): exactly the same request body */
static char *voice_body(const pc_echo *ec, const char *text) {
    char *lower = xstrdup(text);
    if (!lower) return NULL;
    ascii_lower(lower);                    /* the library lower-cases the text */
    cJSON *seq = cJSON_CreateObject(), *node = NULL, *pay = NULL, *req = NULL;
    char *seqs = NULL, *out = NULL;
    if (!seq) goto done;
    cJSON_AddStringToObject(seq, "@type", "com.amazon.alexa.behaviors.model.Sequence");
    node = cJSON_AddObjectToObject(seq, "startNode");
    if (!node) goto done;
    cJSON_AddStringToObject(node, "@type", "com.amazon.alexa.behaviors.model.OpaquePayloadOperationNode");
    pay = cJSON_AddObjectToObject(node, "operationPayload");
    if (!pay) goto done;
    cJSON_AddStringToObject(pay, "deviceType", ec->type);
    cJSON_AddStringToObject(pay, "deviceSerialNumber", ec->serial);
    cJSON_AddStringToObject(pay, "locale", "de-DE");           /* what the library sends */
    cJSON_AddStringToObject(pay, "customerId", ec->customer);
    cJSON_AddStringToObject(pay, "text", lower);
    cJSON_AddStringToObject(node, "type", "Alexa.TextCommand");
    cJSON_AddStringToObject(node, "skillId", "amzn1.ask.1p.tellalexa");
    seqs = cJSON_PrintUnformatted(seq);
    if (!seqs) goto done;
    req = cJSON_CreateObject();
    if (!req) goto done;
    cJSON_AddStringToObject(req, "behaviorId", "PREVIEW");
    cJSON_AddStringToObject(req, "sequenceJson", seqs);
    cJSON_AddStringToObject(req, "status", "ENABLED");
    out = cJSON_PrintUnformatted(req);
done:
    cJSON_Delete(seq); cJSON_Delete(req); cJSON_free(seqs); free(lower);
    return out;
}

static int volume_node(cJSON *node, const pc_echo *ec, int value) {   /* one Echo's volume step */
    cJSON_AddStringToObject(node, "@type", "com.amazon.alexa.behaviors.model.OpaquePayloadOperationNode");
    cJSON *pay = cJSON_AddObjectToObject(node, "operationPayload");
    if (!pay) return 0;
    cJSON_AddStringToObject(pay, "deviceType", ec->type);
    cJSON_AddStringToObject(pay, "deviceSerialNumber", ec->serial);
    cJSON_AddStringToObject(pay, "locale", "de-DE");
    cJSON_AddStringToObject(pay, "customerId", ec->customer);
    cJSON_AddNumberToObject(pay, "value", value);
    cJSON_AddStringToObject(node, "type", "Alexa.DeviceControls.Volume");
    cJSON_AddStringToObject(node, "skillId", "amzn1.ask.1p.alexadevicecontrols");
    return 1;
}
/* One Echo: the same body as alexa-remote2 sendSequenceCommand(echo, 'volume', value).
   Several: the same as its sendMultiSequenceCommand(echo, [...], 'ParallelNode'): one request sets them all together. */
static char *volume_body(const pc_echo *ec, const int *value, int n) {
    cJSON *seq = cJSON_CreateObject(), *node = NULL, *list = NULL, *req = NULL;
    char *seqs = NULL, *out = NULL;
    if (!seq) goto done;
    cJSON_AddStringToObject(seq, "@type", "com.amazon.alexa.behaviors.model.Sequence");
    node = cJSON_AddObjectToObject(seq, "startNode");
    if (!node) goto done;
    if (n == 1) {
        if (!volume_node(node, &ec[0], value[0])) goto done;
    } else {
        cJSON_AddStringToObject(node, "@type", "com.amazon.alexa.behaviors.model.ParallelNode");
        cJSON_AddNullToObject(node, "name");
        list = cJSON_AddArrayToObject(node, "nodesToExecute");
        if (!list) goto done;
        for (int k = 0; k < n; k++) {
            cJSON *one = cJSON_CreateObject();
            if (!one) goto done;
            cJSON_AddItemToArray(list, one);
            if (!volume_node(one, &ec[k], value[k])) goto done;
        }
    }
    seqs = cJSON_PrintUnformatted(seq);
    if (!seqs) goto done;
    req = cJSON_CreateObject();
    if (!req) goto done;
    cJSON_AddStringToObject(req, "behaviorId", "PREVIEW");
    cJSON_AddStringToObject(req, "sequenceJson", seqs);
    cJSON_AddStringToObject(req, "status", "ENABLED");
    out = cJSON_PrintUnformatted(req);
done:
    cJSON_Delete(seq); cJSON_Delete(req); cJSON_free(seqs);
    return out;
}
/* Amazon refused a command (429): put it back to try again a little later, unless a newer press replaced it
   or the retry window is over. Returns 1 when it was queued again. */
static int requeue_retry(pc_engine *e, const pc_job *job) {
    uint64_t t = now(e);
    uint64_t first = job->first_ms ? job->first_ms : t;
    int n = (int)(sizeof RETRY_DELAYS_MS / sizeof *RETRY_DELAYS_MS);
    unsigned delay = RETRY_DELAYS_MS[job->tries < n ? job->tries : n - 1];
    if (t + delay - first > RETRY_WINDOW_MS) return 0;
    int done = 0;
    L(e);
    for (int i = 0; i < e->qn; i++)
        if (e->q[i].type == job->type && strcmp(e->q[i].plug_id, job->plug_id) == 0) done = 1;   /* newer press waiting */
    if (!done && e->qn < (int)(sizeof e->q / sizeof *e->q)) {
        pc_job *j = &e->q[e->qn++];
        *j = *job;
        j->text = NULL;
        j->tries = job->tries + 1;
        j->first_ms = first;
        j->not_before = t + delay;
        done = 1;
    }
    U(e);
    if (e->p.wake) e->p.wake(e->p.ctx);
    return done;
}
static int queued_volume_for(pc_engine *e, const char *serial) {   /* lock held */
    for (int i = 0; i < e->qn; i++) if (e->q[i].type == J_VOLUME && strcmp(e->q[i].plug_id, serial) == 0) return 1;
    return 0;
}
static void volume_result(pc_engine *e, const char *serial, int ok, int value, const char *msg) {
    L(e);
    int i = echo_index(&e->m, serial);
    if (i >= 0) {
        pc_echo *ec = &e->m.echos[i];
        ec->vsending = queued_volume_for(e, serial);
        if (ok && !ec->vsending) { ec->volume = value; ec->muted = 0; ec->vol_at = now(e); }
        else if (!ok && !ec->vsending) ec->vol_at = 0;      /* it didn't go through: what we show may be wrong, read it again next time */
        xstrlcpy(ec->vmsg, msg, sizeof ec->vmsg);
    }
    e->m.version++;
    U(e);
    notify(e);
}
/* Sends this volume change, together with every other one that is due now (linked sliders), in one request. */
static void run_volume(pc_engine *e, const pc_job *job) {
    pc_job jobs[PC_MAXV + 1], bad[PC_MAXV + 1];
    pc_echo ec[PC_MAXV + 1];
    int value[PC_MAXV + 1], n = 0, nbad = 0, ready;
    L(e);
    ready = e->m.phase == PH_READY;
    uint64_t t = now(e);
    pc_job cur = *job;
    for (int q = -1;;) {
        int i = echo_index(&e->m, cur.plug_id);
        if (i >= 0 && ready && e->m.echos[i].online) {
            jobs[n] = cur; ec[n] = e->m.echos[i];
            value[n] = clampi(cur.on, 0, 100);
            n++;
        } else if (i >= 0) bad[nbad++] = cur;
        if (e->no_bundle || n + nbad > PC_MAXV) break;
        for (q = 0; q < e->qn; q++) if (e->q[q].type == J_VOLUME && e->q[q].not_before <= t) break;
        if (q >= e->qn) break;
        cur = e->q[q];
        memmove(&e->q[q], &e->q[q + 1], sizeof(pc_job) * (size_t)(e->qn - q - 1));
        e->qn--;
    }
    U(e);
    for (int k = 0; k < nbad; k++) volume_result(e, bad[k].plug_id, 0, bad[k].on, ready ? "This Echo is offline." : "Not connected to Alexa right now.");
    if (!n) return;
    char *body = volume_body(ec, value, n);
    if (!body) { for (int k = 0; k < n; k++) volume_result(e, ec[k].serial, 0, value[k], "Out of memory."); return; }
    for (int k = 0; k < n; k++) {
        if (jobs[k].tries) LOG("NOTE volume %d on %s (retry %d)%s", value[k], ec[k].name, jobs[k].tries, n > 1 ? ", in one request" : "");
        else LOG("NOTE volume %d on %s%s", value[k], ec[k].name, n > 1 ? ", in one request" : "");
    }
    int r = api(e, NULL, "POST", "/api/behaviors/preview", body, 10000, NULL);
    cJSON_free(body);
    LOG("NOTE volume result %s", r == R_OK ? "sent" : r == R_RATE ? "rate limited" : r == R_NET ? "no connection" : "failed");
    e->next_send_ok = now(e) + (uint64_t)e->gap_ms;
    if (n > 1 && r == R_BAD) {   /* Amazon doesn't take them together: one by one from now on */
        LOG("NOTE volume: the joint request was refused, sending them one by one");
        L(e);
        e->no_bundle = 1;
        for (int k = 0; k < n; k++) {
            int newer = queued_volume_for(e, ec[k].serial);
            if (!newer && e->qn < (int)(sizeof e->q / sizeof *e->q)) { e->q[e->qn] = jobs[k]; e->q[e->qn].not_before = 0; e->qn++; }
        }
        U(e);
        if (e->p.wake) e->p.wake(e->p.ctx);
        return;
    }
    int failed = -1, nfailed = 0;
    for (int k = 0; k < n; k++) {
        int requeued = r == R_RATE && requeue_retry(e, &jobs[k]);
        volume_result(e, ec[k].serial, r == R_OK, value[k],
                      r == R_OK || r == R_LOGIN ? "" : requeued ? "Amazon is busy. Retrying..." :
                      r == R_RATE ? "Amazon stayed busy, so the volume was not changed. Try again in a minute." :
                      r == R_NET ? "Could not reach Amazon." : "Amazon did not accept the volume change.");
        if (jobs[k].hot && r != R_OK && !requeued) { if (failed < 0) failed = k; nfailed++; }
    }
    if (r == R_LOGIN) go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again.");
    if (nfailed == 1) say(e, PC_TOAST_PROBLEM, "%s: volume change didn't go through", elabel(&ec[failed]));
    else if (nfailed > 1) say(e, PC_TOAST_PROBLEM, "%s + %d linked: volume change didn't go through", elabel(&ec[failed]), nfailed - 1);
}
/* alexa-remote2 getAllDeviceVolumes(): the current volume of every Echo */
static void run_read_volume(pc_engine *e) {
    int ready;
    L(e);
    ready = e->m.phase == PH_READY && e->m.nechos > 0;
    U(e);
    if (!ready) return;
    cJSON *res = NULL;
    int r = api(e, NULL, "GET", "/api/devices/deviceType/dsn/audio/v1/allDeviceVolumes", NULL, 10000, &res);
    int found = 0;
    L(e);
    const cJSON *it;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(res, "volumes")) {
        const char *dsn = jstr(it, "dsn");
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(it, "speakerVolume");
        int i = dsn ? echo_index(&e->m, dsn) : -1;
        if (i < 0 || !cJSON_IsNumber(v) || v->valueint < 0 || v->valueint > 100) continue;
        found++;
        if (!e->m.echos[i].vsending) {
            e->m.echos[i].volume = v->valueint;
            e->m.echos[i].muted = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(it, "speakerMuted"));
            e->m.echos[i].vol_at = now(e);
        }
    }
    e->m.volume_read_at = now(e);
    e->vol_reads++;
    e->vol_read_good = r == R_OK && found > 0;
    e->m.version++;
    U(e);
    cJSON_Delete(res);
    LOG("NOTE volume read: %s", r != R_OK ? "failed" : found ? "ok" : "not found");
    notify(e);
    if (r == R_LOGIN) go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again.");
}
/* ---------- now playing ---------- */
static int art_cached(pc_engine *e, const char *url) {   /* lock held */
    for (int i = 0; i < 8; i++) if (e->art[i].data && !strcmp(e->art[i].url, url)) return 1;
    return 0;
}
/* the cover picture is on a public picture server (Amazon's or the music service's): no Amazon cookies go there */
static void fetch_art(pc_engine *e, const char *url) {
    if (strncmp(url, "https://", 8) != 0) return;
    char host[256], path[512];
    const char *h = url + 8, *sl = strchr(h, '/');
    size_t hl = sl ? (size_t)(sl - h) : strlen(h);
    if (hl == 0 || hl >= sizeof host || strchr(h, '@')) return;
    memcpy(host, h, hl); host[hl] = 0;
    if (strchr(host, ':')) return;
    xstrlcpy(path, sl ? sl : "/", sizeof path);
    if (strlen(sl ? sl : "/") >= sizeof path) return;
    pc_http_req rq; memset(&rq, 0, sizeof rq);
    rq.method = "GET"; rq.host = host; rq.path = path; rq.timeout_ms = 10000;
    hdr(&rq, "User-Agent", UA_WEB);
    hdr(&rq, "Accept", "image/*");
    pc_http_resp rs;
    int ok = do_http(e, &rq, &rs) && rs.status == 200 && rs.body.len > 16 && rs.body.len <= 800 * 1024 && !rs.body.oom;
    if (ok) {
        unsigned char *d = malloc(rs.body.len);
        if (d) {
            memcpy(d, rs.body.data, rs.body.len);
            L(e);
            int i = e->art_next; e->art_next = (e->art_next + 1) % 8;
            free(e->art[i].data);
            xstrlcpy(e->art[i].url, url, sizeof e->art[i].url);
            e->art[i].data = d; e->art[i].n = rs.body.len;
            e->m.version++;
            U(e);
            notify(e);
        }
    }
    pc_resp_free(&rs);
}
int pc_get_art(pc_engine *e, const char *url, unsigned char **data, size_t *n) {
    int r = 0;
    *data = NULL; *n = 0;
    L(e);
    for (int i = 0; i < 8 && !r; i++)
        if (e->art[i].data && !strcmp(e->art[i].url, url)) {
            *data = malloc(e->art[i].n);
            if (*data) { memcpy(*data, e->art[i].data, e->art[i].n); *n = e->art[i].n; r = 1; }
        }
    U(e);
    return r;
}
static int transport_on(const cJSON *tr, const char *name, int dflt) {
    const char *v = jstr(tr, name);
    return v ? strcmp(v, "ENABLED") == 0 : dflt;
}
/* store one Echo's now-playing data; nowPlayingData (list-media-sessions) or playerInfo (np/player) */
static void apply_np(pc_engine *e, const char *serial, const cJSON *np, int is_session, char *want_art, size_t want_sz, const cJSON *endpoints) {
    const char *st = jstr(np, is_session ? "playerState" : "state");
    const cJSON *it = cJSON_GetObjectItemCaseSensitive(np, "infoText");
    const cJSON *art = cJSON_GetObjectItemCaseSensitive(np, "mainArt");
    const cJSON *tr = cJSON_GetObjectItemCaseSensitive(np, "transport");
    const char *title = jstr(it, "title");
    int state = st && !strcmp(st, "PLAYING") ? 1 : st && !strcmp(st, "PAUSED") ? 2 : 0;
    if (!state && title && *title && st && strcmp(st, "IDLE") != 0) state = 2;
    const char *au = NULL;
    static const char *keys[] = { "mediumUrl", "largeUrl", "url", "smallUrl", "fullUrl" };
    for (int i = 0; i < 5 && (!au || !*au); i++) au = jstr(art, keys[i]);
    L(e);
    int i = echo_index(&e->m, serial);
    if (i >= 0) {
        pc_echo *ec = &e->m.echos[i];
        int was = ec->np_state;
        ec->np_state = state;
        xstrlcpy(ec->np_title, state ? title : "", sizeof ec->np_title);
        xstrlcpy(ec->np_artist, state ? jstr(it, "subText1") : "", sizeof ec->np_artist);
        xstrlcpy(ec->np_source, state ? jstr(cJSON_GetObjectItemCaseSensitive(np, "provider"), "providerName") : "", sizeof ec->np_source);
        xstrlcpy(ec->np_art, state && au ? au : "", sizeof ec->np_art);
        ec->np_pp = transport_on(tr, "playPause", state != 0);
        ec->np_next = transport_on(tr, "next", 0);
        ec->np_prev = transport_on(tr, "previous", 0);
        if (ec->np_art[0] && !art_cached(e, ec->np_art)) xstrlcpy(want_art, ec->np_art, want_sz);
        ec->np_ntgt = 0;                               /* the other devices of this playback; a group (NPClusterEndpoint) goes first */
        for (int pass = 0; pass < 2; pass++) {
            const cJSON *ep;
            cJSON_ArrayForEach(ep, endpoints) {
                const char *tp = jstr(ep, "__type");
                int cluster = cJSON_GetObjectItemCaseSensitive(ep, "memberList") != NULL || (tp && strstr(tp, "Cluster"));
                if (cluster != (pass == 0)) continue;
                const cJSON *id = cJSON_GetObjectItemCaseSensitive(ep, "id");
                const char *sn = jstr(id, "deviceSerialNumber"), *ty = jstr(id, "deviceType");
                if (!sn || !ty || !strcmp(sn, serial) || ec->np_ntgt >= 6) continue;
                xstrlcpy(ec->np_tgt[ec->np_ntgt], sn, sizeof ec->np_tgt[0]);
                xstrlcpy(ec->np_tgt_type[ec->np_ntgt], ty, sizeof ec->np_tgt_type[0]);
                ec->np_tgt_cluster[ec->np_ntgt] = cluster;
                ec->np_ntgt++;
            }
        }
        e->m.version++;
        if (was != state) LOG("NOTE player on %s: %s", ec->name, state == 1 ? "playing" : state == 2 ? "paused" : "nothing playing");
    }
    U(e);
}
static void np_log(pc_engine *e, const char *what, int r, const cJSON *res) {
    (void)res;
    if (r == R_OK || e->np_logged >= 20) return;   /* only problems, and not endlessly */
    e->np_logged++;
    LOG("NOTE now-playing check (%s) failed: result %d", what, r);
}
/* What the Echos with volume sliders are playing. Like Home Assistant's library (aioamazondevices):
   one list-media-sessions request returns the sessions of all Echos. If that fails, the older
   alexa-remote2 getPlayerInfo() request is used for each Echo.
   must = an Echo that has to be looked at now (the knob's), even if it has no slider and it is not yet time.
   Returns 1 when must's playback was read (or, with no must, anything was), 0 if not, -1 signed out. */
static int np_fetch(pc_engine *e, const char *must) {
    struct { char serial[80], type[48]; } list[PC_MAXV + 1];
    int n = 0, got_must = 0;
    L(e);
    int ok = e->m.phase == PH_READY && (must || now(e) - e->np_last >= 9500);   /* song info: every 10 s while the panel is open */
    if (ok && must) {
        int i = echo_index(&e->m, must);
        if (i < 0 || !e->m.echos[i].online) ok = 0;
        else { xstrlcpy(list[0].serial, e->m.echos[i].serial, sizeof list[0].serial); xstrlcpy(list[0].type, e->m.echos[i].type, sizeof list[0].type); n = 1; }
    }
    for (int k = 0; ok && k < e->m.nvol && n < PC_MAXV + 1; k++) {
        const pc_echo *ec = &e->m.echos[e->m.vol_echo[k]];
        if (!ec->online || (must && !strcmp(ec->serial, must))) continue;
        xstrlcpy(list[n].serial, ec->serial, sizeof list[n].serial);
        xstrlcpy(list[n].type, ec->type, sizeof list[n].type);
        n++;
    }
    if (ok) e->np_last = now(e);
    U(e);
    if (!ok || !n) return 0;
    char host[96], path[300], want_art[PC_MAXV][400];
    memset(want_art, 0, sizeof want_art);
    snprintf(host, sizeof host, "alexa.%s", e->page);
    int done = 0;
    for (int k = 0; k < n && !done; k++) {               /* any Echo's serial gives the sessions of all of them */
        snprintf(path, sizeof path, "/api/np/list-media-sessions?deviceSerialNumber=%s&deviceType=%s", list[k].serial, list[k].type);
        cJSON *res = NULL;
        int r = api(e, host, "GET", path, NULL, 10000, &res);
        if (r == R_LOGIN) { go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again."); return -1; }
        np_log(e, "sessions", r, res);
        if (r == R_OK && cJSON_IsObject(res)) {
            done = 1;
            for (int j = 0; j < n; j++) {
                const cJSON *found = NULL, *ses;
                cJSON_ArrayForEach(ses, cJSON_GetObjectItemCaseSensitive(res, "mediaSessionList")) {
                    const cJSON *ep;
                    cJSON_ArrayForEach(ep, cJSON_GetObjectItemCaseSensitive(ses, "endpointList")) {
                        const char *sn = jstr(cJSON_GetObjectItemCaseSensitive(ep, "id"), "deviceSerialNumber");
                        if (sn && !strcmp(sn, list[j].serial)) found = ses;
                    }
                }
                apply_np(e, list[j].serial, cJSON_GetObjectItemCaseSensitive(found, "nowPlayingData"), 1, want_art[j], sizeof want_art[j],
                         cJSON_GetObjectItemCaseSensitive(found, "endpointList"));
            }
        }
        cJSON_Delete(res);
        if (r == R_NET) break;
    }
    for (int k = 0; !done && k < n; k++) {               /* older way, one Echo at a time */
        snprintf(path, sizeof path, "/api/np/player?deviceSerialNumber=%s&deviceType=%s&screenWidth=1392&_=%.0f",
                 list[k].serial, list[k].type, e->p.wall_ms(e->p.ctx));
        cJSON *res = NULL;
        int r = api(e, NULL, "GET", path, NULL, 10000, &res);
        if (r == R_LOGIN) { go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again."); return -1; }
        np_log(e, "player", r, res);
        if (r == R_OK && k == 0) got_must = 1;
        if (r == R_OK) apply_np(e, list[k].serial, cJSON_GetObjectItemCaseSensitive(res, "playerInfo"), 0, want_art[k], sizeof want_art[k], NULL);
        cJSON_Delete(res);
    }
    notify(e);
    for (int k = 0; k < n; k++) {                        /* each picture once, even if several Echos show it */
        int dup = 0;
        for (int j = 0; j < k; j++) if (!strcmp(want_art[j], want_art[k])) dup = 1;
        if (want_art[k][0] && !dup) fetch_art(e, want_art[k]);
    }
    if (done) got_must = 1;
    if (got_must) { L(e); e->np_ok_at = now(e); U(e); }
    return got_must || (!must && done);
}static void media_result(pc_engine *e, const char *serial, int ok, int cmd, const char *msg) {
    L(e);
    int i = echo_index(&e->m, serial);
    if (i >= 0) {
        pc_echo *ec = &e->m.echos[i];
        int still = 0;
        for (int q = 0; q < e->qn; q++) if (e->q[q].type == J_MEDIA && !strcmp(e->q[q].plug_id, serial)) still = 1;
        ec->np_sending = still;
        int ns = ok && cmd == PC_PLAY ? 1 : ok && cmd == PC_PAUSE ? 2 : 0;
        if (ns) {                                      /* every Echo of this playback changes together */
            ec->np_state = ns;
            for (int t = 0; t < ec->np_ntgt; t++) {
                int o = echo_index(&e->m, ec->np_tgt[t]);
                if (o >= 0 && e->m.echos[o].np_state) e->m.echos[o].np_state = ns;
            }
        }
        xstrlcpy(ec->vmsg, msg, sizeof ec->vmsg);
    }
    if (ok) e->np_last = 0;        /* look again soon */
    e->m.version++;
    U(e);
    notify(e);
}
/* alexa-remote2 sendCommand(echo, 'play' | 'pause' | 'next' | 'previous'): exactly the same request */
static void run_media(pc_engine *e, const pc_job *job) {
    const char *serial = job->plug_id;
    int cmd = job->on;
    static const char *types[] = { "", "PlayCommand", "PauseCommand", "NextCommand", "PreviousCommand" };
    if (cmd < PC_PLAY || cmd > PC_PREV) return;
    pc_echo ec; memset(&ec, 0, sizeof ec);
    int have = 0, ready;
    L(e);
    int i = echo_index(&e->m, serial);
    if (i >= 0) { ec = e->m.echos[i]; have = 1; }
    ready = e->m.phase == PH_READY;
    U(e);
    if (!have) return;
    if (!ready) { media_result(e, serial, 0, cmd, "Not connected to Alexa right now."); return; }
    if (!ec.online) { media_result(e, serial, 0, cmd, "This Echo is offline."); return; }
    cJSON *o = cJSON_CreateObject();
    char *body = NULL;
    if (o && cJSON_AddNullToObject(o, "contentFocusClientId") && cJSON_AddStringToObject(o, "type", types[cmd])) body = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!body) { media_result(e, serial, 0, cmd, "Out of memory."); return; }
    /* 1. the Echo itself; 2. the other devices of the same playback (Echos playing together are often
       controlled through their group); 3. the words typed to the Echo, exactly like saying "Alexa, pause" */
    char path[260];
    int r = R_BAD;
    int order[8], no = 0;                               /* the group first, then the Echo, then the other members */
    for (int t = 0; t < ec.np_ntgt; t++) if (ec.np_tgt_cluster[t]) order[no++] = t;
    order[no++] = -1;
    for (int t = 0; t < ec.np_ntgt; t++) if (!ec.np_tgt_cluster[t]) order[no++] = t;
    for (int q = 0; q < no && r == R_BAD; q++) {
        int t = order[q];
        const char *sn = t < 0 ? ec.serial : ec.np_tgt[t], *ty = t < 0 ? ec.type : ec.np_tgt_type[t];
        snprintf(path, sizeof path, "/api/np/command?deviceSerialNumber=%s&deviceType=%s", sn, ty);
        if (job->tries) LOG("NOTE player %s on %s%s (retry %d)", types[cmd], ec.name, t >= 0 && ec.np_tgt_cluster[t] ? " via its group" : t >= 0 ? " via a group member" : "", job->tries);
        else LOG("NOTE player %s on %s%s", types[cmd], ec.name, t >= 0 && ec.np_tgt_cluster[t] ? " via its group" : t >= 0 ? " via a group member" : "");
        r = api(e, NULL, "POST", path, body, 10000, NULL);
        LOG("NOTE player result %s", r == R_OK ? "sent" : r == R_RATE ? "rate limited" : r == R_NET ? "no connection" : "refused");
    }
    cJSON_free(body);
    if (r == R_BAD) {
        static const char *words[] = { "", "resume", "pause", "next", "previous" };
        char *vb = voice_body(&ec, words[cmd]);
        if (vb) {
            LOG("NOTE voice command via %s -> %s", ec.name, words[cmd]);
            r = api(e, NULL, "POST", "/api/behaviors/preview", vb, 10000, NULL);
            cJSON_free(vb);
            LOG("NOTE voice result %s", r == R_OK ? "sent" : r == R_RATE ? "rate limited" : r == R_NET ? "no connection" : "failed");
        }
    }
    e->next_send_ok = now(e) + (uint64_t)e->gap_ms;
    int requeued = 0;
    if (r != R_OK && r != R_LOGIN && job->hot && !(r == R_RATE && (requeued = requeue_retry(e, job))))
        say(e, PC_TOAST_PROBLEM, "%s: %s didn't go through", elabel(&ec), cmd == PC_PAUSE ? "pause" : cmd == PC_PLAY ? "play" : "that");
    if (r == R_OK) media_result(e, serial, 1, cmd, "");
    else if (r == R_RATE && (requeued || (!job->hot && requeue_retry(e, job)))) media_result(e, serial, 0, cmd, "Amazon is busy. Retrying...");
    else if (r == R_RATE) media_result(e, serial, 0, cmd, "Amazon stayed busy, so that didn't go through. Try again in a minute.");
    else if (r == R_NET) media_result(e, serial, 0, cmd, "Could not reach Amazon.");
    else if (r == R_LOGIN) { media_result(e, serial, 0, cmd, ""); go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again."); }
    else media_result(e, serial, 0, cmd, "The Echo didn't accept that. Nothing may be playing.");
}
static void plug_result(pc_engine *e, const char *id, int ok, int on, const char *msg) {
    L(e);
    for (int i = 0; i < e->m.nplugs; i++) {
        pc_plug *p = &e->m.plugs[i];
        if (strcmp(p->id, id) != 0) continue;
        p->sending = queued_send_for(e, id);
        if (ok) {
            if (on && p->on != 1) p->on_since = now(e);
            if (!on) { p->on_since = 0; p->auto_try = 0; p->auto_due = 0; }
            p->on = on; p->reachable = 1;
        }
        xstrlcpy(p->msg, msg, sizeof p->msg);
    }
    e->m.version++;
    U(e);
    notify(e);
}
static void run_send(pc_engine *e, const pc_job *job) {
    const char *id = job->plug_id;
    int on = job->on;
    pc_echo ec; pc_plug pl;
    memset(&ec, 0, sizeof ec); memset(&pl, 0, sizeof pl);
    int have_echo = 0, have_plug = 0;
    L(e);
    const pc_echo *pe = pick_echo(&e->m);
    if (pe) { ec = *pe; have_echo = 1; }
    for (int i = 0; i < e->m.nplugs; i++) if (strcmp(e->m.plugs[i].id, id) == 0) { pl = e->m.plugs[i]; have_plug = 1; }
    int ready = e->m.phase == PH_READY;
    U(e);
    if (!have_plug) return;
    if (!ready) { plug_result(e, id, 0, on, "Not connected to Alexa right now."); return; }
    if (!have_echo) { plug_result(e, id, 0, on, "No Echo is online to send the command through."); return; }
    char text[200];
    snprintf(text, sizeof text, "turn %s %s", on ? "on" : "off", pl.name);
    char *body = voice_body(&ec, text);
    if (!body) { plug_result(e, id, 0, on, "Out of memory."); return; }
    ascii_lower(text);
    if (job->tries) LOG("NOTE voice command via %s -> %s (retry %d)", ec.name, text, job->tries);
    else LOG("NOTE voice command via %s -> %s", ec.name, text);
    int r = api(e, NULL, "POST", "/api/behaviors/preview", body, 10000, NULL);
    cJSON_free(body);
    LOG("NOTE voice result %s", r == R_OK ? "sent" : r == R_RATE ? "rate limited" : r == R_NET ? "no connection" : "failed");
    e->next_send_ok = now(e) + (uint64_t)e->gap_ms;
    int requeued = r == R_RATE && requeue_retry(e, job);
    if (r == R_OK) plug_result(e, id, 1, on, "");
    else if (requeued) plug_result(e, id, 0, on, "Amazon is busy. Retrying...");
    else if (r == R_RATE) plug_result(e, id, 0, on, "Amazon stayed busy for 45 seconds, so this didn't go through. Press again in a minute.");
    else if (r == R_NET) plug_result(e, id, 0, on, "Could not reach Amazon. Check the internet connection.");
    else if (r == R_LOGIN) { plug_result(e, id, 0, on, ""); go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again."); }
    else plug_result(e, id, 0, on, "Amazon did not accept the command. Try again in a moment.");
    if (job->hot && r != R_OK && !requeued) say(e, PC_TOAST_PROBLEM, "%s: didn't go through", plabel(&pl));
}

/* ---------- keypad: plug toggle ---------- */
static int find_plug_by_name(const pc_model *m, const char *name) {   /* exact (any case), else the one plug whose name contains it */
    int hit = -1, cnt = 0;
    if (!name[0]) return -1;
    for (int i = 0; i < m->nplugs; i++) if (ci_cmp(m->plugs[i].name, name) == 0) return i;
    for (int i = 0; i < m->nplugs; i++) if (m->plugs[i].label[0] && ci_cmp(m->plugs[i].label, name) == 0) return i;
    for (int i = 0; i < m->nplugs; i++) if (ci_contains(m->plugs[i].name, name)) { hit = i; cnt++; }
    return cnt == 1 ? hit : -1;
}
static void post_media_locked(pc_engine *e, const char *serial, int cmd, int hot);
/* the knob was pressed: look at what its Echo is playing right now, then pause it or play it */
static void run_knob_pp(pc_engine *e) {
    char serial[80], name[128] = "", msg[160];
    int n, i, queued = -1;
    L(e);
    n = e->kpp_n; e->kpp_n = 0;
    xstrlcpy(serial, e->kpp_serial, sizeof serial);
    i = echo_index(&e->m, serial);
    if (i >= 0) xstrlcpy(name, elabel(&e->m.echos[i]), sizeof name);
    for (int q = 0; q < e->qn; q++)
        if (e->q[q].type == J_MEDIA && !strcmp(e->q[q].plug_id, serial) && (e->q[q].on == PC_PLAY || e->q[q].on == PC_PAUSE)) queued = q;
    if ((n & 1) && i >= 0 && queued >= 0) {      /* a play or pause is still on its way: this press asks for the other one */
        int cmd = e->q[queued].on == PC_PLAY ? PC_PAUSE : PC_PLAY;
        e->q[queued].on = cmd; e->q[queued].first_ms = 0; e->q[queued].tries = 0; e->q[queued].hot = 1;
        snprintf(msg, sizeof msg, "%s: %s", name, cmd == PC_PAUSE ? "pausing" : "resuming");
        toast_locked(e, PC_TOAST_INFO, msg, -1, -1);
        e->m.version++;
    }
    U(e);
    if (!(n & 1) || i < 0) return;               /* pressed an even number of times before it was looked at: nothing to do */
    if (queued >= 0) { LOG("NOTE knob press: %s, the waiting command flipped", name); notify(e); if (e->p.wake) e->p.wake(e->p.ctx); return; }
    int r = np_fetch(e, serial);
    if (r < 0) { say(e, PC_TOAST_PROBLEM, "Sign in to Amazon again"); return; }
    L(e);
    i = echo_index(&e->m, serial);
    int fresh = r > 0 || (e->np_ok_at && now(e) - e->np_ok_at < KNOB_FRESH_MS);
    int st = i >= 0 ? e->m.echos[i].np_state : 0;
    if (i >= 0 && fresh) {
        int cmd = st == 1 ? PC_PAUSE : PC_PLAY;
        post_media_locked(e, serial, cmd, 1);
        snprintf(msg, sizeof msg, "%s: %s", name, cmd == PC_PAUSE ? "pausing" : "resuming");
        toast_locked(e, PC_TOAST_INFO, msg, -1, -1);
        snprintf(e->klog, sizeof e->klog, "NOTE knob press: %.100s is %s, sending %s", name, st == 1 ? "playing" : st == 2 ? "paused" : "not playing", cmd == PC_PAUSE ? "pause" : "play");
    }
    U(e);
    if (i < 0) return;
    if (!fresh) { say(e, PC_TOAST_PROBLEM, "%s: couldn't check what's playing", name); return; }
    notify(e);
    if (e->p.wake) e->p.wake(e->p.ctx);
}
static void run_toggle(pc_engine *e, const pc_job *job) {
    int idx = job->on;
    char want[128], id[80] = "", name[128] = "";
    int ready, pi, sending = 0, pend = 0;
    if (idx < 0 || idx >= PC_HOTKEYS) return;
    L(e);
    xstrlcpy(want, e->hk_plug[idx], sizeof want);
    ready = e->m.phase == PH_READY;
    U(e);
    if (!want[0]) return;
    if (!ready) { say(e, PC_TOAST_PROBLEM, "%s: not connected to Alexa", want); return; }
    L(e);
    pi = find_plug_by_name(&e->m, want);
    if (pi >= 0) {
        xstrlcpy(id, e->m.plugs[pi].id, sizeof id);
        xstrlcpy(name, plabel(&e->m.plugs[pi]), sizeof name);
        sending = e->m.plugs[pi].sending;
        pend = e->m.plugs[pi].pending_on;
    }
    U(e);
    if (pi < 0) { LOG("NOTE hotkey %d: no plug named '%s'", idx + 1, want); say(e, PC_TOAST_PROBLEM, "No plug named \"%s\"", want); return; }
    int cur;
    if (sending) cur = pend;          /* a command for this plug is already on its way: flip what it is about to do */
    else {
        int r = query_states(e);      /* check the plug's real state first */
        if (r == R_LOGIN) { go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again."); say(e, PC_TOAST_PROBLEM, "Sign in to Amazon again"); return; }
        int reach = 0, fresh;
        L(e);
        if (r == R_OK) e->m.last_state_ok = now(e);
        fresh = r == R_OK || (e->m.last_state_ok && now(e) - e->m.last_state_ok < TOGGLE_CACHE_MS);
        pi = -1;
        for (int i = 0; i < e->m.nplugs; i++) if (strcmp(e->m.plugs[i].id, id) == 0) pi = i;
        cur = pi >= 0 ? e->m.plugs[pi].on : -1;
        reach = pi >= 0 ? e->m.plugs[pi].reachable : 0;
        U(e);
        if (!fresh) { say(e, PC_TOAST_PROBLEM, "%s: couldn't check its status", name); return; }
        if (!reach) { say(e, PC_TOAST_PROBLEM, "%s: not responding", name); return; }
        if (cur < 0) { say(e, PC_TOAST_PROBLEM, "%s: status unknown", name); return; }
    }
    int target = cur ? 0 : 1;
    L(e);
    post_send_locked(e, id, target, 1);
    {   char msg[160];
        snprintf(msg, sizeof msg, "%s: turning %s", name, target ? "on" : "off");
        toast_locked(e, target ? PC_TOAST_ON : PC_TOAST_OFF, msg, -1, -1);
    }
    U(e);
    LOG("NOTE hotkey %d: %s is %s, turning it %s", idx + 1, name, cur ? "on" : "off", target ? "on" : "off");
    notify(e);
    if (e->p.wake) e->p.wake(e->p.ctx);
}


/* ---------- automatic turn-off ---------- */
static void fmt_minutes(char *out, size_t n, int m) {
    if (m < 60) snprintf(out, n, "%d min", m);
    else if (m % 60) snprintf(out, n, "%d h %d min", m / 60, m % 60);
    else snprintf(out, n, "%d h", m / 60);
}
static void fmt_clock(char *out, size_t n, int m) {
    int h = m / 60, mm = m % 60;
    snprintf(out, n, "%d:%02d %s", h % 12 ? h % 12 : 12, mm, h < 12 ? "AM" : "PM");
}
/* After a successful status check: turn off plugs that have been on too long, or that are on when their
   time of day comes round. Only plugs the check just saw on; a turn-off that didn't work is tried again later. */
static void autooff_eval(pc_engine *e) {
    int day = 0, min = -1;
    if (e->p.local_now) e->p.local_now(e->p.ctx, &day, &min);
    char msg[160] = "", names[160] = "", logs[4][200];
    int nfired = 0, nl = 0;
    L(e);
    uint64_t t = now(e);
    int clock_ok = e->eval_set && min >= 0 && min < 24 * 60;
    for (int i = 0; i < e->m.nplugs; i++) {
        pc_plug *p = &e->m.plugs[i];
        if (p->on != 1 || p->sending || !p->reachable) continue;
        if (p->auto_try && t - p->auto_try < AUTO_RETRY_MS) continue;
        int why = 0;
        if (p->auto_min > 0 && p->on_since && t - p->on_since >= (uint64_t)p->auto_min * 60000u) why = 1;
        if (!why && p->off_at >= 0 && clock_ok) {
            if (day == e->eval_day) why = p->off_at > e->eval_min && p->off_at <= min ? 2 : 0;
            else why = p->off_at > e->eval_min || p->off_at <= min ? 2 : 0;   /* passed midnight since the last look */
            if (why) p->auto_due = 3;
        }
        if (!why && p->auto_due > 0 && p->off_at >= 0) why = 2;            /* it didn't work last time: again */
        if (why == 2) p->auto_due--;
        if (!why) continue;
        char what[40];
        if (why == 1) fmt_minutes(what, sizeof what, p->auto_min); else fmt_clock(what, sizeof what, p->off_at);
        p->auto_try = t;
        post_send_locked(e, p->id, 0, 1);
        if (nfired == 0) snprintf(msg, sizeof msg, why == 1 ? "%s: on for %s, turning off" : "%s: it's %s, turning off", plabel(p), what);
        if (nfired == 0) xstrlcpy(names, "Turning off: ", sizeof names);
        else strncat(names, ", ", sizeof names - strlen(names) - 1);
        strncat(names, plabel(p), sizeof names - strlen(names) - 1);
        nfired++;
        if (nl < 4) snprintf(logs[nl++], sizeof logs[0], "NOTE auto-off: %s (%s %s)", p->name, why == 1 ? "on for" : "time", what);
    }
    if (min >= 0 && min < 24 * 60) { e->eval_day = day; e->eval_min = min; e->eval_set = 1; }
    if (nfired) toast_locked(e, PC_TOAST_OFF, nfired > 1 ? names : msg, -1, -1);
    U(e);
    for (int k = 0; k < nl; k++) LOG("%s", logs[k]);
    if (nfired) { notify(e); if (e->p.wake) e->p.wake(e->p.ctx); }
}

/* ---------- jobs ---------- */
static void run_states(pc_engine *e) {
    L(e);
    int ok = e->m.phase == PH_READY && e->m.nplugs > 0 && now(e) >= e->m.state_pause_until;
    U(e);
    if (!ok) return;
    int r = query_states(e);
    uint64_t t = now(e);
    L(e);
    if (r == R_OK) { e->m.last_state_ok = t; e->m.state_pause_until = t + STATE_GAP_MS; }
    else e->m.state_pause_until = t + (r == R_RATE ? STATE_RATE_PAUSE_MS : STATE_FAIL_PAUSE_MS);
    e->m.version++;
    U(e);
    if (r == R_RATE) LOG("NOTE status check: Amazon asked to slow down; pausing checks");
    if (r == R_LOGIN) go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again.");
    notify(e);
    if (r == R_OK) autooff_eval(e);
}
static int finish_startup(pc_engine *e) {
    /* alexa-remote2 init(): check the sign-in, then find the regional API address */
    int r = api_call(e, NULL, "GET", "/api/customer-status", NULL, 10000, NULL, NULL);
    if (r == R_AUTH) {
        LOG("NOTE sign-in not accepted; refreshing");
        r = refresh_cookies(e);
        if (r == R_OK) r = api_call(e, NULL, "GET", "/api/customer-status", NULL, 10000, NULL, NULL);
        if (r == R_AUTH) r = R_LOGIN;
    }
    if (r == R_LOGIN) { go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again."); return r; }
    if (r == R_NET) { set_status(e, PH_OFFLINE, "Can't reach Amazon right now. Trying again in a minute."); return r; }
    LOG("NOTE Authentication checked: %s", r == R_OK ? "true" : "unknown");
    cJSON *ep = NULL;
    char alexa_host[96];
    snprintf(alexa_host, sizeof alexa_host, "alexa.%s", e->page);
    if (api_call(e, alexa_host, "GET", "/api/endpoints", NULL, 10000, &ep, NULL) == R_OK && jstr(ep, "websiteApiUrl")) {
        const char *u = jstr(ep, "websiteApiUrl");
        if (strncmp(u, "https://", 8) == 0) u += 8; else if (strncmp(u, "http://", 7) == 0) u += 7;
        char h[128]; xstrlcpy(h, u, sizeof h);
        h[strcspn(h, "/")] = 0;
        if (h[0]) xstrlcpy(e->api_host, h, sizeof e->api_host);
        LOG("NOTE API address %s", e->api_host);
    }
    cJSON_Delete(ep);
    r = load_plugs(e);
    if (r == R_LOGIN) { go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again."); return r; }
    if (r != R_OK) { set_status(e, PH_OFFLINE, r == R_RATE ? "Amazon is busy right now. Trying again in a minute." : "Can't reach Amazon right now. Trying again in a minute."); return r; }
    r = load_echos(e);
    if (r == R_LOGIN) { go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again."); return r; }
    set_status(e, PH_READY, "");
    L(e); e->m.state_pause_until = 0; U(e);
    run_states(e);
    run_read_volume(e);
    return R_OK;
}
static void run_startup(pc_engine *e) {
    int was_ready;
    L(e); was_ready = e->m.phase == PH_READY; U(e);
    if (!was_ready) set_status(e, PH_STARTING, "");
    load_settings(e);
    ensure_keypad_settings(e);
    load_session(e);
    snprintf(e->api_host, sizeof e->api_host, "alexa.%s", e->page);
    if (!have_session(e)) {
        if (e->login && jstr(e->login, "refreshToken") && refresh_cookies(e) == R_OK) { /* fall through */ }
        else { go_signed_out(e, ""); return; }
    } else {
        double age = e->p.wall_ms(e->p.ctx) - (cJSON_IsNumber(cJSON_GetObjectItemCaseSensitive(e->login, "tokenDate")) ? cJSON_GetObjectItemCaseSensitive(e->login, "tokenDate")->valuedouble : 0);
        int checked = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(e->settings, "trayChecked"));
        if (age > REFRESH_AGE_MS || !checked) {
            /* If this fails for any reason, carry on with the cookie we have: it may well still work.
               Only a 401 from Amazon below (after one more refresh attempt) leads to "signed out". */
            int r = refresh_cookies(e);
            if (r == R_OK && !checked) {
                cJSON_DeleteItemFromObjectCaseSensitive(e->settings, "trayChecked");
                cJSON_AddTrueToObject(e->settings, "trayChecked");
                save_json(e, "settings.json", e->settings);
            }
        }
    }
    finish_startup(e);
}
static void run_reload(pc_engine *e) {
    L(e); int ready = e->m.phase == PH_READY; U(e);
    if (!ready) { run_startup(e); return; }
    int r = load_plugs(e);
    if (r == R_LOGIN) { go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again."); return; }
    if (r == R_OK) load_echos(e);
    L(e); e->m.state_pause_until = 0; U(e);
    run_states(e);
    run_read_volume(e);
}
static void run_refresh_if_old(pc_engine *e) {
    if (!have_session(e) || !e->login) return;
    const cJSON *td = cJSON_GetObjectItemCaseSensitive(e->login, "tokenDate");
    double age = e->p.wall_ms(e->p.ctx) - (cJSON_IsNumber(td) ? td->valuedouble : 0);
    if (age < REFRESH_AGE_RUNNING_MS) return;
    if (refresh_cookies(e) == R_LOGIN) go_signed_out(e, "Your Amazon sign-in has expired. Please sign in again.");
}
static void login_fail(pc_engine *e, const char *msg, int phase_back) {
    L(e);
    xstrlcpy(e->m.login_error, msg, sizeof e->m.login_error);
    e->m.version++;
    U(e);
    set_status(e, phase_back, "");
}
/* alexa-cookie2 handleTokenRegistration(): register this app with the code from the sign-in page */
static void run_login(pc_engine *e, const char *pasted) {
    int prev;
    L(e);
    prev = e->m.phase == PH_SIGNING_IN ? PH_SIGNED_OUT : e->m.phase;
    e->m.login_error[0] = 0;
    e->m.login_done = 0;
    int ready = e->li_ready;
    char dev_id[160], verifier[64], serial[40];
    xstrlcpy(dev_id, e->li_device_id, sizeof dev_id);
    xstrlcpy(verifier, e->li_verifier, sizeof verifier);
    xstrlcpy(serial, e->li_serial, sizeof serial);
    U(e);
    char *code = query_param(pasted, "openid.oa2.authorization_code");
    if (!ready || !code || !*code) { free(code); login_fail(e, "That address does not contain the sign-in code. Copy the whole address of the \"page not found\" page.", prev); return; }
    set_status(e, PH_SIGNING_IN, "");
    load_settings(e);
    cJSON *rb = cJSON_CreateObject();
    cJSON *ext = cJSON_AddArrayToObject(rb, "requested_extensions");
    cJSON_AddItemToArray(ext, cJSON_CreateString("device_info"));
    cJSON_AddItemToArray(ext, cJSON_CreateString("customer_info"));
    cJSON *ck = cJSON_AddObjectToObject(rb, "cookies");
    cJSON_AddArrayToObject(ck, "website_cookies");
    cJSON_AddStringToObject(ck, "domain", "." BASE_PAGE);
    cJSON *rd = cJSON_AddObjectToObject(rb, "registration_data");
    cJSON_AddStringToObject(rd, "domain", "Device");
    cJSON_AddStringToObject(rd, "app_version", APP_VERSION);
    cJSON_AddStringToObject(rd, "device_type", "A2IVLV5VM2W81");
    cJSON_AddStringToObject(rd, "device_name", "%FIRST_NAME%'s%DUPE_STRATEGY_1ST%" NEW_APP_NAME);
    cJSON_AddStringToObject(rd, "os_version", "18.3.1");
    cJSON_AddStringToObject(rd, "device_serial", serial);
    cJSON_AddStringToObject(rd, "device_model", "iPhone");
    cJSON_AddStringToObject(rd, "app_name", NEW_APP_NAME);
    cJSON_AddStringToObject(rd, "software_version", "1");
    cJSON *ad = cJSON_AddObjectToObject(rb, "auth_data");
    cJSON_AddStringToObject(ad, "client_id", dev_id);
    cJSON_AddStringToObject(ad, "authorization_code", code);
    cJSON_AddStringToObject(ad, "code_verifier", verifier);
    cJSON_AddStringToObject(ad, "code_algorithm", "SHA-256");
    cJSON_AddStringToObject(ad, "client_domain", "DeviceLegacy");
    cJSON_AddObjectToObject(rb, "user_context_map");
    cJSON *tt = cJSON_AddArrayToObject(rb, "requested_token_type");
    cJSON_AddItemToArray(tt, cJSON_CreateString("bearer"));
    cJSON_AddItemToArray(tt, cJSON_CreateString("mac_dms"));
    cJSON_AddItemToArray(tt, cJSON_CreateString("website_cookies"));
    char *body = cJSON_PrintUnformatted(rb);
    cJSON_Delete(rb);
    free(code);
    if (!body) { login_fail(e, "Out of memory.", prev); return; }
    pc_http_req rq; memset(&rq, 0, sizeof rq);
    rq.method = "POST"; rq.host = "api." BASE_PAGE; rq.path = "/auth/register";
    rq.body = body; rq.body_len = strlen(body); rq.timeout_ms = 30000;
    hdr(&rq, "User-Agent", UA_APP);
    hdr(&rq, "Accept-Language", e->lang);
    hdr(&rq, "Accept-Charset", "utf-8");
    hdr(&rq, "Content-Type", "application/json");
    hdr(&rq, "Accept", "application/json");
    hdr(&rq, "x-amzn-identity-auth-domain", "api." BASE_PAGE);
    char *login_cookie = xstrdup("");
    pc_http_resp rs;
    int ok = cookie_request(e, &rq, &login_cookie, &rs);
    cJSON_free(body);
    if (!ok) { pc_resp_free(&rs); free(login_cookie); login_fail(e, "Could not reach Amazon. Check the internet connection and try again.", prev); return; }
    cJSON *j = cJSON_ParseWithLength(sb_str(&rs.body), rs.body.len);
    const cJSON *tokens = j ? jget(j, "response.success.tokens") : NULL;
    const char *rt0 = jstr(cJSON_GetObjectItemCaseSensitive(tokens, "bearer"), "refresh_token");
    char rt[2048];                          /* copy: the response is freed below */
    xstrlcpy(rt, rt0, sizeof rt);
    if (!rt0 || !*rt0 || strlen(rt0) >= sizeof rt) {
        const char *msg = j ? jstr(jget(j, "response.error"), "message") : NULL;
        const char *codes = j ? jstr(jget(j, "response.error"), "code") : NULL;
        LOG("NOTE sign-in registration failed: HTTP %d %s", rs.status, codes ? codes : "");
        char m[256];
        snprintf(m, sizeof m, "Amazon did not accept the sign-in%s%s. Start again with \"Open sign-in page\" (each sign-in code works only once).", msg ? ": " : "", msg ? msg : "");
        cJSON_Delete(j); pc_resp_free(&rs); free(login_cookie);
        login_fail(e, m, prev);
        return;
    }
    char *c = add_cookies(login_cookie, rs.setc, rs.nsetc);
    free(login_cookie); login_cookie = c ? c : xstrdup("");
    const cJSON *wc = cJSON_GetObjectItemCaseSensitive(tokens, "website_cookies"), *it;
    cJSON_ArrayForEach(it, wc) {
        const char *n = jstr(it, "Name"), *v = jstr(it, "Value");
        if (!n || !v) continue;
        char *sc = (char *)malloc(strlen(n) + strlen(v) + 3);
        if (!sc) continue;
        sprintf(sc, "%s=%s;", n, v);
        char *c2 = add_cookies(login_cookie, &sc, 1);
        free(sc);
        if (c2) { free(login_cookie); login_cookie = c2; }
    }
    cJSON *newlogin = cJSON_CreateObject();
    set_jstr(newlogin, "loginCookie", login_cookie);
    set_jstr(newlogin, "deviceId", dev_id);
    set_jstr(newlogin, "deviceAppName", NEW_APP_NAME);
    set_jstr(newlogin, "deviceSerial", serial);
    set_jstr(newlogin, "refreshToken", rt);
    const cJSON *mac = cJSON_GetObjectItemCaseSensitive(tokens, "mac_dms");
    if (mac) cJSON_AddItemToObject(newlogin, "macDms", cJSON_Duplicate(mac, 1));
    set_jnum(newlogin, "tokenDate", e->p.wall_ms(e->p.ctx));
    free(login_cookie);
    cJSON_Delete(j);
    pc_resp_free(&rs);
    LOG("NOTE sign-in registered");
    /* the new sign-in only replaces the old one once cookies and csrf were obtained */
    cJSON *old_login = e->login;
    char old_app[64]; xstrlcpy(old_app, e->app_name, sizeof old_app);
    e->login = newlogin;
    xstrlcpy(e->app_name, NEW_APP_NAME, sizeof e->app_name);
    char *cookie = NULL, *csrf = NULL;
    int r = get_local_cookies(e, rt, &cookie);
    if (r == R_OK) r = get_csrf(e, &cookie, &csrf);
    if (r != R_OK) {
        free(cookie); free(csrf);
        cJSON_Delete(newlogin);
        e->login = old_login;
        xstrlcpy(e->app_name, old_app, sizeof e->app_name);
        login_fail(e, "Signed in, but Amazon did not hand out the Alexa cookies. Please try again.", prev);
        return;
    }
    cJSON_Delete(old_login);
    store_session(e, cookie, csrf);
    free(cookie); free(csrf);
    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(e->settings, "trayChecked"))) {
        cJSON_DeleteItemFromObjectCaseSensitive(e->settings, "trayChecked");
        cJSON_AddTrueToObject(e->settings, "trayChecked");
        save_json(e, "settings.json", e->settings);
    }
    L(e);
    e->li_ready = 0;
    e->m.login_done = 1;
    e->m.version++;
    U(e);
    snprintf(e->api_host, sizeof e->api_host, "alexa.%s", e->page);
    set_status(e, PH_STARTING, "");
    finish_startup(e);
}
static void run_signout(pc_engine *e) {
    e->p.delete_file(e->p.ctx, "login.json");
    cJSON_Delete(e->login); e->login = NULL;
    LOG("NOTE signed out");
    go_signed_out(e, "");
}

/* ---------- public ---------- */
pc_engine *pc_engine_new(const pc_platform *p) {
    pc_engine *e = (pc_engine *)calloc(1, sizeof *e);
    if (!e) return NULL;
    e->p = *p;
    e->settings = cJSON_CreateObject();
    xstrlcpy(e->page, "amazon.com", sizeof e->page);
    xstrlcpy(e->lang, "en-US", sizeof e->lang);
    xstrlcpy(e->app_name, OLD_APP_NAME, sizeof e->app_name);
    snprintf(e->api_host, sizeof e->api_host, "alexa.%s", e->page);
    e->m.phase = PH_STARTING;
    hotkey_defaults(e);
    key_defaults(e);
    xstrlcpy(e->knob_name, PC_DEFAULT_ECHO, sizeof e->knob_name);
    e->knob_step = 5;
    e->auto_update = 1; e->toast_on = 1; e->toast_len = 1; e->poll_s = 5; e->gap_ms = SEND_GAP_MS; e->show_np = 1;
    return e;
}
void pc_engine_free(pc_engine *e) {
    if (!e) return;
    for (int i = 0; i < e->qn; i++) free(e->q[i].text);
    for (int i = 0; i < 8; i++) free(e->art[i].data);
    clear_session(e);
    cJSON_Delete(e->login);
    cJSON_Delete(e->settings);
    free(e);
}
void pc_post(pc_engine *e, int type) {
    L(e);
    post_locked(e, type);
    U(e);
    if (e->p.wake) e->p.wake(e->p.ctx);
}
void pc_post_send(pc_engine *e, const char *plug_id, int on) {
    L(e);
    post_send_locked(e, plug_id, on, 0);
    U(e);
    notify(e);
    if (e->p.wake) e->p.wake(e->p.ctx);
}
void pc_post_volume(pc_engine *e, const char *serial, int volume) { pc_post_volumes(e, &serial, 1, volume); }
void pc_post_volumes(pc_engine *e, const char *const *serials, int n, int volume) {
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    L(e);                            /* queued under one lock, so they leave together */
    for (int k = 0; k < n; k++) if (serials[k] && *serials[k]) post_volume_locked(e, serials[k], volume, 0);
    U(e);
    notify(e);
    if (e->p.wake) e->p.wake(e->p.ctx);
}

/* ---------- keypad ---------- */
int pc_hotkey_plug(pc_engine *e, int idx, char *out, size_t sz) {
    if (idx < 0 || idx >= PC_HOTKEYS || !sz) return 0;
    L(e);
    xstrlcpy(out, e->hk_plug[idx], sz);
    U(e);
    return out[0] != 0;
}
void pc_hotkey_toggle(pc_engine *e, int idx) {
    if (idx < 0 || idx >= PC_HOTKEYS) return;
    L(e);
    int room = e->hk_plug[idx][0] && e->qn < (int)(sizeof e->q / sizeof *e->q);
    if (room) {      /* not merged: a second press while the first is still being worked on flips it again */
        pc_job *j = &e->q[e->qn++];
        memset(j, 0, sizeof *j);
        j->type = J_TOGGLE; j->on = idx;
    }
    U(e);
    if (room && e->p.wake) e->p.wake(e->p.ctx);
}
static int knob_echo_idx(pc_engine *e) {   /* lock held */
    if (e->knob_name[0])
        for (int i = 0; i < e->m.nechos; i++)
            if (ci_cmp(e->m.echos[i].name, e->knob_name) == 0 || ci_cmp(e->m.echos[i].label, e->knob_name) == 0) return i;
    return echo_index(&e->m, e->m.echo_used_serial);
}
static int knob_target(const pc_engine *e) {
    int v = e->knob_from + e->knob_delta;
    return v < 0 ? 0 : v > 100 ? 100 : v;
}
/* lock held: the other Echos that move with the knob's one: Link is on in the panel and the knob's Echo has a slider */
static int knob_linked(const pc_engine *e, const char *serial, int out[PC_MAXV]) {
    int n = 0, mine = 0;
    if (!e->m.vol_linked) return 0;
    for (int k = 0; k < e->m.nvol; k++) if (!strcmp(e->m.echos[e->m.vol_echo[k]].serial, serial)) mine = 1;
    if (!mine) return 0;
    for (int k = 0; k < e->m.nvol; k++) {
        int o = e->m.vol_echo[k];
        if (strcmp(e->m.echos[o].serial, serial) != 0 && e->m.echos[o].online) out[n++] = o;
    }
    return n;
}
static void knob_show(pc_engine *e) {   /* lock held: the volume pop-up */
    int i = echo_index(&e->m, e->knob_serial), oth[PC_MAXV];
    char nm[160];
    xstrlcpy(nm, i >= 0 ? elabel(&e->m.echos[i]) : "Echo", sizeof nm);
    int nl = i >= 0 ? knob_linked(e, e->knob_serial, oth) : 0;
    if (nl == 1) snprintf(nm + strlen(nm), sizeof nm - strlen(nm), " + %.60s", elabel(&e->m.echos[oth[0]]));
    else if (nl > 1) snprintf(nm + strlen(nm), sizeof nm - strlen(nm), " + %d linked", nl);
    toast_locked(e, PC_TOAST_VOLUME, nm, e->knob_wait ? -1 : e->knob_from, e->knob_wait ? -1 : knob_target(e));
}
static int knob_echo_check(pc_engine *e) {   /* lock held: the knob's Echo, or -1 (a pop-up says why) */
    int i = knob_echo_idx(e);
    if (e->m.phase != PH_READY) { toast_locked(e, PC_TOAST_PROBLEM, "Not connected to Alexa", -1, -1); return -1; }
    if (i < 0) { toast_locked(e, PC_TOAST_PROBLEM, "No Echo found for the knob", -1, -1); return -1; }
    if (!e->m.echos[i].online) {
        char msg[160];
        snprintf(msg, sizeof msg, "%s is offline", elabel(&e->m.echos[i]));
        toast_locked(e, PC_TOAST_PROBLEM, msg, -1, -1);
        return -1;
    }
    return i;
}
static int knob_begin(pc_engine *e, int dir) {   /* lock held; 0 = refused (a pop-up says why) */
    int i = knob_echo_check(e);
    if (i < 0) return 0;
    pc_echo *ec = &e->m.echos[i];
    uint64_t t = now(e);
    if (!(e->knob_active && !strcmp(e->knob_serial, ec->serial))) {
        e->knob_active = 1;
        xstrlcpy(e->knob_serial, ec->serial, sizeof e->knob_serial);
        e->knob_delta = 0;
        if (ec->volume >= 0 && (ec->vsending || (ec->vol_at && t - ec->vol_at < KNOB_FRESH_MS))) {
            e->knob_from = ec->volume; e->knob_wait = 0;      /* we know it (or it is being set right now) */
        } else {
            e->knob_from = -1; e->knob_wait = 1;              /* read it first: it may have been changed from elsewhere */
            e->knob_read_req = t; e->knob_read_gen = e->vol_reads;
            post_locked(e, J_READ_VOLUME);
        }
    }
    e->knob_last = t;
    e->knob_delta += dir * e->knob_step;
    knob_show(e);
    e->m.version++;
    return 1;
}
void pc_knob_turn(pc_engine *e, int dir) {
    if (!dir) return;
    L(e);
    int ok = knob_begin(e, dir > 0 ? 1 : -1);
    U(e);
    notify(e);
    if (ok && e->p.wake) e->p.wake(e->p.ctx);
}
void pc_knob_press(pc_engine *e) {
    L(e);
    int i = knob_echo_check(e);
    if (i >= 0) {
        if (strcmp(e->kpp_serial, e->m.echos[i].serial) != 0) { e->kpp_n = 0; xstrlcpy(e->kpp_serial, e->m.echos[i].serial, sizeof e->kpp_serial); }
        e->kpp_n++;
        post_locked(e, J_KNOB_PP);
    }
    e->m.version++;
    U(e);
    notify(e);
    if (i >= 0 && e->p.wake) e->p.wake(e->p.ctx);
}
static void knob_stop(pc_engine *e, const char *what, const char *name) {   /* lock held */
    char msg[160];
    snprintf(msg, sizeof msg, "%s: %s", name, what);
    toast_locked(e, PC_TOAST_PROBLEM, msg, -1, -1);
    e->knob_active = 0; e->knob_wait = 0; e->knob_delta = 0;
}
/* lock held. Finishes what the knob started once the volume is known and the turning has paused.
   Returns how long until it needs looking at again (0 = nothing waiting); *changed = the model changed. */
static uint64_t knob_service(pc_engine *e, uint64_t t, int *changed) {
    if (!e->knob_active) return 0;
    int i = echo_index(&e->m, e->knob_serial);
    if (i < 0) { e->knob_active = 0; return 0; }
    pc_echo *ec = &e->m.echos[i];
    if (e->knob_wait) {
        if (e->vol_reads == e->knob_read_gen && t - e->knob_read_req < KNOB_READ_TIMEOUT_MS) return KNOB_READ_TIMEOUT_MS - (t - e->knob_read_req);
        if (e->vol_reads == e->knob_read_gen || !e->vol_read_good || ec->volume < 0) { knob_stop(e, "couldn't read the volume", elabel(ec)); *changed = 1; return 0; }
        e->knob_from = ec->volume; e->knob_wait = 0;      /* the read is back */
        knob_show(e);
        *changed = 1;
    }
    uint64_t since = t - e->knob_last;
    if (since < KNOB_DEBOUNCE_MS) return KNOB_DEBOUNCE_MS - since;
    int to = knob_target(e), from = e->knob_from;
    e->knob_active = 0; e->knob_delta = 0;
    if (to != from) { post_volume_locked(e, ec->serial, to, 1); snprintf(e->klog, sizeof e->klog, "NOTE knob: volume %d -> %d on %.80s", from, to, ec->name); }
    int oth[PC_MAXV], nl = knob_linked(e, ec->serial, oth);     /* Link on: the other sliders' Echos get the same volume, like in the panel */
    for (int k = 0; k < nl && to != from; k++) post_volume_locked(e, e->m.echos[oth[k]].serial, to, 1);
    if (nl && to != from) snprintf(e->klog + strlen(e->klog), sizeof e->klog - strlen(e->klog), " (+%d linked)", nl);
    *changed = 1;
    return 0;
}
/* ---------- the Settings window ---------- */
void pc_get_settings(pc_engine *e, pc_settings *st) {
    memset(st, 0, sizeof *st);
    L(e);
    xstrlcpy(st->echo_sel, e->m.echo_sel, sizeof st->echo_sel);
    st->vol_linked = e->m.vol_linked; st->show_np = e->show_np;
    st->nplugs = e->m.nplugs;
    for (int i = 0; i < e->m.nplugs; i++) {
        const pc_plug *p = &e->m.plugs[i];
        pc_plugset *o = &st->plugs[i];
        xstrlcpy(o->id, p->id, sizeof o->id);
        xstrlcpy(o->name, p->name, sizeof o->name);
        o->label[0] = 0;
        for (int k = 0; k < e->npopt; k++) if (!strcmp(e->popt[k].id, p->id)) xstrlcpy(o->label, e->popt[k].label, sizeof o->label);
        o->hidden = p->hidden; o->dot = p->dot; o->auto_min = p->auto_min; o->off_at = p->off_at;
    }
    st->nechos = e->m.nechos;
    for (int i = 0; i < e->m.nechos; i++) {
        const pc_echo *ec = &e->m.echos[i];
        pc_echoset *o = &st->echos[i];
        xstrlcpy(o->serial, ec->serial, sizeof o->serial);
        xstrlcpy(o->name, ec->name, sizeof o->name);
        for (int k = 0; k < e->nelab; k++) if (!strcmp(e->elab[k].serial, ec->serial)) xstrlcpy(o->label, e->elab[k].label, sizeof o->label);
        o->online = ec->online;
        for (int k = 0; k < e->m.nvol; k++) if (e->m.vol_echo[k] == i) o->slider = 1;
    }
    memcpy(st->hk_plug, e->hk_plug, sizeof st->hk_plug);
    memcpy(st->hk_key, e->hk_key, sizeof st->hk_key);
    xstrlcpy(st->knob_name, e->knob_name, sizeof st->knob_name);
    st->knob_step = e->knob_step; st->auto_update = e->auto_update;
    st->toast_on = e->toast_on; st->toast_len = e->toast_len; st->toast_sound = e->toast_sound;
    st->theme = e->theme; st->poll_s = e->poll_s; st->gap_ms = e->gap_ms; st->debug_log = e->debug_log;
    U(e);
}
void pc_apply_settings(pc_engine *e, const pc_settings *st) {
    L(e);
    xstrlcpy(e->m.echo_sel, st->echo_sel, sizeof e->m.echo_sel);
    e->m.vol_linked = st->vol_linked ? 1 : 0;
    e->show_np = st->show_np ? 1 : 0;
    for (int i = 0; i < st->nplugs && i < PC_MAXP; i++) {
        const pc_plugset *o = &st->plugs[i];
        int k = -1;
        for (int j = 0; j < e->npopt; j++) if (!strcmp(e->popt[j].id, o->id)) k = j;
        if (k < 0 && e->npopt < (int)(sizeof e->popt / sizeof *e->popt)) { k = e->npopt++; memset(&e->popt[k], 0, sizeof e->popt[k]); xstrlcpy(e->popt[k].id, o->id, sizeof e->popt[k].id); }
        if (k < 0) continue;
        xstrlcpy(e->popt[k].label, o->label, sizeof e->popt[k].label);
        e->popt[k].hidden = o->hidden ? 1 : 0; e->popt[k].dot = o->dot ? 1 : 0;
        e->popt[k].auto_min = clampi(o->auto_min, 0, 24 * 60);
        e->popt[k].off_at = o->off_at >= 0 && o->off_at < 24 * 60 ? o->off_at : -1;
    }
    for (int i = 0; i < st->nechos && i < PC_MAXE; i++) {
        const pc_echoset *o = &st->echos[i];
        int k = -1;
        for (int j = 0; j < e->nelab; j++) if (!strcmp(e->elab[j].serial, o->serial)) k = j;
        if (k < 0 && e->nelab < PC_MAXE) { k = e->nelab++; xstrlcpy(e->elab[k].serial, o->serial, sizeof e->elab[k].serial); }
        if (k >= 0) xstrlcpy(e->elab[k].label, o->label, sizeof e->elab[k].label);
    }
    {   /* volume sliders: the ones still ticked keep their order, newly ticked ones go after them */
        char keep[PC_MAXV][80];
        int n = 0;
        for (int k = 0; k < e->m.nvol && n < PC_MAXV; k++) {
            const char *sn = e->m.echos[e->m.vol_echo[k]].serial;
            for (int i = 0; i < st->nechos; i++) if (st->echos[i].slider && !strcmp(st->echos[i].serial, sn)) { xstrlcpy(keep[n++], sn, sizeof keep[0]); break; }
        }
        for (int i = 0; i < st->nechos && n < PC_MAXV; i++) {
            if (!st->echos[i].slider) continue;
            int dup = 0;
            for (int k = 0; k < n; k++) if (!strcmp(keep[k], st->echos[i].serial)) dup = 1;
            if (!dup) xstrlcpy(keep[n++], st->echos[i].serial, sizeof keep[0]);
        }
        e->nvol_sel = n;
        for (int k = 0; k < n; k++) xstrlcpy(e->vol_sel[k], keep[k], sizeof e->vol_sel[k]);
    }
    for (int k = 0; k < PC_HOTKEYS; k++) xstrlcpy(e->hk_plug[k], st->hk_plug[k], sizeof e->hk_plug[k]);
    for (int k = 0; k < PC_NKEYS; k++) e->hk_key[k] = st->hk_key[k] >= 0 && st->hk_key[k] < 0x10000 ? st->hk_key[k] : 0;
    xstrlcpy(e->knob_name, st->knob_name, sizeof e->knob_name);
    e->knob_step = clampi(st->knob_step, 1, 25);
    e->auto_update = st->auto_update ? 1 : 0;
    e->toast_on = st->toast_on ? 1 : 0; e->toast_len = clampi(st->toast_len, 0, 2); e->toast_sound = st->toast_sound ? 1 : 0;
    e->theme = clampi(st->theme, 0, 2);
    e->poll_s = clampi(st->poll_s, 5, 60);
    e->gap_ms = clampi(st->gap_ms, 1500, 5000);
    e->debug_log = st->debug_log ? 1 : 0;
    apply_opts_locked(e);
    update_echo_used(e);
    e->m.settings_seq++;
    e->m.version++;
    post_locked(e, J_SAVE_SETTINGS);
    U(e);
    notify(e);
    if (e->p.wake) e->p.wake(e->p.ctx);
}
static void jset(cJSON *o, const char *k, cJSON *v) {   /* replace o[k] with v */
    if (!v) return;
    cJSON_DeleteItemFromObjectCaseSensitive(o, k);
    cJSON_AddItemToObject(o, k, v);
}
static void run_save_settings(pc_engine *e) {
    static pc_settings st;              /* worker thread only */
    pc_get_settings(e, &st);
    cJSON *plugs = cJSON_CreateObject(), *labs = cJSON_CreateObject(), *hp = cJSON_CreateArray(), *hk = cJSON_CreateArray(), *ve = cJSON_CreateArray();
    if (!plugs || !labs || !hp || !hk || !ve) { cJSON_Delete(plugs); cJSON_Delete(labs); cJSON_Delete(hp); cJSON_Delete(hk); cJSON_Delete(ve); return; }
    L(e);
    for (int k = 0; k < e->npopt; k++) {   /* every plug ever set up, so a plug that is away for a while keeps its settings */
        if (!e->popt[k].label[0] && !e->popt[k].hidden && !e->popt[k].dot && !e->popt[k].auto_min && e->popt[k].off_at < 0) continue;
        cJSON *o = cJSON_CreateObject();
        if (!o) continue;
        if (e->popt[k].label[0]) cJSON_AddStringToObject(o, "label", e->popt[k].label);
        if (e->popt[k].hidden) cJSON_AddTrueToObject(o, "hidden");
        if (e->popt[k].dot) cJSON_AddTrueToObject(o, "dot");
        if (e->popt[k].auto_min) cJSON_AddNumberToObject(o, "autoOffMin", e->popt[k].auto_min);
        if (e->popt[k].off_at >= 0) cJSON_AddNumberToObject(o, "offAt", e->popt[k].off_at);
        cJSON_AddItemToObject(plugs, e->popt[k].id, o);
    }
    for (int k = 0; k < e->nelab; k++) if (e->elab[k].label[0]) cJSON_AddStringToObject(labs, e->elab[k].serial, e->elab[k].label);
    for (int k = 0; k < e->nvol_sel; k++) cJSON_AddItemToArray(ve, cJSON_CreateString(e->vol_sel[k]));
    U(e);
    for (int k = 0; k < PC_HOTKEYS; k++) cJSON_AddItemToArray(hp, cJSON_CreateString(st.hk_plug[k]));
    for (int k = 0; k < PC_NKEYS; k++) cJSON_AddItemToArray(hk, cJSON_CreateNumber(st.hk_key[k]));
    cJSON *S_ = e->settings;
    jset(S_, "echo", cJSON_CreateString(st.echo_sel));
    jset(S_, "volumeEchos", ve);
    jset(S_, "volumeLinked", cJSON_CreateBool(st.vol_linked));
    jset(S_, "showNowPlaying", cJSON_CreateBool(st.show_np));
    jset(S_, "hotkeyPlugs", hp);
    jset(S_, "hotkeyKeys", hk);
    jset(S_, "knobEcho", cJSON_CreateString(st.knob_name));
    jset(S_, "knobStep", cJSON_CreateNumber(st.knob_step));
    jset(S_, "autoUpdate", cJSON_CreateBool(st.auto_update));
    jset(S_, "toasts", cJSON_CreateBool(st.toast_on));
    jset(S_, "toastLength", cJSON_CreateNumber(st.toast_len));
    jset(S_, "toastSound", cJSON_CreateBool(st.toast_sound));
    jset(S_, "theme", cJSON_CreateNumber(st.theme));
    jset(S_, "pollSeconds", cJSON_CreateNumber(st.poll_s));
    jset(S_, "commandGapMs", cJSON_CreateNumber(st.gap_ms));
    jset(S_, "debugLog", cJSON_CreateBool(st.debug_log));
    jset(S_, "plugs", plugs);
    jset(S_, "echoLabels", labs);
    save_json(e, "settings.json", S_);
    LOG("NOTE settings saved");
}
static void ensure_keypad_settings(pc_engine *e) {   /* first start with keypad support: write the defaults so they can be edited */
    if (cJSON_GetObjectItemCaseSensitive(e->settings, "hotkeyPlugs")) return;
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return;
    for (int k = 0; k < PC_HOTKEYS; k++) cJSON_AddItemToArray(arr, cJSON_CreateString(HK_PLUG_DEFAULT[k]));
    cJSON_AddItemToObject(e->settings, "hotkeyPlugs", arr);
    cJSON_DeleteItemFromObjectCaseSensitive(e->settings, "knobEcho");
    cJSON_AddStringToObject(e->settings, "knobEcho", PC_DEFAULT_ECHO);
    cJSON_DeleteItemFromObjectCaseSensitive(e->settings, "knobStep");
    cJSON_AddNumberToObject(e->settings, "knobStep", 5);
    save_json(e, "settings.json", e->settings);
}
void pc_set_volume_echos(pc_engine *e, const char *const *serials, int n) {
    L(e);
    e->nvol_sel = 0;
    for (int k = 0; k < n && e->nvol_sel < PC_MAXV; k++)
        if (serials[k] && *serials[k]) xstrlcpy(e->vol_sel[e->nvol_sel++], serials[k], sizeof e->vol_sel[0]);
    rebuild_vols(e);
    e->m.version++;
    U(e);
    notify(e);
    pc_post(e, J_SAVE_VOLSET);
}
static void post_media_locked(pc_engine *e, const char *serial, int cmd, int hot) {   /* lock held */
    int found = 0;
    for (int i = 0; i < e->qn; i++)
        if (e->q[i].type == J_MEDIA && !strcmp(e->q[i].plug_id, serial)) { e->q[i].on = cmd; e->q[i].first_ms = 0; e->q[i].tries = 0; e->q[i].hot = hot; found = 1; }
    if (!found && e->qn < (int)(sizeof e->q / sizeof *e->q)) {
        pc_job *j = &e->q[e->qn++];
        memset(j, 0, sizeof *j);
        j->type = J_MEDIA; j->on = cmd; j->hot = hot;
        xstrlcpy(j->plug_id, serial, sizeof j->plug_id);
    }
    int i = echo_index(&e->m, serial);
    if (i >= 0) { e->m.echos[i].np_sending = 1; e->m.echos[i].vmsg[0] = 0; }
    e->m.version++;
}
void pc_post_media(pc_engine *e, const char *serial, int cmd) {
    if (!serial || !*serial || cmd < PC_PLAY || cmd > PC_PREV) return;
    L(e);
    post_media_locked(e, serial, cmd, 0);
    U(e);
    notify(e);
    if (e->p.wake) e->p.wake(e->p.ctx);
}
void pc_set_volume_linked(pc_engine *e, int on) {
    L(e);
    e->m.vol_linked = on ? 1 : 0;
    e->m.version++;
    U(e);
    notify(e);
    pc_post(e, J_SAVE_VOLSET);
}
void pc_post_login(pc_engine *e, const char *pasted_url) {
    L(e);
    int busy = 0;
    for (int i = 0; i < e->qn; i++) if (e->q[i].type == J_LOGIN) busy = 1;
    if (!busy && e->qn < (int)(sizeof e->q / sizeof *e->q)) {
        pc_job *j = &e->q[e->qn];
        memset(j, 0, sizeof *j);
        j->type = J_LOGIN;
        j->text = xstrdup(pasted_url);
        if (j->text) e->qn++;
    }
    U(e);
    if (e->p.wake) e->p.wake(e->p.ctx);
}
void pc_snapshot(pc_engine *e, pc_model *out) { L(e); *out = e->m; U(e); }
int pc_looks_like_login_url(const char *s) {
    return s && strstr(s, "/ap/maplanding") && strstr(s, "openid.oa2.authorization_code=");
}
/* alexa-cookie2 proxy.js buildInitialUrl() and its device id / PKCE values */
int pc_login_url(pc_engine *e, char *out, size_t outsz) {
    uint8_t rnd[16], ver[32], ser[16], dig[32];
    if (!e->p.random(e->p.ctx, rnd, sizeof rnd) || !e->p.random(e->p.ctx, ver, sizeof ver) || !e->p.random(e->p.ctx, ser, sizeof ser)) return 0;
    char hexup[33], dev[200], verifier[64], challenge[64], serial[40];
    hex_encode(rnd, 16, hexup, 1);
    hex_encode((const uint8_t *)hexup, 32, dev, 0);
    strcat(dev, "23413249564c5635564d32573831");
    base64url(ver, 32, verifier);
    sha256((const uint8_t *)verifier, strlen(verifier), dig);
    base64url(dig, 32, challenge);
    hex_encode(ser, 16, serial, 0);
    char lang[24];
    L(e);
    xstrlcpy(lang, e->lang, sizeof lang);
    U(e);
    for (char *c = lang; *c; c++) if (*c == '-') *c = '_';
    int n = snprintf(out, outsz,
        "https://www." BASE_PAGE "/ap/signin?openid.return_to=https%%3A%%2F%%2Fwww." BASE_PAGE "%%2Fap%%2Fmaplanding"
        "&openid.assoc_handle=amzn_dp_project_dee_ios&openid.identity=http%%3A%%2F%%2Fspecs.openid.net%%2Fauth%%2F2.0%%2Fidentifier_select"
        "&pageId=amzn_dp_project_dee_ios&accountStatusPolicy=P1&openid.claimed_id=http%%3A%%2F%%2Fspecs.openid.net%%2Fauth%%2F2.0%%2Fidentifier_select"
        "&openid.mode=checkid_setup&openid.ns.oa2=http%%3A%%2F%%2Fwww." BASE_PAGE "%%2Fap%%2Fext%%2Foauth%%2F2"
        "&openid.oa2.client_id=device%%3A%s&openid.ns.pape=http%%3A%%2F%%2Fspecs.openid.net%%2Fextensions%%2Fpape%%2F1.0"
        "&openid.oa2.response_type=code&openid.ns=http%%3A%%2F%%2Fspecs.openid.net%%2Fauth%%2F2.0&openid.pape.max_auth_age=0"
        "&openid.oa2.scope=device_auth_access&openid.oa2.code_challenge_method=S256&openid.oa2.code_challenge=%s&language=%s",
        dev, challenge, lang);
    if (n < 0 || (size_t)n >= outsz) return 0;
    L(e);
    xstrlcpy(e->li_device_id, dev, sizeof e->li_device_id);
    xstrlcpy(e->li_verifier, verifier, sizeof e->li_verifier);
    xstrlcpy(e->li_serial, serial, sizeof e->li_serial);
    e->li_ready = 1;
    e->m.login_error[0] = 0;
    e->m.login_done = 0;
    e->m.version++;
    U(e);
    return 1;
}
void pc_set_echo(pc_engine *e, const char *serial) {
    L(e);
    xstrlcpy(e->m.echo_sel, serial ? serial : "", sizeof e->m.echo_sel);
    update_echo_used(e);
    e->m.version++;
    int i = e->qn;
    for (int k = 0; k < e->qn; k++) if (e->q[k].type == J_SAVE_ECHO) i = k;   /* replace a queued save */
    if (i < (int)(sizeof e->q / sizeof *e->q)) {
        char *t = xstrdup(serial ? serial : "");
        if (t) {
            if (i < e->qn) free(e->q[i].text); else { memset(&e->q[i], 0, sizeof e->q[i]); e->qn++; }
            e->q[i].type = J_SAVE_ECHO;
            e->q[i].text = t;
        }
    }
    U(e);
    notify(e);
    if (e->p.wake) e->p.wake(e->p.ctx);
}
void pc_set_order(pc_engine *e, const char *const *ids, int n) {
    sbuf joined; sb_init(&joined); sb_add(&joined, "", 0);
    L(e);
    static pc_plug out[PC_MAXP];
    int used[PC_MAXP] = {0}, k = 0;
    for (int j = 0; j < n; j++)
        for (int i = 0; i < e->m.nplugs; i++)
            if (!used[i] && !strcmp(e->m.plugs[i].id, ids[j])) { out[k++] = e->m.plugs[i]; used[i] = 1; break; }
    for (int i = 0; i < e->m.nplugs; i++) if (!used[i]) out[k++] = e->m.plugs[i];
    memcpy(e->m.plugs, out, sizeof(pc_plug) * (size_t)k);
    for (int i = 0; i < k; i++) { if (i) sb_adds(&joined, "\n"); sb_adds(&joined, e->m.plugs[i].id); }
    e->m.version++;
    int i = e->qn;
    for (int q = 0; q < e->qn; q++) if (e->q[q].type == J_SAVE_ORDER) i = q;   /* replace a queued save */
    if (i < (int)(sizeof e->q / sizeof *e->q) && !joined.oom) {
        char *t = xstrdup(sb_str(&joined));
        if (t) {
            if (i < e->qn) free(e->q[i].text); else { memset(&e->q[i], 0, sizeof e->q[i]); e->qn++; }
            e->q[i].type = J_SAVE_ORDER;
            e->q[i].text = t;
        }
    }
    U(e);
    sb_free(&joined);
    notify(e);
    if (e->p.wake) e->p.wake(e->p.ctx);
}
static void run_save_order(pc_engine *e, const char *joined) {
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return;
    const char *p = joined;
    while (*p) {
        size_t l = strcspn(p, "\n");
        char id[96];
        if (l < sizeof id) { memcpy(id, p, l); id[l] = 0; cJSON_AddItemToArray(arr, cJSON_CreateString(id)); }
        p += l;
        if (*p) p++;
    }
    cJSON_DeleteItemFromObjectCaseSensitive(e->settings, "order");
    cJSON_AddItemToObject(e->settings, "order", arr);
    save_json(e, "settings.json", e->settings);
    LOG("NOTE plug order saved");
}
static void run_save_volset(pc_engine *e) {
    cJSON *arr = cJSON_CreateArray();
    if (!arr) return;
    L(e);
    for (int k = 0; k < e->nvol_sel; k++) cJSON_AddItemToArray(arr, cJSON_CreateString(e->vol_sel[k]));
    int linked = e->m.vol_linked, n = e->nvol_sel;
    U(e);
    cJSON_DeleteItemFromObjectCaseSensitive(e->settings, "volumeEchos");
    cJSON_AddItemToObject(e->settings, "volumeEchos", arr);
    cJSON_DeleteItemFromObjectCaseSensitive(e->settings, "volumeLinked");
    cJSON_AddBoolToObject(e->settings, "volumeLinked", linked);
    save_json(e, "settings.json", e->settings);
    LOG("NOTE volume sliders saved: %d chosen, %s", n, linked ? "linked" : "separate");
}
static void run_save_echo(pc_engine *e, const char *serial) {
    cJSON_DeleteItemFromObjectCaseSensitive(e->settings, "echo");
    cJSON_AddStringToObject(e->settings, "echo", serial);
    save_json(e, "settings.json", e->settings);
    char used[128];
    L(e); xstrlcpy(used, e->m.echo_used, sizeof used); U(e);
    LOG("NOTE echo chosen: %s", used[0] ? used : "(none online)");
}
int pc_next_job(pc_engine *e, pc_job *job, uint64_t *wait_ms) {
    /* Other jobs run in order. Commands wait for the short gap and for their retry time;
       a plug command goes before a volume change, and a command waiting to retry does not hold up the rest. */
    int r = 0, pick = -1;
    uint64_t wait = 0;
    *wait_ms = 0;
    L(e);
    uint64_t t = now(e);
    int kchg = 0;
    uint64_t kwait = knob_service(e, t, &kchg);        /* the keypad knob: read the volume, then send once turning pauses */
    char kl[160];
    xstrlcpy(kl, e->klog, sizeof kl);
    e->klog[0] = 0;
    for (int pass = 0; pass < 3 && pick < 0; pass++) {
        for (int i = 0; i < e->qn && pick < 0; i++) {
            int ty = e->q[i].type, cmd = ty == J_SEND || ty == J_VOLUME || ty == J_MEDIA;
            if (pass == 0 && !cmd) pick = i;
            if (pass == 1 && ty == J_SEND) {
                uint64_t ready = e->q[i].not_before > e->next_send_ok ? e->q[i].not_before : e->next_send_ok;
                if (t >= ready) pick = i; else if (!wait || ready - t < wait) wait = ready - t;
            }
            if (pass == 2 && (ty == J_VOLUME || ty == J_MEDIA)) {
                uint64_t ready = e->q[i].not_before > e->next_send_ok ? e->q[i].not_before : e->next_send_ok;
                if (t >= ready) pick = i; else if (!wait || ready - t < wait) wait = ready - t;
            }
        }
    }
    if (pick >= 0) {
        *job = e->q[pick];
        memmove(&e->q[pick], &e->q[pick + 1], sizeof(pc_job) * (size_t)(e->qn - pick - 1));
        e->qn--;
        r = 1;
    } else {
        if (kwait && (!wait || kwait < wait)) wait = kwait;
        *wait_ms = wait ? wait : (e->qn ? 1 : 0);
    }
    U(e);
    if (kl[0]) LOG("%s", kl);
    if (kchg) notify(e);
    return r;
}
int pc_busy(pc_engine *e) {
    L(e);
    int b = e->knob_active || e->kpp_n > 0;
    int ty = e->running;
    if (ty == J_SEND || ty == J_VOLUME || ty == J_MEDIA || ty == J_TOGGLE || ty == J_KNOB_PP || ty == J_LOGIN) b = 1;
    for (int i = 0; i < e->qn; i++) {
        ty = e->q[i].type;
        if (ty == J_SEND || ty == J_VOLUME || ty == J_MEDIA || ty == J_TOGGLE || ty == J_KNOB_PP || ty == J_LOGIN) b = 1;
    }
    U(e);
    return b;
}
void pc_run_job(pc_engine *e, pc_job *job) {
    L(e); e->running = job->type; U(e);
    switch (job->type) {
    case J_STARTUP: run_startup(e); break;
    case J_STATES: run_states(e); break;
    case J_SEND: run_send(e, job); break;
    case J_RELOAD: run_reload(e); break;
    case J_LOGIN: run_login(e, job->text ? job->text : ""); break;
    case J_SIGNOUT: run_signout(e); break;
    case J_REFRESH_IF_OLD: run_refresh_if_old(e); break;
    case J_SAVE_ECHO: run_save_echo(e, job->text ? job->text : ""); break;
    case J_SAVE_ORDER: run_save_order(e, job->text ? job->text : ""); break;
    case J_VOLUME: run_volume(e, job); break;
    case J_READ_VOLUME: run_read_volume(e); break;
    case J_SAVE_VOLSET: run_save_volset(e); break;
    case J_NOWPLAYING: np_fetch(e, NULL); break;
    case J_MEDIA: run_media(e, job); break;
    case J_TOGGLE: run_toggle(e, job); break;
    case J_KNOB_PP: run_knob_pp(e); break;
    case J_SAVE_SETTINGS: run_save_settings(e); break;
    default: break;
    }
    free(job->text);
    job->text = NULL;
    L(e); e->running = 0; U(e);
}

/* ---------- rate test ---------- */
int pc_probe_states(pc_engine *e, pc_probe *out) {
    memset(out, 0, sizeof *out);
    pc_plug list[PC_MAXP];
    int n;
    L(e);
    n = e->m.nplugs;
    memcpy(list, e->m.plugs, sizeof(pc_plug) * (size_t)n);
    U(e);
    if (!n) { out->result = PROBE_BAD; xstrlcpy(out->detail, "no plugs loaded", sizeof out->detail); return out->result; }
    char *body = state_body(list, n);
    if (!body) { out->result = PROBE_BAD; return out->result; }
    e->no_retry = 1;
    cJSON *res = NULL;
    int st = 0;
    int r = api_call(e, NULL, "POST", "/nexus/v1/graphql", body, 20000, &res, &st);
    if (r == R_AUTH) {                                 /* sign-in expired: renew once, then ask again */
        out->renewed = 1;
        if (refresh_cookies(e) == R_OK) r = api_call(e, NULL, "POST", "/nexus/v1/graphql", body, 20000, &res, &st);
    }
    e->no_retry = 0;
    cJSON_free(body);
    out->http = st;
    if (r == R_RATE) out->result = PROBE_THROTTLED;
    else if (r == R_NET) out->result = PROBE_NET;
    else if (r == R_AUTH) out->result = PROBE_AUTH;
    else if (r != R_OK) out->result = PROBE_BAD;
    else {
        const cJSON *data = cJSON_GetObjectItemCaseSensitive(res, "data"), *f, *pr;
        for (int k = 0; k < n; k++) {
            char key[16]; snprintf(key, sizeof key, "e%d", k);
            cJSON_ArrayForEach(f, cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(data, key), "features"))
                cJSON_ArrayForEach(pr, cJSON_GetObjectItemCaseSensitive(f, "properties"))
                    if (jstr(pr, "powerStateValue")) out->powered++;
        }
        const cJSON *errs = cJSON_GetObjectItemCaseSensitive(res, "errors"), *er;
        out->nerr = cJSON_GetArraySize(errs);
        cJSON_ArrayForEach(er, errs) {
            const char *m = jstr(er, "message");
            if (m && !out->detail[0]) {
                char tmp[160]; xstrlcpy(tmp, m, sizeof tmp);
                char *a = strstr(tmp, "amzn1.");
                if (a) *a = 0;                         /* keep device ids out of the report */
                xstrlcpy(out->detail, tmp, sizeof out->detail);
            }
            if (m && (ci_contains(m, "throttl") || ci_contains(m, "rate") || ci_contains(m, "too many") || ci_contains(m, "limit"))) out->result = PROBE_THROTTLED;
        }
        if (!out->result) out->result = out->powered ? PROBE_OK : PROBE_EMPTY;
    }
    cJSON_Delete(res);
    return out->result;
}

/* rate test: one on/off voice command for a plug (looked up by name), with no automatic retry */
int pc_probe_command(pc_engine *e, const char *plug_name, int on, pc_probe *out) {
    return pc_probe_command_via(e, plug_name, on, NULL, out);
}
int pc_probe_command_via(pc_engine *e, const char *plug_name, int on, const char *echo_name, pc_probe *out) {
    memset(out, 0, sizeof *out);
    pc_echo ec; pc_plug pl;
    int have_echo = 0, have_plug = 0;
    memset(&ec, 0, sizeof ec); memset(&pl, 0, sizeof pl);
    L(e);
    const pc_echo *pe = pick_echo(&e->m);
    if (echo_name) {                                   /* a specific Echo, if it is online */
        pe = NULL;
        for (int i = 0; i < e->m.nechos; i++) if (e->m.echos[i].online && !ci_cmp(e->m.echos[i].name, echo_name)) pe = &e->m.echos[i];
    }
    if (pe) { ec = *pe; have_echo = 1; }
    for (int i = 0; i < e->m.nplugs; i++) if (!ci_cmp(e->m.plugs[i].name, plug_name)) { pl = e->m.plugs[i]; have_plug = 1; }
    U(e);
    if (!have_echo || !have_plug) { out->result = PROBE_BAD; xstrlcpy(out->detail, have_plug ? "Echo not online" : "plug not found", sizeof out->detail); return out->result; }
    char text[200];
    snprintf(text, sizeof text, "turn %s %s", on ? "on" : "off", pl.name);
    char *body = voice_body(&ec, text);
    if (!body) { out->result = PROBE_BAD; return out->result; }
    e->no_retry = 1;
    int st = 0;
    int r = api_call(e, NULL, "POST", "/api/behaviors/preview", body, 10000, NULL, &st);
    if (r == R_AUTH) {
        out->renewed = 1;
        if (refresh_cookies(e) == R_OK) r = api_call(e, NULL, "POST", "/api/behaviors/preview", body, 10000, NULL, &st);
    }
    e->no_retry = 0;
    cJSON_free(body);
    out->http = st;
    out->result = r == R_OK ? PROBE_OK : r == R_RATE ? PROBE_THROTTLED : r == R_NET ? PROBE_NET : r == R_AUTH ? PROBE_AUTH : PROBE_BAD;
    return out->result;
}

/* rate test: read the plugs' status now (status reads have no limit we could find) and report one plug */
int pc_read_plug(pc_engine *e, const char *plug_name) {   /* 1 on, 0 off, -1 unknown, -2 not responding */
    int r = query_states(e);
    if (r != R_OK) return -1;
    int v = -1;
    L(e);
    for (int i = 0; i < e->m.nplugs; i++)
        if (!ci_cmp(e->m.plugs[i].name, plug_name)) v = !e->m.plugs[i].reachable ? -2 : e->m.plugs[i].on;
    U(e);
    return v;
}

/* ---------- updates ---------- */
static int ver_parts(const char *v, long out[3]) {   /* "1.9.0" -> 1 9 0; 0 = not a version */
    out[0] = out[1] = out[2] = 0;
    if (!v || !*v) return 0;
    for (int k = 0; k < 3; k++) {
        if (*v < '0' || *v > '9') return 0;
        long n = 0;
        while (*v >= '0' && *v <= '9') { n = n * 10 + (*v - '0'); if (n > 99999) return 0; v++; }
        out[k] = n;
        if (!*v) return 1;
        if (*v != '.' || k == 2) return 0;
        v++;
    }
    return 0;
}
int pc_ver_cmp(const char *a, const char *b) {
    long x[3], y[3];
    ver_parts(a, x); ver_parts(b, y);
    for (int k = 0; k < 3; k++) if (x[k] != y[k]) return x[k] < y[k] ? -1 : 1;
    return 0;
}
int pc_parse_update(const char *json, char *ver, size_t vsz, char *file, size_t fsz, char *sha, size_t ssz, long *size) {
    long parts[3];
    int ok = 0;
    cJSON *j = json ? cJSON_Parse(json) : NULL;
    const char *v = jstr(j, "version"), *f = jstr(j, "file"), *h = jstr(j, "sha256");
    const cJSON *sz = cJSON_GetObjectItemCaseSensitive(j, "size");
    if (v && f && h && cJSON_IsNumber(sz) && ver_parts(v, parts) && strlen(v) < vsz && strlen(f) < fsz && strlen(h) == 64 && ssz > 64
        && sz->valuedouble >= 1024 && sz->valuedouble <= 16.0 * 1024 * 1024) {
        ok = 1;
        for (const char *p = h; *p; p++) if (!((*p >= '0' && *p <= '9') || (*p >= 'a' && *p <= 'f'))) ok = 0;
        if (!*f || *f == '/' || strstr(f, "..") || strlen(f) > 200) ok = 0;   /* a file inside the repository */
        for (const char *p = f; *p; p++)
            if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '.' || *p == '-' || *p == '_' || *p == '/')) ok = 0;
        if (ok) { xstrlcpy(ver, v, vsz); xstrlcpy(file, f, fsz); xstrlcpy(sha, h, ssz); *size = (long)sz->valuedouble; }
    }
    cJSON_Delete(j);
    return ok;
}
