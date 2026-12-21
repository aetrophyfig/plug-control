/* Plug Control - Windows tray app: tray icon, Wi-Fi-style pop-up, sign-in window, WinHTTP.
   All Amazon logic lives in pc_engine.c and runs on one worker thread. */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <commctrl.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <objbase.h>
#include <wincrypt.h>
#include <wtsapi32.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pc_engine.h"
#include "pc_install.h"
#include "pc_version.h"

#ifndef WINHTTP_OPTION_DECOMPRESSION
#define WINHTTP_OPTION_DECOMPRESSION 118
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_ALL
#define WINHTTP_DECOMPRESSION_FLAG_ALL 3
#endif
#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif
#ifndef NIN_SELECT
#define NIN_SELECT (WM_USER + 0)
#endif
#ifndef NIN_KEYSELECT
#define NIN_KEYSELECT (WM_USER + 1)
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

#define APP_NAME      L"Plug Control"
#define POPUP_CLASS   L"PlugControlPopup"
#define LOGIN_CLASS   L"PlugControlSignIn"
#define RUN_KEY       L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define RUN_VALUE     L"PlugControl"
#define WM_APP_TRAY   (WM_APP + 1)
#define WM_APP_MODEL  (WM_APP + 2)
#define WM_APP_SHOW   (WM_APP + 3)
#define TIMER_TICK    1
#define TIMER_RETRY   2
#define TIMER_HOURLY  3
#define TIMER_AFTERSEND 4
#define TIMER_CLIP    5
#define TIMER_FGWATCH 6
#define TIMER_BG      7
#define TIMER_VOLWHEEL 8
#define TIMER_NPSOON  9
#define BG_CHECK_MS   5000   /* plug status is checked this often, panel open or not */
enum { ID_OPEN = 100, ID_RELOAD, ID_STARTUP, ID_SIGNIN, ID_SIGNOUT, ID_UNINSTALL, ID_QUIT /* 106: setup.exe sends this */, ID_SETTINGS = 110, ID_UPDATE };
enum { IDC_TEXT = 300, IDC_EDIT, IDC_CONTINUE, IDC_REOPEN, IDC_CANCEL, IDC_STATUS };

/* ---------- globals ---------- */
static HINSTANCE g_inst;
static HWND g_hwnd, g_login;
static pc_engine *g_eng;
static CRITICAL_SECTION g_cs, g_logcs;
static HANDLE g_wake, g_thread;
static volatile LONG g_quit, g_model_posted;
static HINTERNET g_session;
static UINT WM_TASKBARCREATED;
static wchar_t g_exe[MAX_PATH * 2], g_dir[MAX_PATH * 2], g_data[MAX_PATH * 2];
static int g_portable;               /* a "data" folder next to the exe: the old portable layout */
static pc_model g_m;                 /* UI thread's copy of the engine's model */
static int g_visible, g_dpi = 96, g_dark = 1, g_hover = -1, g_press = -1;
static ULONGLONG g_last_hide, g_last_poll;
static HWND g_fg_at_show;
static pc_settings g_set;            /* UI thread's copy of the settings */
static unsigned g_set_seen = (unsigned)-1;
static int g_locked;                 /* the PC is locked: background checks slow right down */
static ULONGLONG g_locked_since_check;
static int g_settings_open;          /* Settings window is open: hotkeys are released so they can be recorded */
static HWND g_setwin;
static HFONT g_f_title, g_f_name, g_f_small, g_f_btn, g_login_font;
static int g_font_dpi;
static HICON g_icon;
static char g_last_login_error[256], g_last_clip[64];

typedef struct { RECT r; int kind, plug, on; } button;
enum { B_ON = 1, B_OFF, B_SIGNIN, B_RETRY, B_LINK, B_PREV, B_PP, B_NEXT };
static button g_btn[2 * PC_MAXP + 3 * PC_MAXV + 8];
static int g_nbtn;

/* ---------- text conversion ---------- */
static wchar_t *to_w(const char *s) {
    if (!s) s = "";
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)(n > 0 ? n : 1));
    if (!w) return NULL;
    if (n <= 0 || !MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n)) w[0] = 0;
    return w;
}
static char *to_u8(const wchar_t *w) {
    if (!w) w = L"";
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = (char *)malloc((size_t)(n > 0 ? n : 1));
    if (!s) return NULL;
    if (n <= 0 || !WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL)) s[0] = 0;
    return s;
}
static void path_join(wchar_t *out, size_t cap, const wchar_t *a, const wchar_t *b) {
    _snwprintf(out, cap, L"%ls\\%ls", a, b);
    out[cap - 1] = 0;
}

/* ---------- platform callbacks for the engine ---------- */
static void p_lock(void *c) { (void)c; EnterCriticalSection(&g_cs); }
static void p_unlock(void *c) { (void)c; LeaveCriticalSection(&g_cs); }
static void p_changed(void *c) {
    (void)c;
    if (InterlockedExchange(&g_model_posted, 1) == 0 && g_hwnd) PostMessageW(g_hwnd, WM_APP_MODEL, 0, 0);
}
static void p_wake(void *c) { (void)c; SetEvent(g_wake); }
static uint64_t p_mono(void *c) { (void)c; return GetTickCount64(); }
static double p_wall(void *c) {
    (void)c;
    FILETIME ft; GetSystemTimeAsFileTime(&ft);
    ULONGLONG t = ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (double)((t - 116444736000000000ULL) / 10000ULL);
}
static void p_sleep(void *c, unsigned ms) { (void)c; Sleep(ms); }
static int p_random(void *c, uint8_t *b, size_t n) {
    (void)c;
    return BCRYPT_SUCCESS(BCryptGenRandom(NULL, b, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG));
}
static void data_path(wchar_t *out, size_t cap, const char *name) {
    wchar_t *w = to_w(name);
    path_join(out, cap, g_data, w ? w : L"");
    free(w);
}
/* The Amazon sign-in is kept encrypted with the Windows account (DPAPI): the file is useless on another PC or account. */
static const char DPAPI_MAGIC[8] = { 'P', 'C', 'D', 'P', 'A', 'P', 'I', '1' };
static const wchar_t *DPAPI_TAG = L"Plug Control sign-in";
static int secret_name(const char *name) { return strcmp(name, "login.json") == 0; }
static int p_write(void *c, const char *name, const char *data, size_t n);
static int p_read(void *c, const char *name, sbuf *out) {
    (void)c;
    wchar_t path[MAX_PATH * 3];
    data_path(path, MAX_PATH * 3, name);
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    LARGE_INTEGER sz;
    int ok = 0, needs_lock = 0;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart >= 0 && sz.QuadPart < 8 * 1024 * 1024) {
        char *buf = (char *)malloc((size_t)sz.QuadPart + 1);
        DWORD got = 0;
        if (buf && ReadFile(h, buf, (DWORD)sz.QuadPart, &got, NULL) && got == (DWORD)sz.QuadPart) {
            if (got > sizeof DPAPI_MAGIC && !memcmp(buf, DPAPI_MAGIC, sizeof DPAPI_MAGIC)) {
                DATA_BLOB in, plain;
                in.pbData = (BYTE *)buf + sizeof DPAPI_MAGIC; in.cbData = got - (DWORD)sizeof DPAPI_MAGIC;
                memset(&plain, 0, sizeof plain);
                if (CryptUnprotectData(&in, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &plain)) {
                    sb_add(out, (const char *)plain.pbData, plain.cbData);
                    SecureZeroMemory(plain.pbData, plain.cbData);
                    LocalFree(plain.pbData);
                    ok = !out->oom;
                }
            } else {
                size_t skip = (got >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF) ? 3 : 0;
                sb_add(out, buf + skip, got - skip);
                ok = !out->oom;
                if (ok && secret_name(name)) needs_lock = 1;     /* saved before encryption existed: encrypt it now */
            }
            SecureZeroMemory(buf, got);
        }
        free(buf);
    }
    CloseHandle(h);
    if (needs_lock) p_write(c, name, sb_str(out), out->len);
    return ok;
}
static int p_write(void *c, const char *name, const char *data, size_t n) {
    (void)c;
    wchar_t path[MAX_PATH * 3], tmp[MAX_PATH * 3];
    CreateDirectoryW(g_data, NULL);
    data_path(path, MAX_PATH * 3, name);
    _snwprintf(tmp, MAX_PATH * 3, L"%ls.tmp", path);
    tmp[MAX_PATH * 3 - 1] = 0;
    DATA_BLOB enc; memset(&enc, 0, sizeof enc);
    if (secret_name(name)) {
        DATA_BLOB plain;
        plain.pbData = (BYTE *)data; plain.cbData = (DWORD)n;
        if (!CryptProtectData(&plain, DPAPI_TAG, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &enc)) return 0;   /* never written unencrypted */
    }
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) { if (enc.pbData) LocalFree(enc.pbData); return 0; }
    DWORD put = 0;
    BOOL ok;
    if (enc.pbData) {
        DWORD put2 = 0;
        ok = WriteFile(h, DPAPI_MAGIC, sizeof DPAPI_MAGIC, &put, NULL) && put == sizeof DPAPI_MAGIC &&
             WriteFile(h, enc.pbData, enc.cbData, &put2, NULL) && put2 == enc.cbData;
        LocalFree(enc.pbData);
    } else ok = WriteFile(h, data, (DWORD)n, &put, NULL) && put == (DWORD)n;
    ok = FlushFileBuffers(h) && ok;
    CloseHandle(h);
    if (!ok || !MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) { DeleteFileW(tmp); return 0; }
    return 1;
}
static int p_delete(void *c, const char *name) {
    (void)c;
    wchar_t path[MAX_PATH * 3];
    data_path(path, MAX_PATH * 3, name);
    return DeleteFileW(path) || GetLastError() == ERROR_FILE_NOT_FOUND;
}
static volatile LONG g_log_on;   /* Settings > Advanced > keep a log */
static void p_log(void *c, const char *line) {
    (void)c;
    if (!g_log_on) return;
    wchar_t path[MAX_PATH * 3];
    path_join(path, MAX_PATH * 3, g_data, L"debug.log");
    SYSTEMTIME st; GetSystemTime(&st);
    char head[64];
    int hn = snprintf(head, sizeof head, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ ", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    EnterCriticalSection(&g_logcs);
    CreateDirectoryW(g_data, NULL);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fa) && (fa.nFileSizeHigh || fa.nFileSizeLow > 512 * 1024)) DeleteFileW(path);
    HANDLE h = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w;
        WriteFile(h, head, (DWORD)(hn > 0 ? hn : 0), &w, NULL);
        WriteFile(h, line, (DWORD)strlen(line), &w, NULL);
        WriteFile(h, "\r\n", 2, &w, NULL);
        CloseHandle(h);
    }
    LeaveCriticalSection(&g_logcs);
}

/* WinHTTP: one request, no automatic redirects, no automatic cookies (the engine handles both) */
static int p_http(void *c, const pc_http_req *rq, pc_http_resp *rs) {
    (void)c;
    int result = 0;
    wchar_t *host = to_w(rq->host), *path = to_w(rq->path), *method = to_w(rq->method);
    HINTERNET con = NULL, req = NULL;
    sbuf hb; sb_init(&hb);
    wchar_t *headers = NULL, *buf = NULL;
    if (!host || !path || !method || !g_session) goto done;
    con = WinHttpConnect(g_session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (!con) goto done;
    req = WinHttpOpenRequest(con, method, path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!req) goto done;
    DWORD v = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(req, WINHTTP_OPTION_REDIRECT_POLICY, &v, sizeof v);
    v = WINHTTP_DISABLE_COOKIES;
    WinHttpSetOption(req, WINHTTP_OPTION_DISABLE_FEATURE, &v, sizeof v);
    v = WINHTTP_DECOMPRESSION_FLAG_ALL;
    WinHttpSetOption(req, WINHTTP_OPTION_DECOMPRESSION, &v, sizeof v);   /* Windows 8.1+; older ones just get plain answers */
    int to = rq->timeout_ms > 0 ? rq->timeout_ms : 15000;
    WinHttpSetTimeouts(req, to, to, to, to);
    for (int i = 0; i < rq->nh; i++) { sb_adds(&hb, rq->hn[i]); sb_adds(&hb, ": "); sb_adds(&hb, rq->hv[i]); sb_adds(&hb, "\r\n"); }
    headers = to_w(sb_str(&hb));
    if (!headers) goto done;
    if (!WinHttpSendRequest(req, headers, (DWORD)-1L, rq->body_len ? (LPVOID)rq->body : WINHTTP_NO_REQUEST_DATA,
                            (DWORD)rq->body_len, (DWORD)rq->body_len, 0)) goto done;
    if (!WinHttpReceiveResponse(req, NULL)) goto done;
    DWORD status = 0, sz = sizeof status;
    if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX)) goto done;
    rs->status = (int)status;
    for (DWORD idx = 0; idx < 100;) {                  /* every Set-Cookie header */
        DWORD before = idx, need = 0;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX, NULL, &need, &idx);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || !need) break;
        buf = (wchar_t *)malloc(need + sizeof(wchar_t));
        if (!buf) break;
        idx = before;
        if (!WinHttpQueryHeaders(req, WINHTTP_QUERY_SET_COOKIE, WINHTTP_HEADER_NAME_BY_INDEX, buf, &need, &idx)) { free(buf); buf = NULL; break; }
        buf[need / sizeof(wchar_t)] = 0;
        char *u = to_u8(buf);
        if (u) { pc_resp_add_setcookie(rs, u); free(u); }
        free(buf); buf = NULL;
        if (idx == before) break;
    }
    {
        DWORD need = 0;
        WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, NULL, &need, WINHTTP_NO_HEADER_INDEX);
        if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && need) {
            buf = (wchar_t *)malloc(need + sizeof(wchar_t));
            if (buf && WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, buf, &need, WINHTTP_NO_HEADER_INDEX)) {
                buf[need / sizeof(wchar_t)] = 0;
                rs->location = to_u8(buf);
            }
            free(buf); buf = NULL;
        }
    }
    sb_add(&rs->body, "", 0);
    for (;;) {
        DWORD avail = 0, got = 0;
        if (!WinHttpQueryDataAvailable(req, &avail)) goto done;
        if (!avail) break;
        if (rs->body.len + avail > 16u * 1024 * 1024) goto done;
        char *chunk = (char *)malloc(avail);
        if (!chunk) goto done;
        if (!WinHttpReadData(req, chunk, avail, &got)) { free(chunk); goto done; }
        sb_add(&rs->body, chunk, got);
        free(chunk);
        if (!got) break;
    }
    result = !rs->body.oom;
done:
    if (req) WinHttpCloseHandle(req);
    if (con) WinHttpCloseHandle(con);
    free(host); free(path); free(method); free(headers); free(buf);
    sb_free(&hb);
    if (!result) rs->status = 0;
    return result;
}

static DWORD WINAPI worker(LPVOID arg) {
    (void)arg;
    while (!g_quit) {
        pc_job j; uint64_t w;
        if (pc_next_job(g_eng, &j, &w)) { pc_run_job(g_eng, &j); continue; }
        WaitForSingleObject(g_wake, w ? (DWORD)(w > 60000 ? 60000 : w) : INFINITE);
    }
    return 0;
}

/* ---------- settings in the registry: start with Windows ---------- */
static void run_command(wchar_t *out, size_t cap) { _snwprintf(out, cap, L"\"%ls\" --startup", g_exe); out[cap - 1] = 0; }
static int startup_enabled(void) {
    wchar_t want[MAX_PATH * 3], have[MAX_PATH * 3];
    DWORD sz = sizeof have;
    run_command(want, MAX_PATH * 3);
    if (RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_VALUE, RRF_RT_REG_SZ, NULL, have, &sz) != ERROR_SUCCESS) return 0;
    return _wcsicmp(want, have) == 0;
}
static void startup_set(int on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t cmd[MAX_PATH * 3];
        run_command(cmd, MAX_PATH * 3);
        RegSetValueExW(k, RUN_VALUE, 0, REG_SZ, (const BYTE *)cmd, (DWORD)((wcslen(cmd) + 1) * sizeof(wchar_t)));
    } else RegDeleteValueW(k, RUN_VALUE);
    RegCloseKey(k);
}

/* ---------- drawing ---------- */
static int S(int v) { return MulDiv(v, g_dpi, 96); }
typedef struct { COLORREF bg, border, text, sub, sep, btn, btnhov, btnborder, on, off, warn, accent, accenttext; } theme;
static theme T(void) {
    theme t;
    if (g_dark) {
        t.bg = RGB(32, 32, 32); t.border = RGB(64, 64, 64); t.text = RGB(255, 255, 255); t.sub = RGB(170, 170, 170);
        t.sep = RGB(48, 48, 48); t.btn = RGB(45, 45, 45); t.btnhov = RGB(58, 58, 58); t.btnborder = RGB(75, 75, 75);
        t.on = RGB(46, 125, 50); t.off = RGB(179, 38, 30); t.warn = RGB(255, 196, 100); t.accent = RGB(76, 194, 255); t.accenttext = RGB(0, 0, 0);
    } else {
        t.bg = RGB(249, 249, 249); t.border = RGB(200, 200, 200); t.text = RGB(26, 26, 26); t.sub = RGB(96, 96, 96);
        t.sep = RGB(229, 229, 229); t.btn = RGB(255, 255, 255); t.btnhov = RGB(240, 240, 240); t.btnborder = RGB(209, 209, 209);
        t.on = RGB(46, 125, 50); t.off = RGB(179, 38, 30); t.warn = RGB(157, 93, 0); t.accent = RGB(0, 103, 192); t.accenttext = RGB(255, 255, 255);
    }
    return t;
}
static void read_theme(void) {
    DWORD v = 0, sz = sizeof v;
    g_dark = 1;   /* Windows' own default for the taskbar and its pop-ups */
    if (g_set.theme == 1) { g_dark = 0; return; }
    if (g_set.theme == 2) return;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                     L"SystemUsesLightTheme", RRF_RT_REG_DWORD, NULL, &v, &sz) == ERROR_SUCCESS) g_dark = v == 0;
}
static HFONT mkfont(int px, int weight) {
    return CreateFontW(-S(px), 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}
static void ensure_fonts(void) {
    if (g_font_dpi == g_dpi && g_f_title) return;
    if (g_f_title) { DeleteObject(g_f_title); DeleteObject(g_f_name); DeleteObject(g_f_small); DeleteObject(g_f_btn); }
    g_f_title = mkfont(16, FW_SEMIBOLD);
    g_f_name = mkfont(14, FW_SEMIBOLD);
    g_f_small = mkfont(12, FW_NORMAL);
    g_f_btn = mkfont(13, FW_NORMAL);
    g_font_dpi = g_dpi;
}
#define POPUP_W 320
#define PAD 16

/* measure (hdc != NULL && draw == 0) or draw wrapped text; returns height used */
static int text_block(HDC dc, HFONT f, const char *u8, int x, int y, int w, COLORREF col, int draw) {
    wchar_t *t = to_w(u8);
    if (!t) return 0;
    HFONT old = (HFONT)SelectObject(dc, f);
    RECT r = { x, y, x + w, y };
    DrawTextW(dc, t, -1, &r, DT_WORDBREAK | DT_NOPREFIX | DT_CALCRECT);
    int h = r.bottom - r.top;
    if (draw) {
        r.right = x + w;
        SetTextColor(dc, col);
        DrawTextW(dc, t, -1, &r, DT_WORDBREAK | DT_NOPREFIX);
    }
    SelectObject(dc, old);
    free(t);
    return h;
}
static void text_line(HDC dc, HFONT f, const char *u8, RECT r, COLORREF col, UINT fmt) {
    wchar_t *t = to_w(u8);
    if (!t) return;
    HFONT old = (HFONT)SelectObject(dc, f);
    SetTextColor(dc, col);
    DrawTextW(dc, t, -1, &r, fmt | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(dc, old);
    free(t);
}
static void fill(HDC dc, RECT r, COLORREF c) { HBRUSH b = CreateSolidBrush(c); FillRect(dc, &r, b); DeleteObject(b); }
static void rbutton(HDC dc, RECT r, COLORREF bg, COLORREF border, COLORREF fg, const wchar_t *label) {
    HBRUSH b = CreateSolidBrush(bg);
    HPEN p = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(dc, b), op = SelectObject(dc, p);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, S(8), S(8));
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(b); DeleteObject(p);
    HFONT of = (HFONT)SelectObject(dc, g_f_btn);
    SetTextColor(dc, fg);
    DrawTextW(dc, label, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(dc, of);
}
static void status_text(char *out, size_t n) {
    ULONGLONG now = GetTickCount64();
    switch (g_m.phase) {
    case PH_STARTING: snprintf(out, n, "Connecting to Alexa..."); break;
    case PH_SIGNING_IN: snprintf(out, n, "Signing in..."); break;
    case PH_SIGNED_OUT: snprintf(out, n, "Not signed in"); break;
    case PH_OFFLINE: snprintf(out, n, "Offline"); break;
    default:
        if (!g_m.last_state_ok) snprintf(out, n, "Checking status...");
        else if (g_m.state_pause_until > now + 30000) snprintf(out, n, "Amazon asked to slow down; status checks resume shortly");
        else {                                     /* all fine: say nothing; only a late check is worth a line */
            ULONGLONG s = (now - g_m.last_state_ok) / 1000;
            out[0] = 0;
            if (s >= 20 && s < 120) snprintf(out, n, "Status not updated for %u s", (unsigned)s);
            else if (s >= 120) snprintf(out, n, "Status not updated for %u min", (unsigned)(s / 60));
        }
    }
}
/* ---------- plug rows (also used for the lifted row while dragging) ---------- */
static int g_rowtop[PC_MAXP], g_rowh[PC_MAXP];          /* by plug index, from the last layout */
typedef struct { RECT hit; int left, right; char serial[80]; } volslider;
static volslider g_vs[PC_MAXV];                          /* volume sliders from the last layout */
static int g_nvs;
static int g_vol_drag = -1, g_vol_wheel = -1, g_vol_preview;   /* slider being dragged / scrolled, and its value */
static int g_drag_cand = -1, g_dragging, g_drag_idx = -1, g_drag_target, g_drag_y, g_drag_off, g_press_y;
static int g_drag_list;                                  /* 0 = plug rows, 1 = volume rows */
static int g_vtop[PC_MAXV], g_vh[PC_MAXV];               /* volume rows, by slider index */
static int g_top0[PC_MAXP], g_h0[PC_MAXP];
static char g_drag_id[80];
static int row_height(HDC dc, const pc_plug *p, int cw) {
    int h = S(56);
    if (p->msg[0]) h += text_block(dc, g_f_small, p->msg, 0, 0, cw, 0, 0) - S(6) + S(4) + S(6);
    return h;
}
static void draw_row(HDC dc, const pc_plug *p, int i, int x, int cw, int top, int draw, int clickable) {
    theme t = T();
    int bw = S(60), bh = S(32), gap = S(6), nx = x + S(16);
    if (draw) {                                            /* grip: 2 x 3 dots */
        HBRUSH gb = CreateSolidBrush(t.sub);
        for (int r = 0; r < 3; r++) for (int c = 0; c < 2; c++) {
            RECT d = { x + S(1) + c * S(5), top + S(20) + r * S(5), x + S(1) + c * S(5) + S(2), top + S(20) + r * S(5) + S(2) };
            FillRect(dc, &d, gb);
        }
        DeleteObject(gb);
    }
    RECT nr = { nx, top + S(9), x + cw - 2 * bw - gap - S(8), top + S(29) };
    RECT sr = { nx, top + S(29), nr.right, top + S(46) };
    const char *st = p->sending ? "Sending..." : !p->reachable ? "Not responding" :
                     p->on == 1 ? "On" : p->on == 0 ? "Off" : "Status unknown";
    if (draw) {
        text_line(dc, g_f_name, p->label[0] ? p->label : p->name, nr, t.text, DT_LEFT | DT_VCENTER);
        text_line(dc, g_f_small, st, sr, t.sub, DT_LEFT | DT_VCENTER);
    }
    RECT off = { x + cw - bw, top + S(12), x + cw, top + S(12) + bh };
    RECT on = { off.left - gap - bw, off.top, off.left - gap, off.bottom };
    int hi = -1;
    if (clickable && g_nbtn + 2 <= (int)(sizeof g_btn / sizeof *g_btn)) {
        hi = g_nbtn;
        g_btn[g_nbtn].r = on;  g_btn[g_nbtn].kind = B_ON;  g_btn[g_nbtn].plug = i; g_btn[g_nbtn].on = 1; g_nbtn++;
        g_btn[g_nbtn].r = off; g_btn[g_nbtn].kind = B_OFF; g_btn[g_nbtn].plug = i; g_btn[g_nbtn].on = 0; g_nbtn++;
    }
    if (draw) {
        int on_act = p->on == 1 && !p->sending, off_act = p->on == 0 && !p->sending;
        rbutton(dc, on, on_act ? t.on : (hi >= 0 && g_hover == hi ? t.btnhov : t.btn), on_act ? t.on : t.btnborder, on_act ? RGB(255, 255, 255) : t.text, L"On");
        rbutton(dc, off, off_act ? t.off : (hi >= 0 && g_hover == hi + 1 ? t.btnhov : t.btn), off_act ? t.off : t.btnborder, off_act ? RGB(255, 255, 255) : t.text, L"Off");
        if (p->msg[0]) text_block(dc, g_f_small, p->msg, x, top + S(50), cw, t.warn, 1);
    }
}
/* ---------- cover pictures (decoded with Windows' own image codecs) ---------- */
#define COBJMACROS
#include <wincodec.h>
static IWICImagingFactory *g_wic;
static struct { char url[400]; int size; HBITMAP bmp; ULONGLONG used; } g_art[6];
static HBITMAP decode_art(const unsigned char *data, size_t n, int size) {
    HBITMAP bmp = NULL;
    if (!g_wic && FAILED(CoCreateInstance(&CLSID_WICImagingFactory, NULL, CLSCTX_INPROC_SERVER, &IID_IWICImagingFactory, (void **)&g_wic))) { g_wic = NULL; return NULL; }
    IWICStream *st = NULL; IWICBitmapDecoder *dec = NULL; IWICBitmapFrameDecode *fr = NULL;
    IWICBitmapClipper *cl = NULL; IWICBitmapScaler *sc = NULL; IWICFormatConverter *cv = NULL;
    UINT w = 0, h = 0;
    if (FAILED(IWICImagingFactory_CreateStream(g_wic, &st))) goto done;
    if (FAILED(IWICStream_InitializeFromMemory(st, (BYTE *)data, (DWORD)n))) goto done;
    if (FAILED(IWICImagingFactory_CreateDecoderFromStream(g_wic, (IStream *)st, NULL, WICDecodeMetadataCacheOnDemand, &dec))) goto done;
    if (FAILED(IWICBitmapDecoder_GetFrame(dec, 0, &fr))) goto done;
    if (FAILED(IWICBitmapFrameDecode_GetSize(fr, &w, &h)) || !w || !h) goto done;
    UINT m = w < h ? w : h;                               /* square middle part, like the Alexa app */
    WICRect rc = { (INT)((w - m) / 2), (INT)((h - m) / 2), (INT)m, (INT)m };
    if (FAILED(IWICImagingFactory_CreateBitmapClipper(g_wic, &cl))) goto done;
    if (FAILED(IWICBitmapClipper_Initialize(cl, (IWICBitmapSource *)fr, &rc))) goto done;
    if (FAILED(IWICImagingFactory_CreateBitmapScaler(g_wic, &sc))) goto done;
    if (FAILED(IWICBitmapScaler_Initialize(sc, (IWICBitmapSource *)cl, (UINT)size, (UINT)size, WICBitmapInterpolationModeFant))) goto done;
    if (FAILED(IWICImagingFactory_CreateFormatConverter(g_wic, &cv))) goto done;
    if (FAILED(IWICFormatConverter_Initialize(cv, (IWICBitmapSource *)sc, &GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, NULL, 0, WICBitmapPaletteTypeCustom))) goto done;
    BITMAPINFO bi; memset(&bi, 0, sizeof bi);
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = size; bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    bmp = CreateDIBSection(NULL, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (bmp && FAILED(IWICFormatConverter_CopyPixels(cv, NULL, (UINT)size * 4, (UINT)size * (UINT)size * 4, (BYTE *)bits))) { DeleteObject(bmp); bmp = NULL; }
done:
    if (cv) IWICFormatConverter_Release(cv);
    if (sc) IWICBitmapScaler_Release(sc);
    if (cl) IWICBitmapClipper_Release(cl);
    if (fr) IWICBitmapFrameDecode_Release(fr);
    if (dec) IWICBitmapDecoder_Release(dec);
    if (st) IWICStream_Release(st);
    return bmp;
}
static HBITMAP art_bitmap(const char *url, int size) {   /* NULL until the picture has been downloaded */
    if (!url[0]) return NULL;
    for (int i = 0; i < 6; i++)
        if (g_art[i].bmp && g_art[i].size == size && !strcmp(g_art[i].url, url)) { g_art[i].used = GetTickCount64(); return g_art[i].bmp; }
    unsigned char *d; size_t n;
    if (!pc_get_art(g_eng, url, &d, &n)) return NULL;
    HBITMAP b = decode_art(d, n, size);
    free(d);
    if (!b) return NULL;
    int slot = 0;
    for (int i = 1; i < 6; i++) if (!g_art[i].bmp || (g_art[slot].bmp && g_art[i].used < g_art[slot].used)) slot = i;
    if (g_art[slot].bmp) DeleteObject(g_art[slot].bmp);
    xstrlcpy(g_art[slot].url, url, sizeof g_art[slot].url);
    g_art[slot].size = size; g_art[slot].bmp = b; g_art[slot].used = GetTickCount64();
    return b;
}
static void draw_glyph(HDC dc, RECT r, int kind, COLORREF c) {   /* player symbols drawn as shapes, so no icon font is needed */
    int cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2, u = S(5);
    HBRUSH b = CreateSolidBrush(c);
    HPEN pn = CreatePen(PS_SOLID, 1, c);
    HGDIOBJ o1 = SelectObject(dc, b), o2 = SelectObject(dc, pn);
    if (kind == 1) {                                       /* play */
        POINT pt[3] = { { cx - u * 3 / 4, cy - u }, { cx - u * 3 / 4, cy + u }, { cx + u, cy } };
        Polygon(dc, pt, 3);
    } else if (kind == 2) {                                /* pause */
        RECT a = { cx - S(4), cy - u, cx - S(1), cy + u + 1 }, bb = { cx + S(1), cy - u, cx + S(4), cy + u + 1 };
        FillRect(dc, &a, b); FillRect(dc, &bb, b);
    } else if (kind == 3) {                                /* next */
        POINT pt[3] = { { cx - u, cy - u }, { cx - u, cy + u }, { cx + u * 2 / 3, cy } };
        Polygon(dc, pt, 3);
        RECT a = { cx + u * 2 / 3, cy - u, cx + u * 2 / 3 + S(2), cy + u + 1 };
        FillRect(dc, &a, b);
    } else {                                               /* previous */
        POINT pt[3] = { { cx + u, cy - u }, { cx + u, cy + u }, { cx - u * 2 / 3, cy } };
        Polygon(dc, pt, 3);
        RECT a = { cx - u * 2 / 3 - S(2), cy - u, cx - u * 2 / 3, cy + u + 1 };
        FillRect(dc, &a, b);
    }
    SelectObject(dc, o1); SelectObject(dc, o2); DeleteObject(b); DeleteObject(pn);
}
#define NP_H 46
/* 1 when the Echo of slider k plays exactly what an Echo higher up shows (Echos grouped to play together):
   the song is then shown only once, with the first of them */
static int np_shown(int k) {
    const pc_echo *ec = &g_m.echos[g_m.vol_echo[k]];
    if (!ec->np_state || !g_set.show_np) return 0;
    for (int j = 0; j < k; j++) {
        const pc_echo *o = &g_m.echos[g_m.vol_echo[j]];
        if (o->np_state == ec->np_state && !strcmp(o->np_title, ec->np_title) && !strcmp(o->np_artist, ec->np_artist) &&
            !strcmp(o->np_source, ec->np_source) && !strcmp(o->np_art, ec->np_art)) return 0;
    }
    return 1;
}
static int vol_row_height(HDC dc, int k, int cw) {
    const pc_echo *ec = &g_m.echos[g_m.vol_echo[k]];
    int h = S(16) + S(28) + S(4) + (np_shown(k) ? S(NP_H) : 0), gx = g_m.nvol > 1 ? S(16) : 0;
    if (ec->vmsg[0]) h += text_block(dc, g_f_small, ec->vmsg, 0, 0, cw - gx, 0, 0) + S(4);
    return h;
}
/* one volume row: name, slider, value; k = slider index; reg = register its slider for the mouse */
static void draw_vol_row(HDC dc, int k, int x, int cw, int top, int draw, int reg) {
    theme t = T();
    const pc_echo *ec = &g_m.echos[g_m.vol_echo[k]];
    int grip = g_m.nvol > 1, gx = grip ? S(16) : 0, y = top;
    int active = g_vol_drag >= 0 ? g_vol_drag : g_vol_wheel;
    int moving = active >= 0 && (active == k || g_m.vol_linked);
    int v = moving ? g_vol_preview : ec->volume;
    if (draw && grip) {                                    /* grip: 2 x 3 dots, like the plug rows */
        HBRUSH gb = CreateSolidBrush(t.sub);
        for (int r = 0; r < 3; r++) for (int c = 0; c < 2; c++) {
            RECT d = { x + S(1) + c * S(5), top + S(18) + r * S(5), x + S(1) + c * S(5) + S(2), top + S(18) + r * S(5) + S(2) };
            FillRect(dc, &d, gb);
        }
        DeleteObject(gb);
    }
    char lab[220];
    snprintf(lab, sizeof lab, "%s%s%s", grip ? "" : "Volume: ", ec->label[0] ? ec->label : ec->name,
             !ec->online ? " (offline)" : ec->muted && !moving ? " (muted)" : "");
    if (draw) { RECT r = { x + gx, y, x + cw, y + S(16) }; text_line(dc, g_f_small, lab, r, grip ? t.text : t.sub, DT_LEFT | DT_VCENTER); }
    y += S(16);
    if (np_shown(k)) {                                     /* what's playing, with the player buttons */
        int as = S(36), ay = y + S(5), bs = S(28), bgap = S(3);
        RECT ar = { x + gx, ay, x + gx + as, ay + as };
        RECT bn = { x + cw - bs, ay + (as - bs) / 2, x + cw, ay + (as - bs) / 2 + bs };
        RECT bp = { bn.left - bgap - bs, bn.top, bn.left - bgap, bn.bottom };
        RECT bv = { bp.left - bgap - bs, bn.top, bp.left - bgap, bn.bottom };
        int kinds[3] = { B_PREV, B_PP, B_NEXT }, en[3] = { ec->np_prev, ec->np_pp, ec->np_next };
        RECT rs[3] = { bv, bp, bn };
        int bi[3] = { -1, -1, -1 };
        for (int j = 0; j < 3; j++)
            if (reg && en[j] && g_nbtn < (int)(sizeof g_btn / sizeof *g_btn)) {
                bi[j] = g_nbtn; g_btn[g_nbtn].r = rs[j]; g_btn[g_nbtn].kind = kinds[j]; g_btn[g_nbtn].plug = k; g_btn[g_nbtn].on = 1; g_nbtn++;
            }
        if (draw) {
            HBITMAP ab = art_bitmap(ec->np_art, as);
            if (ab) {
                HDC mdc = CreateCompatibleDC(dc);
                HGDIOBJ ob = SelectObject(mdc, ab);
                BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
                AlphaBlend(dc, ar.left, ar.top, as, as, mdc, 0, 0, as, as, bf);
                SelectObject(mdc, ob); DeleteDC(mdc);
            } else {                                       /* no picture (yet): a plain square with a note */
                rbutton(dc, ar, t.btn, t.btnborder, t.sub, L"\x266A");
            }
            RECT tr1 = { ar.right + S(8), ay, bv.left - S(6), ay + S(19) };
            RECT tr2 = { tr1.left, ay + S(19), tr1.right, ay + as };
            text_line(dc, g_f_name, ec->np_title[0] ? ec->np_title : "Playing", tr1, t.text, DT_LEFT | DT_VCENTER);
            char sub[400];
            snprintf(sub, sizeof sub, "%s%s%s%s%s", ec->np_state == 2 ? "Paused" : "",
                     ec->np_state == 2 && (ec->np_artist[0] || ec->np_source[0]) ? " \xC2\xB7 " : "",
                     ec->np_artist, ec->np_artist[0] && ec->np_source[0] ? " \xC2\xB7 " : "", ec->np_source);
            text_line(dc, g_f_small, sub, tr2, t.sub, DT_LEFT | DT_VCENTER);
            int glyph[3] = { 4, ec->np_state == 1 ? 2 : 1, 3 };
            for (int j = 0; j < 3; j++) {
                COLORREF fg = en[j] && !ec->np_sending ? t.text : t.sub;
                rbutton(dc, rs[j], bi[j] >= 0 && g_hover == bi[j] ? t.btnhov : t.btn, t.btnborder, fg, L"");
                draw_glyph(dc, rs[j], glyph[j], fg);
            }
        }
        y += S(NP_H);
    }
    int cy = y + S(14);
    int left = x + gx + S(8), right = x + cw - S(48);
    if (reg && k < PC_MAXV) {
        volslider *vs = &g_vs[k];
        xstrlcpy(vs->serial, ec->serial, sizeof vs->serial);
        vs->left = left; vs->right = right;
        SetRect(&vs->hit, left - S(8), cy - S(14), right + S(8), cy + S(14));
    }
    if (draw) {
        RECT tr = { left, cy - S(2), right, cy + S(2) };
        fill(dc, tr, t.btnborder);
        for (int d = 0; d <= 10; d++) {                    /* detent marks every 10 */
            int mx = left + (right - left) * d / 10;
            RECT mk = { mx, cy + S(6), mx + (S(1) > 1 ? S(1) : 1), cy + S(d % 5 ? 9 : 11) };
            fill(dc, mk, t.sub);
        }
        if (v >= 0) {
            int tx = left + (right - left) * v / 100;
            RECT fr = { left, cy - S(2), tx, cy + S(2) };
            COLORREF c = ec->online ? t.accent : t.sub;
            fill(dc, fr, c);
            HBRUSH br = CreateSolidBrush(c);
            HPEN pn = CreatePen(PS_SOLID, S(2), t.bg);
            HGDIOBJ o1 = SelectObject(dc, br), o2 = SelectObject(dc, pn);
            Ellipse(dc, tx - S(8), cy - S(8), tx + S(8), cy + S(8));
            SelectObject(dc, o1); SelectObject(dc, o2); DeleteObject(br); DeleteObject(pn);
        }
        char val[16];
        if (v >= 0) snprintf(val, sizeof val, "%d", v); else snprintf(val, sizeof val, "--");
        RECT vr = { x + cw - S(36), cy - S(10), x + cw, cy + S(10) };
        text_line(dc, g_f_name, val, vr, ec->vsending ? t.sub : t.text, DT_RIGHT | DT_VCENTER);
    }
    y += S(28);
    if (ec->vmsg[0]) text_block(dc, g_f_small, ec->vmsg, x + gx, y, cw - gx, t.warn, draw);
}
static void draw_lift(HDC dc, int x, int cw, int top, int h) {   /* the lifted card under a dragged row */
    theme t = T();
    RECT sh = { x - S(6), top + S(4), x + cw + S(10), top + h + S(6) };   /* soft shadow */
    HBRUSH sb = CreateSolidBrush(g_dark ? RGB(10, 10, 10) : RGB(200, 200, 200));
    HPEN np = CreatePen(PS_NULL, 0, 0);
    HGDIOBJ o1 = SelectObject(dc, sb), o2 = SelectObject(dc, np);
    RoundRect(dc, sh.left, sh.top, sh.right, sh.bottom, S(12), S(12));
    SelectObject(dc, o1); SelectObject(dc, o2); DeleteObject(sb); DeleteObject(np);
    HBRUSH cb = CreateSolidBrush(g_dark ? RGB(52, 52, 52) : RGB(255, 255, 255));
    HPEN cp = CreatePen(PS_SOLID, 1, t.accent);
    o1 = SelectObject(dc, cb); o2 = SelectObject(dc, cp);
    RoundRect(dc, x - S(8), top, x + cw + S(8), top + h, S(12), S(12));
    SelectObject(dc, o1); SelectObject(dc, o2); DeleteObject(cb); DeleteObject(cp);
}
static void drop_outline(HDC dc, int x, int cw, int y, int h) {   /* dotted outline where a dragged row will land */
    theme t = T();
    HPEN pen = CreatePen(PS_DOT, 1, t.sub);
    HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, x - S(4), y + S(4), x + cw + S(4), y + h - S(4), S(10), S(10));
    SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(pen);
}
/* lays out (and optionally draws) the whole pop-up; returns its height */
static int layout(HDC dc, int draw) {
    theme t = T();
    int W = S(POPUP_W), x = S(PAD), cw = W - 2 * S(PAD), y = S(14);
    char line[300];
    g_nbtn = 0;
    if (draw) {
        RECT r = { x, y, x + cw, y + S(22) };
        text_line(dc, g_f_title, "Plug Control", r, t.text, DT_LEFT | DT_VCENTER);
    }
    y += S(22);
    status_text(line, sizeof line);
    if (line[0]) {
        if (draw) { RECT r = { x, y, x + cw, y + S(18) }; text_line(dc, g_f_small, line, r, t.sub, DT_LEFT | DT_VCENTER); }
        y += S(18);
    }
    y += S(12);
    g_nvs = 0;
    if (g_m.phase == PH_READY && g_m.nvol > 0) {         /* volume sliders: the chosen Echos, or the one commands go through */
        if (g_m.nvol > 1) {                              /* header with the Link toggle */
            RECT lr = { x + cw - S(76), y - S(2), x + cw, y + S(20) };
            int bi = -1;
            if (g_nbtn < (int)(sizeof g_btn / sizeof *g_btn)) { bi = g_nbtn; g_btn[g_nbtn].r = lr; g_btn[g_nbtn].kind = B_LINK; g_nbtn++; }
            if (draw) {
                RECT r = { x, y, lr.left - S(8), y + S(18) };
                text_line(dc, g_f_small, "Volume", r, t.sub, DT_LEFT | DT_VCENTER);
                int on = g_m.vol_linked;
                rbutton(dc, lr, on ? t.accent : (bi >= 0 && g_hover == bi ? t.btnhov : t.btn), on ? t.accent : t.btnborder,
                        on ? RGB(255, 255, 255) : t.text, on ? L"Linked" : L"Link");
            }
            y += S(24);
        }
        int nv = g_m.nvol < PC_MAXV ? g_m.nvol : PC_MAXV, vorder[PC_MAXV], kk = 0;
        int vdrag = g_dragging && g_drag_list == 1 && g_drag_idx >= 0 && g_drag_idx < nv;
        if (vdrag) {
            for (int i = 0; i < nv; i++) if (i != g_drag_idx) { if (kk == g_drag_target) vorder[kk++] = g_drag_idx; vorder[kk++] = i; }
            if (kk < nv) vorder[kk++] = g_drag_idx;
        } else for (int i = 0; i < nv; i++) vorder[i] = i;
        g_nvs = nv;
        for (int i = 0; i < nv; i++) SetRectEmpty(&g_vs[i].hit);
        for (int q = 0; q < nv; q++) {
            int k = vorder[q];
            int h = vol_row_height(dc, k, cw);
            g_vtop[k] = y; g_vh[k] = h;
            if (vdrag && k == g_drag_idx) { if (draw) drop_outline(dc, x, cw, y, h); }
            else draw_vol_row(dc, k, x, cw, y, draw, !g_dragging);
            y += h;
        }
        y += S(4);
        if (draw) { RECT sr = { x, y, x + cw, y + S(1) }; fill(dc, sr, t.sep); }
        y += S(1) + S(4);
    }
    if (g_m.phase == PH_READY) {
        int nshown = 0;
        for (int i = 0; i < g_m.nplugs; i++) if (!g_m.plugs[i].hidden) nshown++;
        if (!g_m.nplugs) y += text_block(dc, g_f_small, "No smart plugs or switches were found on your Alexa account.", x, y, cw, t.text, draw) + S(12);
        else if (!nshown) y += text_block(dc, g_f_small, "All plugs are hidden. Right-click the tray icon > Settings to show them.", x, y, cw, t.text, draw) + S(12);
        int order[PC_MAXP], n = g_m.nplugs, k2 = 0;
        if (g_dragging && g_drag_list == 0 && g_drag_idx >= 0 && g_drag_idx < n) {   /* the lifted row goes where it would land */
            for (int i = 0; i < n; i++) if (i != g_drag_idx) { if (k2 == g_drag_target) order[k2++] = g_drag_idx; order[k2++] = i; }
            if (k2 < n) order[k2++] = g_drag_idx;
        } else for (int i = 0; i < n; i++) order[i] = i;
        int drawn = 0;
        for (int k = 0; k < n; k++) {
            int i = order[k];
            const pc_plug *p = &g_m.plugs[i];
            if (p->hidden) { g_rowtop[i] = y; g_rowh[i] = 0; continue; }   /* hidden in Settings */
            int h = row_height(dc, p, cw);
            if (drawn++ && draw) { RECT sr = { x, y - S(1), x + cw, y }; fill(dc, sr, t.sep); }
            g_rowtop[i] = y; g_rowh[i] = h;
            if (g_dragging && g_drag_list == 0 && i == g_drag_idx) {
                if (draw) drop_outline(dc, x, cw, y, h);
            } else draw_row(dc, p, i, x, cw, y, draw, !g_dragging);
            y += h;
        }
    } else {
        const char *msg =
            g_m.phase == PH_SIGNED_OUT ? (g_m.status[0] ? g_m.status : "Sign in to Amazon once so Plug Control can see your plugs. Your password goes only to Amazon.") :
            g_m.phase == PH_OFFLINE ? g_m.status :
            g_m.phase == PH_SIGNING_IN ? "Finishing the sign-in with Amazon..." : "Getting your plugs from Amazon...";
        y += text_block(dc, g_f_small, msg, x, y, cw, t.text, draw) + S(12);
        if (g_m.phase == PH_SIGNED_OUT || g_m.phase == PH_OFFLINE) {
            RECT br = { x, y, x + cw, y + S(36) };
            int k = g_nbtn;
            g_btn[g_nbtn].r = br; g_btn[g_nbtn].kind = g_m.phase == PH_SIGNED_OUT ? B_SIGNIN : B_RETRY; g_nbtn++;
            if (draw) rbutton(dc, br, g_hover == k ? (g_dark ? RGB(110, 210, 255) : RGB(0, 90, 170)) : t.accent, t.accent, t.accenttext,
                              g_m.phase == PH_SIGNED_OUT ? L"Sign in with Amazon" : L"Try again");
            y += S(36) + S(12);
        }
    }
    /* footer */
    if (draw) { RECT sr = { 0, y, W, y + S(1) }; fill(dc, sr, t.sep); }
    y += S(1) + S(8);
    if (g_m.phase == PH_READY)
        snprintf(line, sizeof line, g_m.echo_used[0] ? "Commands go through %s. Right-click the tray icon for options." : "%sNo Echo is online to send commands through.", g_m.echo_used);
    else snprintf(line, sizeof line, "Right-click the tray icon for options.");
    y += text_block(dc, g_f_small, line, x, y, cw, t.sub, draw) + S(10);
    if (draw && g_dragging && g_m.phase == PH_READY && g_drag_idx >= 0) {
        int h = 0;
        if (g_drag_list == 0 && g_drag_idx < g_m.nplugs) h = row_height(dc, &g_m.plugs[g_drag_idx], cw);
        if (g_drag_list == 1 && g_drag_idx < g_m.nvol) h = vol_row_height(dc, g_drag_idx, cw) + S(4);
        if (h) {
            int top = g_drag_y - g_drag_off;
            if (top < S(40)) top = S(40);
            if (top > y - h) top = y - h;
            draw_lift(dc, x, cw, top, h);
            if (g_drag_list == 0) draw_row(dc, &g_m.plugs[g_drag_idx], g_drag_idx, x, cw, top, 1, 0);
            else draw_vol_row(dc, g_drag_idx, x, cw, top + S(4), 1, 0);
        }
    }
    return y;
}
static void paint(HWND h) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT cr; GetClientRect(h, &cr);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, cr.right, cr.bottom);
    HGDIOBJ ob = SelectObject(mem, bmp);
    theme t = T();
    fill(mem, cr, t.bg);
    SetBkMode(mem, TRANSPARENT);
    ensure_fonts();
    layout(mem, 1);
    /* thin border (Windows 11 draws its own rounded one around it) */
    HPEN p = CreatePen(PS_SOLID, 1, t.border);
    HGDIOBJ op = SelectObject(mem, p), obr = SelectObject(mem, GetStockObject(NULL_BRUSH));
    Rectangle(mem, 0, 0, cr.right, cr.bottom);
    SelectObject(mem, op); SelectObject(mem, obr); DeleteObject(p);
    BitBlt(dc, 0, 0, cr.right, cr.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, ob);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(h, &ps);
}

/* ---------- placing the pop-up next to the tray icon ---------- */
static int monitor_dpi(HMONITOR mon) {
    typedef HRESULT(WINAPI * GDFM)(HMONITOR, int, UINT *, UINT *);
    static GDFM fn;
    static int tried;
    if (!tried) {
        tried = 1;
        HMODULE m = LoadLibraryW(L"shcore.dll");
        if (m) fn = (GDFM)(void (*)(void))GetProcAddress(m, "GetDpiForMonitor");
    }
    UINT dx = 96, dy = 96;
    if (fn && fn(mon, 0, &dx, &dy) == S_OK && dx) return (int)dx;
    HDC dc = GetDC(NULL);
    int d = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(NULL, dc);
    return d > 0 ? d : 96;
}
static void place_popup(int show) {
    NOTIFYICONIDENTIFIER nii;
    memset(&nii, 0, sizeof nii);
    nii.cbSize = sizeof nii; nii.hWnd = g_hwnd; nii.uID = 1;
    RECT ir;
    POINT anchor;
    if (Shell_NotifyIconGetRect(&nii, &ir) == S_OK) { anchor.x = (ir.left + ir.right) / 2; anchor.y = (ir.top + ir.bottom) / 2; }
    else GetCursorPos(&anchor);
    HMONITOR mon = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi; mi.cbSize = sizeof mi;
    GetMonitorInfoW(mon, &mi);
    g_dpi = monitor_dpi(mon);
    ensure_fonts();
    HDC dc = GetDC(g_hwnd);
    int h = layout(dc, 0);
    ReleaseDC(g_hwnd, dc);
    int w = S(POPUP_W), gap = S(12);
    RECT wa = mi.rcWork, ma = mi.rcMonitor;
    int x, y;
    if (wa.top > ma.top) {                       /* taskbar at the top */
        x = anchor.x - w / 2; y = wa.top + gap;
    } else if (wa.left > ma.left) {              /* left */
        x = wa.left + gap; y = anchor.y - h / 2;
    } else if (wa.right < ma.right) {            /* right */
        x = wa.right - w - gap; y = anchor.y - h / 2;
    } else {                                     /* bottom (or auto-hide) */
        x = anchor.x - w / 2; y = wa.bottom - h - gap;
    }
    if (x > wa.right - w - gap) x = wa.right - w - gap;
    if (x < wa.left + gap) x = wa.left + gap;
    if (y > wa.bottom - h - gap) y = wa.bottom - h - gap;
    if (y < wa.top + gap) y = wa.top + gap;
    SetWindowPos(g_hwnd, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | (show ? SWP_SHOWWINDOW : 0));
    InvalidateRect(g_hwnd, NULL, FALSE);
}
static int vol_from_x(int i, int mx) {
    if (i < 0 || i >= g_nvs || g_vs[i].right <= g_vs[i].left) return 0;
    int span = g_vs[i].right - g_vs[i].left;
    int v = ((mx - g_vs[i].left) * 100 + span / 2) / span;
    v = v < 0 ? 0 : v > 100 ? 100 : v;
    int ten = (v + 5) / 10 * 10;                 /* detents: within 3 of a multiple of 10, it snaps there */
    if (v - ten >= -3 && v - ten <= 3) v = ten;
    return v;
}
static int vol_at(POINT pt) {
    for (int i = 0; i < g_nvs; i++) if (PtInRect(&g_vs[i].hit, pt)) return i;
    return -1;
}
static void vol_send(int i, int v) {             /* linked: every slider gets the same value */
    if (i < 0 || i >= g_nvs) return;
    if (g_m.vol_linked) {
        const char *ser[PC_MAXV];
        for (int k = 0; k < g_nvs; k++) ser[k] = g_vs[k].serial;
        pc_post_volumes(g_eng, ser, g_nvs, v);
    } else pc_post_volume(g_eng, g_vs[i].serial, v);
}
static void vol_commit_wheel(void) {
    if (g_vol_wheel < 0) return;
    KillTimer(g_hwnd, TIMER_VOLWHEEL);
    int i = g_vol_wheel;
    g_vol_wheel = -1;
    vol_send(i, g_vol_preview);
}
static void drag_cancel(void) {
    if (g_vol_drag >= 0) { g_vol_drag = -1; if (GetCapture() == g_hwnd) ReleaseCapture(); }
    int had = g_dragging || g_drag_cand >= 0;
    g_dragging = 0; g_drag_cand = -1; g_drag_idx = -1;
    if (had && GetCapture() == g_hwnd) ReleaseCapture();
}
static void popup_hide(void) {
    vol_commit_wheel();
    drag_cancel();
    if (!g_visible) return;
    g_visible = 0;
    g_hover = g_press = -1;
    ShowWindow(g_hwnd, SW_HIDE);
    KillTimer(g_hwnd, TIMER_TICK);
    KillTimer(g_hwnd, TIMER_FGWATCH);
    g_last_hide = GetTickCount64();
    SetProcessWorkingSetSize(GetCurrentProcess(), (SIZE_T)-1, (SIZE_T)-1);   /* give back the memory the panel used */
}
static void popup_show(void) {
    read_theme();
    pc_snapshot(g_eng, &g_m);
    place_popup(1);
    SetForegroundWindow(g_hwnd);
    SetFocus(g_hwnd);
    g_visible = 1;
    /* If Windows refused to give us the focus, we'd never hear that the user clicked elsewhere:
       watch the foreground window instead and close when it changes. */
    g_fg_at_show = GetForegroundWindow();
    if (g_fg_at_show != g_hwnd) SetTimer(g_hwnd, TIMER_FGWATCH, 250, NULL);
    SetTimer(g_hwnd, TIMER_TICK, 1000, NULL);
    if (g_m.phase == PH_READY) {
        pc_post(g_eng, J_STATES);
        if (g_set.show_np) pc_post(g_eng, J_NOWPLAYING);
        g_last_poll = GetTickCount64();
        if (!g_m.volume_read_at || GetTickCount64() - g_m.volume_read_at > 30000) pc_post(g_eng, J_READ_VOLUME);
    }
}

/* ---------- sign-in window ---------- */
static void login_open_page(void) {
    char url[4096];
    if (!pc_login_url(g_eng, url, sizeof url)) { MessageBoxW(g_login, L"Could not prepare the sign-in.", APP_NAME, MB_ICONWARNING); return; }
    wchar_t *w = to_w(url);
    if (w) ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    free(w);
    g_last_login_error[0] = 0;
    g_last_clip[0] = 0;
    if (g_login) {
        SetDlgItemTextW(g_login, IDC_STATUS, L"Waiting for you to sign in in the browser...");
        SetDlgItemTextW(g_login, IDC_EDIT, L"");
        EnableWindow(GetDlgItem(g_login, IDC_CONTINUE), TRUE);
    }
}
static void login_submit(const char *u8) {
    if (!pc_looks_like_login_url(u8)) {
        SetDlgItemTextW(g_login, IDC_STATUS, L"That address doesn't contain the sign-in code. Copy the whole address of the \"page not found\" page.");
        return;
    }
    SetDlgItemTextW(g_login, IDC_STATUS, L"Signing in...");
    EnableWindow(GetDlgItem(g_login, IDC_CONTINUE), FALSE);
    g_last_login_error[0] = 0;
    pc_post_login(g_eng, u8);
}
static void login_check_clipboard(HWND h) {
    if (!OpenClipboard(h)) { SetTimer(h, TIMER_CLIP, 300, NULL); return; }
    char *u8 = NULL;
    HANDLE d = GetClipboardData(CF_UNICODETEXT);
    if (d) {
        const wchar_t *w = (const wchar_t *)GlobalLock(d);
        if (w) {
            if (wcslen(w) < 8192) u8 = to_u8(w);
            GlobalUnlock(d);
        }
    }
    CloseClipboard();
    if (u8 && pc_looks_like_login_url(u8)) {
        char *code = query_param(u8, "openid.oa2.authorization_code");
        if (code && strcmp(code, g_last_clip) != 0) {   /* each code only once */
            xstrlcpy(g_last_clip, code, sizeof g_last_clip);
            wchar_t *w = to_w(u8);
            if (w) SetDlgItemTextW(h, IDC_EDIT, w);
            free(w);
            login_submit(u8);
        }
        free(code);
    }
    free(u8);
}
static LRESULT CALLBACK login_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        int dpi = g_dpi;
        typedef UINT(WINAPI * GDFW)(HWND);
        GDFW f = (GDFW)(void (*)(void))GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
        if (f) { UINT d = f(h); if (d) dpi = (int)d; }
        NONCLIENTMETRICSW nm; nm.cbSize = sizeof nm;
        SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof nm, &nm, 0);
        nm.lfMessageFont.lfHeight = -MulDiv(9, dpi, 72);
        if (g_login_font) DeleteObject(g_login_font);
        g_login_font = CreateFontIndirectW(&nm.lfMessageFont);
#define D(v) MulDiv((v), dpi, 96)
        const wchar_t *txt =
            L"1.  Your browser opened Amazon's sign-in page. Sign in there (with your 2-step code if Amazon asks).\r\n\r\n"
            L"2.  Amazon then shows a page that says \"Sorry, we couldn't find that page\". That is expected.\r\n\r\n"
            L"3.  On that page, click the address bar and press Ctrl+C to copy the address. Plug Control picks it up "
            L"by itself. If it doesn't, paste the address below and click Continue.";
        HWND c;
        c = CreateWindowExW(0, L"STATIC", txt, WS_CHILD | WS_VISIBLE | SS_LEFT, D(16), D(14), D(488), D(128), h, (HMENU)(INT_PTR)IDC_TEXT, g_inst, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_login_font, TRUE);
        c = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, D(16), D(148), D(380), D(26), h, (HMENU)(INT_PTR)IDC_EDIT, g_inst, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_login_font, TRUE);
        SendMessageW(c, EM_SETLIMITTEXT, 8000, 0);
        c = CreateWindowExW(0, L"BUTTON", L"Continue", WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_DEFPUSHBUTTON, D(404), D(147), D(100), D(28), h, (HMENU)(INT_PTR)IDC_CONTINUE, g_inst, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_login_font, TRUE);
        c = CreateWindowExW(0, L"STATIC", L"Waiting for you to sign in in the browser...", WS_CHILD | WS_VISIBLE | SS_LEFT, D(16), D(186), D(488), D(40), h, (HMENU)(INT_PTR)IDC_STATUS, g_inst, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_login_font, TRUE);
        c = CreateWindowExW(0, L"BUTTON", L"Open sign-in page again", WS_CHILD | WS_VISIBLE | WS_TABSTOP, D(16), D(232), D(180), D(28), h, (HMENU)(INT_PTR)IDC_REOPEN, g_inst, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_login_font, TRUE);
        c = CreateWindowExW(0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE | WS_TABSTOP, D(404), D(232), D(100), D(28), h, (HMENU)(INT_PTR)IDC_CANCEL, g_inst, NULL);
        SendMessageW(c, WM_SETFONT, (WPARAM)g_login_font, TRUE);
        RECT r = { 0, 0, D(520), D(276) };
        AdjustWindowRectEx(&r, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, FALSE, 0);
        SetWindowPos(h, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
#undef D
        AddClipboardFormatListener(h);
        return 0;
    }
    case WM_CLIPBOARDUPDATE: login_check_clipboard(h); return 0;
    case WM_TIMER:
        if (wp == TIMER_CLIP) { KillTimer(h, TIMER_CLIP); login_check_clipboard(h); }
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDOK: case IDC_CONTINUE: {
            int n = GetWindowTextLengthW(GetDlgItem(h, IDC_EDIT));
            wchar_t *w = (wchar_t *)calloc((size_t)n + 1, sizeof(wchar_t));
            if (!w) return 0;
            GetDlgItemTextW(h, IDC_EDIT, w, n + 1);
            char *u8 = to_u8(w);
            free(w);
            if (u8) login_submit(u8);
            free(u8);
            return 0;
        }
        case IDC_REOPEN: login_open_page(); return 0;
        case IDC_CANCEL: case IDCANCEL: DestroyWindow(h); return 0;
        }
        break;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        if ((HWND)lp == GetDlgItem(h, IDC_STATUS)) SetTextColor(dc, RGB(0, 84, 160));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY:
        RemoveClipboardFormatListener(h);
        g_login = NULL;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
static void start_sign_in(void) {
    popup_hide();
    if (!g_login) {
        g_login = CreateWindowExW(0, LOGIN_CLASS, L"Sign in to Amazon - Plug Control", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                                  CW_USEDEFAULT, CW_USEDEFAULT, 560, 330, NULL, NULL, g_inst, NULL);
        if (!g_login) return;
        RECT r, wa;
        GetWindowRect(g_login, &r);
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        SetWindowPos(g_login, NULL, wa.left + (wa.right - wa.left - (r.right - r.left)) / 2, wa.top + (wa.bottom - wa.top - (r.bottom - r.top)) / 2, 0, 0, SWP_NOSIZE | SWP_NOZORDER);
        ShowWindow(g_login, SW_SHOWNORMAL);
    }
    login_open_page();
    /* Opening the browser takes focus; the sign-in window stays visible next to it. */
}

/* ---------- uninstall ---------- */
static int file_starts_with(const wchar_t *path, const char *prefix) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    char buf[64] = {0};
    DWORD got = 0;
    ReadFile(h, buf, sizeof buf - 1, &got, NULL);
    CloseHandle(h);
    return strncmp(buf, prefix, strlen(prefix)) == 0;
}
static void delete_data_files(void) {
    static const wchar_t *files[] = { L"login.json", L"settings.json", L"debug.log", L"login.json.tmp", L"settings.json.tmp" };
    for (size_t i = 0; i < sizeof files / sizeof *files; i++) { wchar_t p[MAX_PATH * 3]; path_join(p, MAX_PATH * 3, g_data, files[i]); DeleteFileW(p); }
    RemoveDirectoryW(g_data);                         /* only if empty */
}
static int run_entry_is_ours(void) {
    wchar_t have[MAX_PATH * 3];
    DWORD sz = sizeof have;
    if (RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, RUN_VALUE, RRF_RT_REG_SZ, NULL, have, &sz) != ERROR_SUCCESS) return 0;
    for (wchar_t *c = have; *c; c++) *c = towlower(*c);
    wchar_t me[MAX_PATH * 2];
    wcscpy(me, g_exe);
    for (wchar_t *c = me; *c; c++) *c = towlower(*c);
    return wcsstr(have, me) != NULL;
}
/* Removes Plug Control. Asked from the tray menu, or by Windows' Installed apps list (--uninstall). */
static void uninstall(void) {
    wchar_t where[MAX_PATH * 3];
    _snwprintf(where, MAX_PATH * 3, L"Plug Control will be removed from:\n%ls\n\nThe Start menu entry and \"Start with Windows\" are removed too. "
               L"Nothing else on this computer is touched.", g_dir);
    where[MAX_PATH * 3 - 1] = 0;
    BOOL del_data = TRUE;
    int go = 0;
    typedef HRESULT(WINAPI * TDI)(const TASKDIALOGCONFIG *, int *, int *, BOOL *);
    HMODULE cc = GetModuleHandleW(L"comctl32.dll");
    TDI tdi = cc ? (TDI)(void (*)(void))GetProcAddress(cc, "TaskDialogIndirect") : NULL;
    if (tdi) {
        TASKDIALOGCONFIG tc; memset(&tc, 0, sizeof tc);
        tc.cbSize = sizeof tc;
        tc.dwFlags = TDF_VERIFICATION_FLAG_CHECKED | TDF_POSITION_RELATIVE_TO_WINDOW;
        tc.dwCommonButtons = TDCBF_YES_BUTTON | TDCBF_NO_BUTTON;
        tc.nDefaultButton = IDNO;
        tc.pszWindowTitle = L"Uninstall Plug Control";
        tc.pszMainIcon = TD_WARNING_ICON;
        tc.pszMainInstruction = L"Uninstall Plug Control?";
        tc.pszContent = where;
        tc.pszVerificationText = L"Also delete my Amazon sign-in and settings";
        tc.pszFooter = L"Optional afterwards: in your Amazon account's device list (or the Alexa app), remove the entry named like \"(your name)'s Plug Control\".";
        tc.pszFooterIcon = TD_INFORMATION_ICON;
        int btn = 0;
        if (tdi(&tc, &btn, NULL, &del_data) == S_OK && btn == IDYES) go = 1;
    } else if (MessageBoxW(NULL, where, L"Uninstall Plug Control", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_SETFOREGROUND) == IDYES) go = 1;
    if (!go) return;
    if (g_thread) { g_quit = 1; SetEvent(g_wake); WaitForSingleObject(g_thread, 5000); }
    if (run_entry_is_ours()) { HKEY k; if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) { RegDeleteValueW(k, RUN_VALUE); RegCloseKey(k); } }
    if (!g_portable) {
        wchar_t p[MAX_PATH * 3];
        if (pci_start_menu_lnk(p, MAX_PATH * 3)) DeleteFileW(p);
        if (pci_desktop_lnk(p, MAX_PATH * 3)) DeleteFileW(p);
        RegDeleteTreeW(HKEY_CURRENT_USER, PCI_UNINST_KEY);
    }
    if (del_data) delete_data_files();
    wchar_t p[MAX_PATH * 3];
    path_join(p, MAX_PATH * 3, g_dir, L"README.txt");
    if (file_starts_with(p, "PLUG CONTROL")) DeleteFileW(p);
    path_join(p, MAX_PATH * 3, g_dir, L"PlugControl-error.txt");   /* left by the old Node version */
    DeleteFileW(p);
    /* the running .exe can't delete itself: ask cmd.exe to do it a moment after we exit,
       then remove the folder only if it is empty (rmdir without /s) */
    wchar_t sys[MAX_PATH], cmdexe[MAX_PATH + 16], cmd[MAX_PATH * 8];
    GetSystemDirectoryW(sys, MAX_PATH);
    _snwprintf(cmdexe, MAX_PATH + 16, L"%ls\\cmd.exe", sys);
    cmdexe[MAX_PATH + 15] = 0;
    _snwprintf(cmd, MAX_PATH * 8, L"cmd.exe /d /c ping -n 3 127.0.0.1 >nul & del /f /q \"%ls\" & rmdir \"%ls\"", g_exe, g_dir);
    cmd[MAX_PATH * 8 - 1] = 0;
    STARTUPINFOW si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    if (CreateProcessW(cmdexe, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, sys, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
    if (g_hwnd) {
        NOTIFYICONDATAW nid; memset(&nid, 0, sizeof nid);
        nid.cbSize = sizeof nid; nid.hWnd = g_hwnd; nid.uID = 1;
        Shell_NotifyIconW(NIM_DELETE, &nid);
    }
    ExitProcess(0);
}

/* ---------- tray icon and menu ---------- */
/* tray icon with a dot while a chosen plug is on */
static HICON g_icon_red;           /* the tray icon while every plug it follows is off (or not known yet) */
static int g_tray_green = -1;
static wchar_t g_tray_tip[128];
/* the green icon with its green swapped for red; the white plug and the soft edges stay as they are */
static HICON make_red_icon(HICON base) {
    ICONINFO ii;
    if (!GetIconInfo(base, &ii)) return NULL;
    HICON out = NULL;
    BITMAP bm;
    int w = 0, h = 0;
    if (ii.hbmColor && GetObjectW(ii.hbmColor, sizeof bm, &bm)) { w = bm.bmWidth; h = bm.bmHeight; }
    if (w >= 8 && w <= 256 && h == w) {
        BITMAPINFO bi; memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER); bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        HDC dc = GetDC(NULL);
        void *bits = NULL;
        HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
        unsigned *mk = (unsigned *)calloc((size_t)w * h, 4);
        if (dib && bits && mk && GetDIBits(dc, ii.hbmColor, 0, (UINT)h, bits, &bi, DIB_RGB_COLORS) == h) {
            unsigned *px = (unsigned *)bits;
            int has_alpha = 0;
            for (int i = 0; i < w * h; i++) if (px[i] >> 24) has_alpha = 1;
            if (!has_alpha && ii.hbmMask && GetDIBits(dc, ii.hbmMask, 0, (UINT)h, mk, &bi, DIB_RGB_COLORS) == h)
                for (int i = 0; i < w * h; i++) px[i] = (px[i] & 0xFFFFFFu) | ((mk[i] & 0xFFFFFFu) ? 0u : 0xFF000000u);
            const double G[3] = { 75, 123, 30 }, Rd[3] = { 36, 40, 192 };   /* B, G, R: the icon's green, and the red */
            for (int i = 0; i < w * h; i++) {
                unsigned v = px[i];
                double c[3] = { (double)(v & 255), (double)((v >> 8) & 255), (double)((v >> 16) & 255) };
                double t = (c[2] - G[2]) / (255.0 - G[2]);          /* how far this pixel is from green towards white */
                t = t < 0 ? 0 : t > 1 ? 1 : t;
                for (int k = 0; k < 3; k++) { c[k] = Rd[k] + (255.0 - Rd[k]) * t; if (c[k] > 255) c[k] = 255; }
                px[i] = (v & 0xFF000000u) | ((unsigned)(c[2] + 0.5) << 16) | ((unsigned)(c[1] + 0.5) << 8) | (unsigned)(c[0] + 0.5);
            }
            HBITMAP mask = CreateBitmap(w, h, 1, 1, NULL);
            if (mask) {
                HDC md = CreateCompatibleDC(dc);
                HGDIOBJ old = SelectObject(md, mask);
                PatBlt(md, 0, 0, w, h, BLACKNESS);
                SelectObject(md, old);
                DeleteDC(md);
                ICONINFO ni; memset(&ni, 0, sizeof ni);
                ni.fIcon = TRUE; ni.hbmMask = mask; ni.hbmColor = dib;
                out = CreateIconIndirect(&ni);
                DeleteObject(mask);
            }
        }
        free(mk);
        if (dib) DeleteObject(dib);
        ReleaseDC(NULL, dc);
    }
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    return out;
}
/* green while a plug it follows is on, red otherwise. It follows the plugs ticked in Settings > Plugs,
   or every plug when none are ticked. The tooltip lists the ones that are on. */
static void tray_update(int force) {
    wchar_t tip[128];
    int green = 0, any_marked = 0;
    wcscpy(tip, APP_NAME);
    for (int i = 0; i < g_m.nplugs; i++) if (g_m.plugs[i].dot) any_marked = 1;
    for (int i = 0; i < g_m.nplugs; i++) {
        const pc_plug *p = &g_m.plugs[i];
        if ((any_marked && !p->dot) || p->on != 1) continue;
        green = 1;
        wchar_t *w = to_w(p->label[0] ? p->label : p->name);
        size_t len = wcslen(tip);
        if (w && len + wcslen(w) + 8 < 128) _snwprintf(tip + len, 128 - len, L"\n%ls is on", w);
        tip[127] = 0;
        free(w);
    }
    if (!force && green == g_tray_green && !wcscmp(tip, g_tray_tip)) return;
    if (!g_icon_red) g_icon_red = make_red_icon(g_icon);
    g_tray_green = green;
    wcscpy(g_tray_tip, tip);
    NOTIFYICONDATAW nid; memset(&nid, 0, sizeof nid);
    nid.cbSize = sizeof nid; nid.hWnd = g_hwnd; nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_TIP | NIF_SHOWTIP;
    nid.hIcon = green || !g_icon_red ? g_icon : g_icon_red;
    wcscpy(nid.szTip, tip);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}
static void tray_add(void) {
    NOTIFYICONDATAW nid; memset(&nid, 0, sizeof nid);
    nid.cbSize = sizeof nid; nid.hWnd = g_hwnd; nid.uID = 1;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP | NIF_SHOWTIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    if (!g_icon_red) g_icon_red = make_red_icon(g_icon);
    nid.hIcon = g_icon_red ? g_icon_red : g_icon;
    wcscpy(nid.szTip, APP_NAME);
    Shell_NotifyIconW(NIM_ADD, &nid);
    nid.uVersion = NOTIFYICON_VERSION_4;
    Shell_NotifyIconW(NIM_SETVERSION, &nid);
    tray_update(1);
}
static void show_menu(int x, int y) {
    pc_snapshot(g_eng, &g_m);
    HMENU m = CreatePopupMenu();
    if (!m) return;
    int signed_in = g_m.phase == PH_READY || g_m.phase == PH_OFFLINE || g_m.phase == PH_STARTING;
    AppendMenuW(m, MF_STRING, ID_OPEN, L"Open Plug Control");
    SetMenuDefaultItem(m, ID_OPEN, FALSE);
    AppendMenuW(m, MF_STRING | (g_m.phase == PH_READY ? 0 : MF_GRAYED), ID_RELOAD, L"Refresh plug list");
    AppendMenuW(m, MF_STRING, ID_SETTINGS, L"Settings...");
    AppendMenuW(m, MF_STRING, ID_UPDATE, L"Check for updates");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING | (startup_enabled() ? MF_CHECKED : 0), ID_STARTUP, L"Start with Windows");
    AppendMenuW(m, MF_STRING, ID_SIGNIN, signed_in ? L"Sign in again..." : L"Sign in...");
    AppendMenuW(m, MF_STRING | (signed_in ? 0 : MF_GRAYED), ID_SIGNOUT, L"Sign out");
    AppendMenuW(m, MF_STRING, ID_UNINSTALL, L"Uninstall Plug Control...");
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, ID_QUIT, L"Quit");
    SetForegroundWindow(g_hwnd);
    UINT align = GetSystemMetrics(SM_MENUDROPALIGNMENT) ? TPM_RIGHTALIGN : TPM_LEFTALIGN;
    TrackPopupMenuEx(m, align | TPM_BOTTOMALIGN | TPM_RIGHTBUTTON, x, y, g_hwnd, NULL);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}
static void quit_app(void) {
    NOTIFYICONDATAW nid; memset(&nid, 0, sizeof nid);
    nid.cbSize = sizeof nid; nid.hWnd = g_hwnd; nid.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g_quit = 1;
    SetEvent(g_wake);
    if (g_thread) WaitForSingleObject(g_thread, 3000);   /* a request in progress may take longer: don't wait for it */
    ExitProcess(0);
}

/* ---------- pop-up window ---------- */
/* ---------- keypad: global hotkeys and the pop-up that slides up above the tray ---------- */
#define TOAST_CLASS    L"PlugControlToast"
#define TOAST_SLIDE_MS 200
#define TOAST_FRAME_MS 15
enum { HK_TOGGLE0 = 1, HK_VOLDOWN = HK_TOGGLE0 + PC_HOTKEYS, HK_VOLUP, HK_PRESS };   /* hotkey id = HK_TOGGLE0 + index into hk_key */
static HWND g_toast;
static unsigned g_toast_seen;
static int g_ts_kind, g_ts_from, g_ts_to, g_ts_state, g_ts_dpi = 96, g_ts_w, g_ts_h, g_ts_gap;   /* state: 0 hidden, 1 sliding up, 2 showing, 3 sliding down */
static char g_ts_text[96];
static double g_ts_vis;                      /* 0 = hidden below the taskbar, 1 = fully up */
static ULONGLONG g_ts_last, g_ts_hold_until;
static RECT g_ts_wa;
static HFONT g_ts_f_msg, g_ts_f_small, g_ts_f_big;
static int g_ts_font_dpi;
static int tsz(int v) { return MulDiv(v, g_ts_dpi, 96); }

static void toast_geometry(void) {          /* bottom right of the work area on the tray's screen, just above the taskbar */
    NOTIFYICONIDENTIFIER nii;
    memset(&nii, 0, sizeof nii);
    nii.cbSize = sizeof nii; nii.hWnd = g_hwnd; nii.uID = 1;
    RECT ir;
    POINT anchor = { 0, 0 };
    HMONITOR mon;
    if (Shell_NotifyIconGetRect(&nii, &ir) == S_OK) {
        anchor.x = (ir.left + ir.right) / 2; anchor.y = (ir.top + ir.bottom) / 2;
        mon = MonitorFromPoint(anchor, MONITOR_DEFAULTTONEAREST);
    } else mon = MonitorFromPoint(anchor, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi; mi.cbSize = sizeof mi;
    if (GetMonitorInfoW(mon, &mi)) { g_ts_wa = mi.rcWork; g_ts_dpi = monitor_dpi(mon); }
    else if (g_ts_wa.right == 0) { g_ts_wa.right = GetSystemMetrics(SM_CXSCREEN); g_ts_wa.bottom = GetSystemMetrics(SM_CYSCREEN); }
    g_ts_gap = tsz(12);
    g_ts_w = tsz(300);
    g_ts_h = g_ts_kind == PC_TOAST_VOLUME ? tsz(72) : tsz(46);
}
static void toast_apply(int first) {         /* put the window where the slide has got to */
    double e = g_ts_vis * g_ts_vis * (3.0 - 2.0 * g_ts_vis);
    int shown = (int)((g_ts_h + g_ts_gap) * e + 0.5);          /* how far up from the bottom edge of the work area */
    int x = g_ts_wa.right - g_ts_w - g_ts_gap;
    int y = g_ts_wa.bottom - shown;
    int rows = shown < g_ts_h ? shown : g_ts_h;                /* rows still above the taskbar: the rest is clipped so it comes out from behind it */
    HRGN rg = rows < g_ts_h ? CreateRectRgn(0, 0, g_ts_w, rows) : NULL;
    SetWindowRgn(g_toast, rg, TRUE);                           /* the system owns the region now */
    SetWindowPos(g_toast, HWND_TOPMOST, x, y, g_ts_w, g_ts_h, SWP_NOACTIVATE | (first ? SWP_SHOWWINDOW : 0));
}
static void toast_show(int kind, const char *text, int from, int to) {
    if (!g_toast) return;
    g_ts_kind = kind; g_ts_from = from; g_ts_to = to;
    xstrlcpy(g_ts_text, text, sizeof g_ts_text);
    read_theme();
    toast_geometry();
    ULONGLONG t = GetTickCount64();
    ULONGLONG hold = kind == PC_TOAST_PROBLEM ? 3200 : kind == PC_TOAST_VOLUME ? 1500 : 1700;
    hold = g_set.toast_len == 0 ? hold * 6 / 10 : g_set.toast_len == 2 ? hold * 2 : hold;
    if (g_set.toast_sound && kind != PC_TOAST_VOLUME) MessageBeep(kind == PC_TOAST_PROBLEM ? MB_ICONEXCLAMATION : MB_OK);
    g_ts_hold_until = t + TOAST_SLIDE_MS + hold;               /* measured from the latest update, so turning the knob keeps it up */
    if (g_ts_state == 0) {
        g_ts_vis = 0.0; g_ts_state = 1; g_ts_last = t;
        toast_apply(1);
        InvalidateRect(g_toast, NULL, FALSE);
        SetTimer(g_toast, 1, TOAST_FRAME_MS, NULL);
    } else {
        if (g_ts_state == 3) g_ts_state = 1;                   /* on its way down: come back up */
        toast_apply(0);
        InvalidateRect(g_toast, NULL, FALSE);
    }
}
static void toast_fonts(void) {
    if (g_ts_font_dpi == g_ts_dpi && g_ts_f_msg) return;
    if (g_ts_f_msg) { DeleteObject(g_ts_f_msg); DeleteObject(g_ts_f_small); DeleteObject(g_ts_f_big); }
    #define TSFONT(px, wt) CreateFontW(-tsz(px), 0, 0, 0, wt, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI")
    g_ts_f_msg = TSFONT(15, FW_SEMIBOLD);
    g_ts_f_small = TSFONT(13, FW_NORMAL);
    g_ts_f_big = TSFONT(19, FW_SEMIBOLD);
    #undef TSFONT
    g_ts_font_dpi = g_ts_dpi;
}
static void toast_paint(HWND h) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    RECT rc; GetClientRect(h, &rc);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
    HGDIOBJ old = SelectObject(mem, bmp);
    theme th = T();
    toast_fonts();
    int onoff = g_ts_kind == PC_TOAST_ON || g_ts_kind == PC_TOAST_OFF;   /* a plug switching: green for on, red for off */
    COLORREF bgc = g_ts_kind == PC_TOAST_ON ? th.on : g_ts_kind == PC_TOAST_OFF ? th.off : th.bg;
    fill(mem, rc, bgc);
    HBRUSH bb = CreateSolidBrush(onoff ? RGB(GetRValue(bgc) * 3 / 4, GetGValue(bgc) * 3 / 4, GetBValue(bgc) * 3 / 4) : th.border);
    FrameRect(mem, &rc, bb);
    DeleteObject(bb);
    RECT stripe = { 0, 0, tsz(4), rc.bottom };
    if (!onoff) fill(mem, stripe, g_ts_kind == PC_TOAST_PROBLEM ? th.warn : th.accent);
    SetBkMode(mem, TRANSPARENT);
    int pad = tsz(18);
    wchar_t *w = to_w(g_ts_text);
    if (g_ts_kind != PC_TOAST_VOLUME) {
        RECT tr = { pad, 0, rc.right - tsz(14), rc.bottom };
        SelectObject(mem, g_ts_f_msg);
        SetTextColor(mem, onoff ? RGB(255, 255, 255) : th.text);
        if (w) DrawTextW(mem, w, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    } else {
        int top = tsz(10), numw = tsz(120);
        RECT nr = { pad, top + tsz(3), rc.right - tsz(14) - numw, top + tsz(23) };
        RECT vr = { rc.right - tsz(14) - numw, top - tsz(1), rc.right - tsz(14), top + tsz(25) };
        wchar_t num[48];
        if (g_ts_from < 0) _snwprintf(num, 48, L"...");
        else if (g_ts_from == g_ts_to) _snwprintf(num, 48, L"%d", g_ts_to);
        else _snwprintf(num, 48, L"%d \u2192 %d", g_ts_from, g_ts_to);
        num[47] = 0;
        SelectObject(mem, g_ts_f_small);
        SetTextColor(mem, th.sub);
        if (w) DrawTextW(mem, w, -1, &nr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
        SelectObject(mem, g_ts_f_big);
        SetTextColor(mem, th.text);
        DrawTextW(mem, num, -1, &vr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        int bx0 = pad, bx1 = rc.right - tsz(14), by = rc.bottom - tsz(24), bh = tsz(8);
        RECT track = { bx0, by, bx1, by + bh };
        fill(mem, track, th.btnborder);
        if (g_ts_from >= 0) {
            RECT fl = { bx0, by, bx0 + (bx1 - bx0) * g_ts_to / 100, by + bh };
            fill(mem, fl, th.accent);
            int mx = bx0 + (bx1 - bx0) * g_ts_from / 100;       /* where it was before the turn */
            RECT mk = { mx - 1, by - tsz(3), mx + 1, by + bh + tsz(3) };
            fill(mem, mk, th.text);
        }
    }
    free(w);
    BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(h, &ps);
}
static LRESULT CALLBACK toast_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: toast_paint(h); return 0;
    case WM_ERASEBKGND: return 1;
    case WM_NCHITTEST: return HTTRANSPARENT;          /* clicks go to whatever is underneath */
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_TIMER: {
        ULONGLONG t = GetTickCount64();
        double dt = (double)(t - g_ts_last) / TOAST_SLIDE_MS;
        g_ts_last = t;
        if (g_ts_state == 1) { g_ts_vis += dt; if (g_ts_vis >= 1.0) { g_ts_vis = 1.0; g_ts_state = 2; } }
        else if (g_ts_state == 2) { if (t >= g_ts_hold_until) g_ts_state = 3; }
        else if (g_ts_state == 3) {
            g_ts_vis -= dt;
            if (g_ts_vis <= 0.0) { g_ts_vis = 0.0; g_ts_state = 0; KillTimer(h, 1); ShowWindow(h, SW_HIDE); return 0; }
        }
        if (g_ts_state == 0) { KillTimer(h, 1); return 0; }
        toast_apply(0);
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}
static void key_text(int key, wchar_t *out, size_t cap) {   /* "Ctrl+Alt+F16" */
    int vk = key & 0xFF, mods = (key >> 8) & 0xFF;
    out[0] = 0;
    if (!vk) { _snwprintf(out, cap, L"None"); out[cap - 1] = 0; return; }
    if (mods & MOD_CONTROL) wcsncat(out, L"Ctrl+", cap - wcslen(out) - 1);
    if (mods & MOD_ALT) wcsncat(out, L"Alt+", cap - wcslen(out) - 1);
    if (mods & MOD_SHIFT) wcsncat(out, L"Shift+", cap - wcslen(out) - 1);
    if (mods & MOD_WIN) wcsncat(out, L"Win+", cap - wcslen(out) - 1);
    wchar_t k[48] = L"";
    if (vk >= VK_F1 && vk <= VK_F24) _snwprintf(k, 48, L"F%d", vk - VK_F1 + 1);
    else {
        UINT sc = MapVirtualKeyW((UINT)vk, MAPVK_VK_TO_VSC);
        LONG lp = (LONG)(sc << 16);
        if (vk == VK_INSERT || vk == VK_DELETE || vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT ||
            vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN || vk == VK_DIVIDE || vk == VK_NUMLOCK) lp |= 1 << 24;
        if (!sc || !GetKeyNameTextW(lp, k, 48)) _snwprintf(k, 48, L"Key %d", vk);
    }
    k[47] = 0;
    wcsncat(out, k, cap - wcslen(out) - 1);
}
static int g_hk_registered[PC_NKEYS];
static void hotkeys_unregister(void) {
    for (int i = 0; i < PC_NKEYS; i++) if (g_hk_registered[i]) { UnregisterHotKey(g_hwnd, HK_TOGGLE0 + i); g_hk_registered[i] = 0; }
}
static void hotkeys_register(int report) {   /* only keys that have a job are taken from other programs */
    hotkeys_unregister();
    if (g_settings_open) return;              /* released while the Settings window records keys */
    wchar_t bad[160] = L"";
    for (int i = 0; i < PC_NKEYS; i++) {
        int key = g_set.hk_key[i], vk = key & 0xFF, mods = (key >> 8) & 0x0F;
        if (!vk) continue;
        if (i < PC_HOTKEYS && !g_set.hk_plug[i][0]) continue;            /* no plug for this key */
        int knob_turn = i == PC_HOTKEYS || i == PC_HOTKEYS + 1;          /* a knob may repeat quickly */
        if (RegisterHotKey(g_hwnd, HK_TOGGLE0 + i, (UINT)mods | (knob_turn ? 0 : MOD_NOREPEAT), (UINT)vk)) { g_hk_registered[i] = 1; continue; }
        wchar_t kt[64];
        key_text(key, kt, 64);
        char *u = to_u8(kt), line[160];
        snprintf(line, sizeof line, "NOTE hotkey %s is already used by another program", u ? u : "?");
        free(u);
        p_log(NULL, line);
        if (wcslen(bad) + wcslen(kt) + 3 < 160) { if (bad[0]) wcscat(bad, L", "); wcscat(bad, kt); }
    }
    if (bad[0] && report) {
        char *u = to_u8(bad), msg[200];
        snprintf(msg, sizeof msg, "%s already used by another program", u ? u : "A key is");
        free(u);
        toast_show(PC_TOAST_PROBLEM, msg, -1, -1);
    }
}
static void settings_open(void);
static void apply_ui_settings(void) {   /* the settings changed (read at start-up, or Settings > OK) */
    pc_get_settings(g_eng, &g_set);
    InterlockedExchange(&g_log_on, g_set.debug_log ? 1 : 0);
    SetTimer(g_hwnd, TIMER_BG, (UINT)(g_set.poll_s >= 5 && g_set.poll_s <= 60 ? g_set.poll_s : 5) * 1000, NULL);
    hotkeys_register(1);
    read_theme();
    if (g_visible) { place_popup(0); InvalidateRect(g_hwnd, NULL, FALSE); }
}
static int any_auto_rules(void) {
    for (int i = 0; i < g_m.nplugs; i++) if (g_m.plugs[i].auto_min > 0 || g_m.plugs[i].off_at >= 0) return 1;
    return 0;
}

static int hit(int x, int y) {
    POINT pt = { x, y };
    for (int i = 0; i < g_nbtn; i++) if (PtInRect(&g_btn[i].r, pt)) return i;
    return -1;
}
static void model_changed(void) {
    InterlockedExchange(&g_model_posted, 0);
    int prev_phase = g_m.phase;
    pc_snapshot(g_eng, &g_m);
    if (g_m.settings_seq != g_set_seen) { g_set_seen = g_m.settings_seq; apply_ui_settings(); }
    if (g_m.toast_seq != g_toast_seen) {                  /* a hotkey, the knob or a timer has something to show */
        g_toast_seen = g_m.toast_seq;
        if (g_m.toast_kind == PC_TOAST_PROBLEM || g_m.toast_kind == PC_TOAST_VOLUME || g_set.toast_on) toast_show(g_m.toast_kind, g_m.toast_text, g_m.toast_from, g_m.toast_to);
    }
    tray_update(0);
    if (g_dragging && (g_m.phase != PH_READY ||
        (g_drag_list == 0 && (g_drag_idx >= g_m.nplugs || strcmp(g_m.plugs[g_drag_idx].id, g_drag_id) != 0)) ||
        (g_drag_list == 1 && (g_drag_idx >= g_m.nvol || strcmp(g_m.echos[g_m.vol_echo[g_drag_idx]].serial, g_drag_id) != 0)))) drag_cancel();
    if (g_m.phase == PH_OFFLINE) SetTimer(g_hwnd, TIMER_RETRY, 60000, NULL);
    else KillTimer(g_hwnd, TIMER_RETRY);
    if (g_visible) {
        RECT wr; GetWindowRect(g_hwnd, &wr);
        HDC dc = GetDC(g_hwnd);
        int h = layout(dc, 0);
        ReleaseDC(g_hwnd, dc);
        if (h != wr.bottom - wr.top) place_popup(0);
        InvalidateRect(g_hwnd, NULL, FALSE);
    }
    if (g_login) {
        if (g_m.login_done) {
            DestroyWindow(g_login);
            popup_show();
        } else if (g_m.login_error[0] && strcmp(g_m.login_error, g_last_login_error) != 0) {
            xstrlcpy(g_last_login_error, g_m.login_error, sizeof g_last_login_error);
            wchar_t *w = to_w(g_m.login_error);
            if (w) SetDlgItemTextW(g_login, IDC_STATUS, w);
            free(w);
            EnableWindow(GetDlgItem(g_login, IDC_CONTINUE), TRUE);
        }
    }
    (void)prev_phase;
}
#include "pc_update.c"
#include "pc_setwin.c"

static LRESULT CALLBACK popup_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_TASKBARCREATED && WM_TASKBARCREATED) { tray_add(); return 0; }
    switch (msg) {
    case WM_APP_TRAY:
        switch (LOWORD(lp)) {
        case NIN_SELECT: case NIN_KEYSELECT:
            if (g_visible) popup_hide();
            else if (GetTickCount64() - g_last_hide > 300) popup_show();
            return 0;
        case WM_CONTEXTMENU:
            popup_hide();
            show_menu(GET_X_LPARAM(wp), GET_Y_LPARAM(wp));
            return 0;
        }
        return 0;
    case WM_APP_MODEL: model_changed(); return 0;
    case WM_APP_SHOW: popup_show(); return 0;
    case WM_APP_UPDATE: update_result((upd_msg *)lp); return 0;
    case WM_WTSSESSION_CHANGE:
        if (wp == WTS_SESSION_LOCK) { g_locked = 1; g_locked_since_check = GetTickCount64(); popup_hide(); }
        else if (wp == WTS_SESSION_UNLOCK) { g_locked = 0; pc_post(g_eng, J_STATES); }
        return 0;
    case WM_POWERBROADCAST:
        if (wp == PBT_APMRESUMEAUTOMATIC || wp == PBT_APMRESUMESUSPEND) {   /* back from sleep: catch up straight away */
            pc_snapshot(g_eng, &g_m);
            if (g_m.phase == PH_OFFLINE) pc_post(g_eng, J_STARTUP);
            else { pc_post(g_eng, J_REFRESH_IF_OLD); pc_post(g_eng, J_STATES); }
        }
        return TRUE;
    case WM_HOTKEY: {
        int id = (int)wp;
        if (g_settings_open) return 0;
        if (id >= HK_TOGGLE0 && id < HK_TOGGLE0 + PC_HOTKEYS) pc_hotkey_toggle(g_eng, id - HK_TOGGLE0);
        else if (id == HK_VOLDOWN) pc_knob_turn(g_eng, -1);
        else if (id == HK_VOLUP) pc_knob_turn(g_eng, 1);
        else if (id == HK_PRESS) pc_knob_press(g_eng);
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) popup_hide();
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) popup_hide();
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: paint(h); return 0;
    case WM_MOUSEMOVE: {
        int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
        if (g_vol_drag >= 0) { g_vol_preview = vol_from_x(g_vol_drag, mx); InvalidateRect(h, NULL, FALSE); return 0; }
        if (g_drag_cand >= 0 && !g_dragging && abs(my - g_press_y) > S(5)) {   /* start lifting the row */
            g_dragging = 1;
            g_drag_idx = g_drag_cand;
            g_drag_target = g_drag_cand;
            if (g_drag_list == 0) {
                memcpy(g_top0, g_rowtop, sizeof g_top0);
                memcpy(g_h0, g_rowh, sizeof g_h0);
                xstrlcpy(g_drag_id, g_m.plugs[g_drag_idx].id, sizeof g_drag_id);
            } else {
                memcpy(g_top0, g_vtop, sizeof g_vtop);
                memcpy(g_h0, g_vh, sizeof g_vh);
                xstrlcpy(g_drag_id, g_m.echos[g_m.vol_echo[g_drag_idx]].serial, sizeof g_drag_id);
            }
            g_drag_off = g_press_y - g_top0[g_drag_idx];
            g_hover = -1;
        }
        if (g_dragging) {
            g_drag_y = my;
            int center = my - g_drag_off + g_h0[g_drag_idx] / 2, t = 0;
            int cnt = g_drag_list == 0 ? g_m.nplugs : g_m.nvol;
            for (int j = 0; j < cnt; j++) if (j != g_drag_idx && g_top0[j] + g_h0[j] / 2 < center) t++;
            g_drag_target = t;
            SetCursor(LoadCursorW(NULL, IDC_SIZENS));
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        int k = hit(mx, my);
        if (k != g_hover) { g_hover = k; InvalidateRect(h, NULL, FALSE); }
        TRACKMOUSEEVENT tme; tme.cbSize = sizeof tme; tme.dwFlags = TME_LEAVE; tme.hwndTrack = h; tme.dwHoverTime = 0;
        TrackMouseEvent(&tme);
        POINT cp = { mx, my };
        SetCursor(LoadCursorW(NULL, (k >= 0 || vol_at(cp) >= 0) ? IDC_HAND : IDC_ARROW));
        return 0;
    }
    case WM_MOUSELEAVE: if (g_hover != -1) { g_hover = -1; InvalidateRect(h, NULL, FALSE); } return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { POINT cp; GetCursorPos(&cp); ScreenToClient(h, &cp); SetCursor(LoadCursorW(NULL, g_dragging ? IDC_SIZENS : (g_hover >= 0 || vol_at(cp) >= 0) ? IDC_HAND : IDC_ARROW)); return TRUE; }
        break;
    case WM_LBUTTONDOWN: {
        int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
        POINT pt = { mx, my };
        int vi = vol_at(pt);
        if (vi >= 0) {                                    /* volume slider */
            vol_commit_wheel();
            g_vol_drag = vi;
            g_vol_preview = vol_from_x(vi, mx);
            SetCapture(h);
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        g_press = hit(mx, my);
        g_drag_cand = -1;
        int nshown = 0;
        for (int i = 0; i < g_m.nplugs; i++) if (!g_m.plugs[i].hidden) nshown++;
        if (g_press < 0 && g_m.phase == PH_READY && nshown > 1) {   /* pressed on a row, not a button: may become a drag */
            for (int i = 0; i < g_m.nplugs; i++)
                if (my >= g_rowtop[i] && my < g_rowtop[i] + g_rowh[i]) { g_drag_cand = i; g_drag_list = 0; g_press_y = my; SetCapture(h); break; }
        }
        if (g_press < 0 && g_drag_cand < 0 && g_m.phase == PH_READY && g_m.nvol > 1) {   /* same for the volume rows */
            for (int i = 0; i < g_m.nvol && i < PC_MAXV; i++)
                if (my >= g_vtop[i] && my < g_vtop[i] + g_vh[i]) { vol_commit_wheel(); g_drag_cand = i; g_drag_list = 1; g_press_y = my; SetCapture(h); break; }
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (g_vol_drag >= 0) {
            int vi = g_vol_drag;
            g_vol_drag = -1;
            if (GetCapture() == h) ReleaseCapture();
            vol_send(vi, vol_from_x(vi, GET_X_LPARAM(lp)));   /* sent once, where you let go */
            pc_snapshot(g_eng, &g_m);
            InvalidateRect(h, NULL, FALSE);
            return 0;
        }
        if (g_dragging && g_drag_list == 1) {
            int n = g_m.nvol < PC_MAXV ? g_m.nvol : PC_MAXV, order[PC_MAXV], k2 = 0;
            if (g_drag_idx < n && !strcmp(g_m.echos[g_m.vol_echo[g_drag_idx]].serial, g_drag_id)) {
                for (int i = 0; i < n; i++) if (i != g_drag_idx) { if (k2 == g_drag_target) order[k2++] = g_drag_idx; order[k2++] = i; }
                if (k2 < n) order[k2++] = g_drag_idx;
                static char keep[PC_MAXV][80];
                const char *ser[PC_MAXV];
                for (int i = 0; i < n; i++) { xstrlcpy(keep[i], g_m.echos[g_m.vol_echo[order[i]]].serial, sizeof keep[i]); ser[i] = keep[i]; }
                pc_set_volume_echos(g_eng, ser, n);       /* new slider order, saved */
                pc_snapshot(g_eng, &g_m);
            }
            drag_cancel();
            InvalidateRect(h, NULL, FALSE);
            g_press = -1;
            return 0;
        }
        if (g_dragging) {
            int n = g_m.nplugs, order[PC_MAXP], k2 = 0;
            if (g_drag_idx < n && !strcmp(g_m.plugs[g_drag_idx].id, g_drag_id)) {
                for (int i = 0; i < n; i++) if (i != g_drag_idx) { if (k2 == g_drag_target) order[k2++] = g_drag_idx; order[k2++] = i; }
                if (k2 < n) order[k2++] = g_drag_idx;
                const char *ids[PC_MAXP];
                for (int i = 0; i < n; i++) ids[i] = g_m.plugs[order[i]].id;
                pc_set_order(g_eng, ids, n);              /* reorders the list now and saves it */
                pc_snapshot(g_eng, &g_m);
            }
            drag_cancel();
            InvalidateRect(h, NULL, FALSE);
            g_press = -1;
            return 0;
        }
        if (g_drag_cand >= 0) drag_cancel();
        int k = hit(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (k >= 0 && k == g_press) {
            button b = g_btn[k];
            if ((b.kind == B_ON || b.kind == B_OFF) && b.plug < g_m.nplugs) {
                pc_post_send(g_eng, g_m.plugs[b.plug].id, b.on);
                SetTimer(h, TIMER_AFTERSEND, 8000, NULL);   /* check the result a little later */
            } else if ((b.kind == B_PREV || b.kind == B_PP || b.kind == B_NEXT) && b.plug < g_m.nvol) {
                const pc_echo *ec = &g_m.echos[g_m.vol_echo[b.plug]];
                int cmd = b.kind == B_PREV ? PC_PREV : b.kind == B_NEXT ? PC_NEXT : ec->np_state == 1 ? PC_PAUSE : PC_PLAY;
                pc_post_media(g_eng, ec->serial, cmd);
                SetTimer(h, TIMER_NPSOON, 2500, NULL);      /* look at what's playing again shortly */
                pc_snapshot(g_eng, &g_m);
                InvalidateRect(h, NULL, FALSE);
            } else if (b.kind == B_LINK) {
                pc_set_volume_linked(g_eng, !g_m.vol_linked);
                pc_snapshot(g_eng, &g_m);
                InvalidateRect(h, NULL, FALSE);
            } else if (b.kind == B_SIGNIN) start_sign_in();
            else if (b.kind == B_RETRY) pc_post(g_eng, J_STARTUP);
        }
        g_press = -1;
        return 0;
    }
    case WM_MOUSEWHEEL: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(h, &pt);
        int vi = vol_at(pt);
        if (vi < 0 || g_vol_drag >= 0) return 0;
        if (g_vol_wheel >= 0 && g_vol_wheel != vi && !g_m.vol_linked) vol_commit_wheel();   /* moved to another slider */
        int base = g_vol_wheel >= 0 ? g_vol_preview : g_m.echos[g_m.vol_echo[vi]].volume;
        if (base < 0) return 0;
        static int acc;                                   /* each wheel notch moves to the next multiple of 5 */
        acc += GET_WHEEL_DELTA_WPARAM(wp);
        int v = base;
        while (acc >= WHEEL_DELTA) { v = (v / 5 + 1) * 5; acc -= WHEEL_DELTA; }
        while (acc <= -WHEEL_DELTA) { v = v % 5 ? v / 5 * 5 : v - 5; acc += WHEEL_DELTA; }
        v = v < 0 ? 0 : v > 100 ? 100 : v;
        if (v == base) return 0;
        g_vol_preview = v < 0 ? 0 : v > 100 ? 100 : v;
        g_vol_wheel = vi;
        SetTimer(h, TIMER_VOLWHEEL, 700, NULL);          /* sent once the wheel stops */
        InvalidateRect(h, NULL, FALSE);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if ((HWND)lp != h && g_vol_drag >= 0) { g_vol_drag = -1; InvalidateRect(h, NULL, FALSE); }
        if ((HWND)lp != h && (g_dragging || g_drag_cand >= 0)) { drag_cancel(); InvalidateRect(h, NULL, FALSE); }
        return 0;
    case WM_TIMER:
        if (update_timer(wp)) return 0;
        if (wp == TIMER_TICK) {
            if (g_dragging) return 0;          /* don't swap the list out from under a drag */
            pc_snapshot(g_eng, &g_m);
            InvalidateRect(h, NULL, FALSE);
        } else if (wp == TIMER_FGWATCH) {
            HWND fg = GetForegroundWindow();
            if (fg == g_hwnd) KillTimer(h, TIMER_FGWATCH);          /* we got the focus after all */
            else if (fg != g_fg_at_show) popup_hide();
        } else if (wp == TIMER_VOLWHEEL) {
            vol_commit_wheel();
            pc_snapshot(g_eng, &g_m);
            InvalidateRect(h, NULL, FALSE);
        } else if (wp == TIMER_BG) {
            if (g_locked) {             /* locked: only the checks that automatic turn-offs need, once a minute */
                if (any_auto_rules() && GetTickCount64() - g_locked_since_check >= 59000) { g_locked_since_check = GetTickCount64(); pc_post(g_eng, J_STATES); }
            } else {
                pc_post(g_eng, J_STATES);   /* skipped by the engine when not connected or Amazon asked to slow down */
                if (g_visible && g_set.show_np) pc_post(g_eng, J_NOWPLAYING);   /* what's playing: only while the panel is open */
            }
        } else if (wp == TIMER_NPSOON) {
            KillTimer(h, TIMER_NPSOON);
            pc_post(g_eng, J_NOWPLAYING);
        } else if (wp == TIMER_RETRY) {
            pc_post(g_eng, J_STARTUP);
        } else if (wp == TIMER_HOURLY) {
            pc_post(g_eng, J_REFRESH_IF_OLD);
        } else if (wp == TIMER_AFTERSEND) {
            KillTimer(h, TIMER_AFTERSEND);
            if (g_visible) pc_post(g_eng, J_STATES);
        }
        return 0;
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id == ID_OPEN) popup_show();
        else if (id == ID_RELOAD) pc_post(g_eng, J_RELOAD);
        else if (id == ID_STARTUP) startup_set(!startup_enabled());
        else if (id == ID_SIGNIN) start_sign_in();
        else if (id == ID_SIGNOUT) {
            if (MessageBoxW(NULL, L"Forget the Amazon sign-in saved on this computer?", APP_NAME, MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND) == IDYES)
                pc_post(g_eng, J_SIGNOUT);
        }
        else if (id == ID_UNINSTALL) { popup_hide(); uninstall(); }
        else if (id == ID_QUIT) quit_app();
        else if (id == ID_SETTINGS) settings_open();
        else if (id == ID_UPDATE) update_check(1);
        return 0;
    }
    case WM_DPICHANGED: return 0;      /* the pop-up is laid out for the tray's monitor each time it opens */
    case WM_SETTINGCHANGE: if (g_visible) { read_theme(); InvalidateRect(h, NULL, FALSE); } return 0;
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION:
        if (wp) { NOTIFYICONDATAW nid; memset(&nid, 0, sizeof nid); nid.cbSize = sizeof nid; nid.hWnd = h; nid.uID = 1; Shell_NotifyIconW(NIM_DELETE, &nid); }
        return 0;
    case WM_CLOSE: popup_hide(); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

/* ---------- start ---------- */
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdline, int show) {
    (void)prev; (void)show;
    g_inst = inst;
    int want_uninstall = cmdline && wcsstr(cmdline, L"--uninstall") != NULL;
    if (want_uninstall) pci_close_running(NULL, 0);        /* from Installed apps: the tray copy must go first */
    HANDLE mutex = CreateMutexW(NULL, TRUE, L"Local\\PlugControlTray-7c1f");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS && !want_uninstall) {   /* already running: just open its pop-up */
        HWND other = FindWindowW(POPUP_CLASS, NULL);
        if (other) {
            DWORD pid = 0;
            GetWindowThreadProcessId(other, &pid);
            AllowSetForegroundWindow(pid);
            PostMessageW(other, WM_APP_SHOW, 0, 0);
        }
        return 0;
    }
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INITCOMMONCONTROLSEX icc; icc.dwSize = sizeof icc; icc.dwICC = ICC_STANDARD_CLASSES | ICC_TAB_CLASSES | ICC_HOTKEY_CLASS | ICC_UPDOWN_CLASS | ICC_DATE_CLASSES;
    InitCommonControlsEx(&icc);
    InitializeCriticalSection(&g_cs);
    InitializeCriticalSection(&g_logcs);

    DWORD n = GetModuleFileNameW(NULL, g_exe, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2) return 1;
    wcscpy(g_dir, g_exe);
    wchar_t *slash = wcsrchr(g_dir, L'\\');
    if (slash) *slash = 0;
    path_join(g_data, MAX_PATH * 2, g_dir, L"data");      /* the old portable layout keeps its data next to the exe */
    DWORD da = GetFileAttributesW(g_data);
    g_portable = da != INVALID_FILE_ATTRIBUTES && (da & FILE_ATTRIBUTE_DIRECTORY);
    if (!g_portable && !pci_data_dir(g_data, MAX_PATH * 2)) path_join(g_data, MAX_PATH * 2, g_dir, L"data");
    if (want_uninstall) { uninstall(); return 0; }

    g_session = WinHttpOpen(L"PlugControl/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!g_session) g_session = WinHttpOpen(L"PlugControl/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (g_session) {   /* TLS 1.2 (and 1.3 where Windows has it) */
        DWORD prot = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
        prot |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
        if (!WinHttpSetOption(g_session, WINHTTP_OPTION_SECURE_PROTOCOLS, &prot, sizeof prot)) {
            prot = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
            WinHttpSetOption(g_session, WINHTTP_OPTION_SECURE_PROTOCOLS, &prot, sizeof prot);
        }
    }

    {   /* LoadIconMetric gives a sharp tray icon at any scaling; look it up so a missing one can't stop the app */
        typedef HRESULT(WINAPI * LIM)(HINSTANCE, PCWSTR, int, HICON *);
        HMODULE cc = LoadLibraryW(L"comctl32.dll");   /* the manifest makes this version 6 */
        LIM f = cc ? (LIM)(void (*)(void))GetProcAddress(cc, "LoadIconMetric") : NULL;
        if (!f || f(inst, MAKEINTRESOURCEW(1), 0 /* LIM_SMALL */, &g_icon) != S_OK || !g_icon)
            g_icon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    }

    WNDCLASSEXW wc; memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = popup_proc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = POPUP_CLASS;
    if (!RegisterClassExW(&wc)) return 1;
    wc.style = 0;
    wc.lpfnWndProc = login_proc;
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = LOGIN_CLASS;
    if (!RegisterClassExW(&wc)) return 1;
    wc.lpfnWndProc = toast_proc;
    wc.hbrBackground = NULL;
    wc.hCursor = NULL;
    wc.lpszClassName = TOAST_CLASS;
    if (!RegisterClassExW(&wc)) return 1;
    wc.lpfnWndProc = settings_proc;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = SET_CLASS;
    if (!RegisterClassExW(&wc)) return 1;

    WM_TASKBARCREATED = RegisterWindowMessageW(L"TaskbarCreated");
    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, POPUP_CLASS, APP_NAME, WS_POPUP, 0, 0, 10, 10, NULL, NULL, inst, NULL);
    if (!g_hwnd) return 1;
    {   /* rounded corners on Windows 11; ignored elsewhere */
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (dwm) {
            typedef HRESULT(WINAPI * DSWA)(HWND, DWORD, LPCVOID, DWORD);
            DSWA f = (DSWA)(void (*)(void))GetProcAddress(dwm, "DwmSetWindowAttribute");
            int pref = 2; /* DWMWCP_ROUND */
            if (f) f(g_hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof pref);
        }
    }

    g_toast = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED | WS_EX_TRANSPARENT, TOAST_CLASS, L"", WS_POPUP, 0, 0, 10, 10, NULL, NULL, inst, NULL);
    if (g_toast) {                                       /* the keypad pop-up: never takes focus or clicks */
        SetLayeredWindowAttributes(g_toast, 0, 255, LWA_ALPHA);
        HMODULE dwm2 = LoadLibraryW(L"dwmapi.dll");
        if (dwm2) {
            typedef HRESULT(WINAPI * DSWA2)(HWND, DWORD, LPCVOID, DWORD);
            DSWA2 f2 = (DSWA2)(void (*)(void))GetProcAddress(dwm2, "DwmSetWindowAttribute");
            int pref2 = 2; /* DWMWCP_ROUND */
            if (f2) f2(g_toast, DWMWA_WINDOW_CORNER_PREFERENCE, &pref2, sizeof pref2);
        }
    }

    pc_platform p; memset(&p, 0, sizeof p);
    p.http = p_http; p.lock = p_lock; p.unlock = p_unlock; p.changed = p_changed; p.wake = p_wake;
    p.mono_ms = p_mono; p.wall_ms = p_wall; p.sleep_ms = p_sleep; p.random = p_random;
    p.read_file = p_read; p.write_file = p_write; p.delete_file = p_delete; p.log = p_log;
    g_eng = pc_engine_new(&p);
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!g_eng || !g_wake) return 1;
    p_log(NULL, "NOTE Plug Control " PC_VERSION " tray started");
    g_thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);   /* default stack: WinHTTP/TLS may need it */
    if (!g_thread) return 1;

    tray_add();
    WTSRegisterSessionNotification(g_hwnd, NOTIFY_FOR_THIS_SESSION);
    SetTimer(g_hwnd, TIMER_HOURLY, 3600 * 1000, NULL);
    SetTimer(g_hwnd, TIMER_BG, BG_CHECK_MS, NULL);
    update_start(cmdline);
    pc_post(g_eng, J_STARTUP);
    if (!cmdline || !wcsstr(cmdline, L"--startup")) PostMessageW(g_hwnd, WM_APP_SHOW, 0, 0);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (g_login && IsDialogMessageW(g_login, &m)) continue;
        if (g_setwin && IsDialogMessageW(g_setwin, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    quit_app();
    return 0;
}

