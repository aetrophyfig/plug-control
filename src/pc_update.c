/* Plug Control - automatic updates. Included by pc_win.c, so it shares its statics.
   Reads update/latest.json from the public GitHub repository, downloads the setup it names and checks
   its size and SHA-256. When no keypad or panel command is on its way, it runs that setup with /update:
   setup closes this copy, installs over it and starts the new one ("--updated" shows a pop-up). */

#define UPD_HOST      "raw.githubusercontent.com"
#define UPD_BASE      "/aetrophyfig/plug-control/main/"
#define TIMER_UPDATE  10
#define TIMER_UPDWAIT 11
#define TIMER_UPDNOTE 12
#define WM_APP_UPDATE (WM_APP + 4)
#define UPD_FIRST_MS  (3 * 60 * 1000)          /* first look a few minutes after start */
#define UPD_EVERY_MS  (6 * 3600 * 1000)        /* then every 6 hours */

static void sw_close(void);
enum { UPD_CURRENT = 1, UPD_READY, UPD_FAILED };
typedef struct { int result, manual; char ver[32], why[200]; wchar_t file[MAX_PATH * 2]; } upd_msg;
static volatile LONG g_upd_busy;
static int g_upd_no_auto;                       /* an update didn't install during this run: no more automatic tries until restart */
static int g_upd_note;                          /* 1 = say "updated", 2 = say it didn't install */
static wchar_t g_upd_file[MAX_PATH * 2];        /* downloaded setup waiting for a quiet moment */
static char g_upd_ver[32];

/* only the copy that setup installed updates itself (an old portable copy would get a second install) */
static int upd_allowed(void) {
    wchar_t inst[MAX_PATH * 2];
    return !g_portable && pci_install_dir(inst, MAX_PATH * 2) && !_wcsicmp(inst, g_dir);
}
static int upd_temp_dir(wchar_t *out, size_t cap) {
    wchar_t t[MAX_PATH + 1];
    DWORD n = GetTempPathW(MAX_PATH + 1, t);
    if (!n || n > MAX_PATH) return 0;
    _snwprintf(out, cap, L"%lsPlugControlUpdate", t);
    out[cap - 1] = 0;
    return 1;
}
static void upd_clean_temp(void) {   /* setups downloaded earlier (the one that ran can't delete itself) */
    wchar_t dir[MAX_PATH * 2], pat[MAX_PATH * 2 + 8], f[MAX_PATH * 3];
    if (!upd_temp_dir(dir, MAX_PATH * 2)) return;
    _snwprintf(pat, MAX_PATH * 2 + 8, L"%ls\\*.exe", dir); pat[MAX_PATH * 2 + 7] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do { path_join(f, MAX_PATH * 3, dir, fd.cFileName); DeleteFileW(f); } while (FindNextFileW(h, &fd));
    FindClose(h);
    RemoveDirectoryW(dir);
}
static int sha256_hex(const void *data, size_t n, char out[65]) {
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hh = NULL;
    unsigned char d[32];
    int ok = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0))
          && BCRYPT_SUCCESS(BCryptCreateHash(alg, &hh, NULL, 0, NULL, 0, 0))
          && BCRYPT_SUCCESS(BCryptHashData(hh, (PUCHAR)data, (ULONG)n, 0))
          && BCRYPT_SUCCESS(BCryptFinishHash(hh, d, sizeof d, 0));
    if (hh) BCryptDestroyHash(hh);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    if (ok) for (int i = 0; i < 32; i++) snprintf(out + i * 2, 3, "%02x", d[i]);
    return ok;
}
static int upd_get(const char *path, pc_http_resp *rs) {
    pc_http_req rq;
    memset(&rq, 0, sizeof rq);
    rq.method = "GET"; rq.host = UPD_HOST; rq.path = path; rq.timeout_ms = 30000;
    rq.hn[0] = "Cache-Control"; rq.hv[0] = "no-cache"; rq.nh = 1;
    pc_resp_init(rs);
    return p_http(NULL, &rq, rs);
}
static DWORD WINAPI upd_thread(LPVOID arg) {
    upd_msg *m = (upd_msg *)calloc(1, sizeof *m);
    if (!m) { InterlockedExchange(&g_upd_busy, 0); return 0; }
    m->manual = (int)(INT_PTR)arg;
    m->result = UPD_FAILED;
    char file[256], sha[80], path[400], got[65];
    long size = 0;
    pc_http_resp rs;
    upd_get(UPD_BASE "update/latest.json", &rs);
    if (rs.status != 200) {
        snprintf(m->why, sizeof m->why, rs.status == 404 ? "GitHub has no update information (is the repository public?)" :
                 rs.status ? "GitHub answered with error %d" : "Couldn't reach GitHub", rs.status);
    } else if (!pc_parse_update(sb_str(&rs.body), m->ver, sizeof m->ver, file, sizeof file, sha, sizeof sha, &size)) {
        snprintf(m->why, sizeof m->why, "The update information on GitHub isn't readable");
    } else if (pc_ver_cmp(m->ver, PC_VERSION) <= 0) {
        m->result = UPD_CURRENT;
    } else {
        pc_resp_free(&rs);
        snprintf(path, sizeof path, UPD_BASE "%s", file);
        upd_get(path, &rs);
        const unsigned char *b = (const unsigned char *)rs.body.data;
        if (rs.status != 200) snprintf(m->why, sizeof m->why, "Couldn't download version %s (error %d)", m->ver, rs.status);
        else if ((long)rs.body.len != size || size < 2 || b[0] != 'M' || b[1] != 'Z' || !sha256_hex(b, rs.body.len, got) || strcmp(got, sha) != 0)
            snprintf(m->why, sizeof m->why, "The download of version %s didn't match its checksum, so it wasn't used", m->ver);
        else {
            wchar_t dir[MAX_PATH * 2], name[64];
            wchar_t *wv = to_w(m->ver);
            _snwprintf(name, 64, L"PlugControlSetup-%ls.exe", wv ? wv : L"new"); name[63] = 0;
            free(wv);
            if (upd_temp_dir(dir, MAX_PATH * 2)) {
                CreateDirectoryW(dir, NULL);
                path_join(m->file, MAX_PATH * 2, dir, name);
                HANDLE h = CreateFileW(m->file, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
                DWORD put = 0;
                BOOL ok = h != INVALID_HANDLE_VALUE && WriteFile(h, b, (DWORD)rs.body.len, &put, NULL) && put == (DWORD)rs.body.len;
                if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
                if (ok) m->result = UPD_READY;
                else { DeleteFileW(m->file); snprintf(m->why, sizeof m->why, "Couldn't save the update to the temp folder"); }
            } else snprintf(m->why, sizeof m->why, "No temp folder");
        }
    }
    pc_resp_free(&rs);
    InterlockedExchange(&g_upd_busy, 0);
    if (!g_hwnd || !PostMessageW(g_hwnd, WM_APP_UPDATE, 0, (LPARAM)m)) free(m);
    return 0;
}
static void update_check(int manual) {
    if (!upd_allowed()) {
        if (manual) MessageBoxW(g_setwin ? g_setwin : NULL, L"Only the installed copy of Plug Control updates itself. Install it with PlugControlSetup.exe.",
                                APP_NAME, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
        return;
    }
    if (!manual && (!g_set.auto_update || g_upd_no_auto || g_upd_file[0])) return;
    if (InterlockedCompareExchange(&g_upd_busy, 1, 0) != 0) return;
    HANDLE t = CreateThread(NULL, 0, upd_thread, (LPVOID)(INT_PTR)manual, 0, NULL);
    if (t) CloseHandle(t); else InterlockedExchange(&g_upd_busy, 0);
}
/* every few seconds while an update is waiting: install it once nothing is going on */
static void update_try_install(void) {
    if (!g_upd_file[0]) { KillTimer(g_hwnd, TIMER_UPDWAIT); return; }
    if (pc_busy(g_eng) || g_settings_open || g_login || g_visible) return;   /* a command on its way, or you're using the app */
    KillTimer(g_hwnd, TIMER_UPDWAIT);
    wchar_t cmd[MAX_PATH * 2 + 16];
    _snwprintf(cmd, MAX_PATH * 2 + 16, L"\"%ls\" /update", g_upd_file); cmd[MAX_PATH * 2 + 15] = 0;
    STARTUPINFOW si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    char line[200];
    snprintf(line, sizeof line, "NOTE update: installing %s", g_upd_ver);
    p_log(NULL, line);
    if (CreateProcessW(g_upd_file, cmd, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {   /* setup closes this copy */
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        return;
    }
    p_log(NULL, "NOTE update: setup didn't start");
    DeleteFileW(g_upd_file);
    g_upd_file[0] = 0;
    g_upd_no_auto = 1;
    toast_show(PC_TOAST_PROBLEM, "Plug Control update didn't start", -1, -1);
}
static void update_result(upd_msg *m) {   /* WM_APP_UPDATE: the check finished */
    char line[300];
    snprintf(line, sizeof line, "NOTE update check: %s%s%s", m->result == UPD_READY ? "downloaded " : m->result == UPD_CURRENT ? "up to date" : "failed: ",
             m->result == UPD_READY ? m->ver : "", m->result == UPD_FAILED ? m->why : "");
    p_log(NULL, line);
    HWND owner = g_setwin ? g_setwin : NULL;
    if (m->result == UPD_CURRENT && m->manual) {
        MessageBoxW(owner, L"You have the newest version, " PC_VERSION_W L".", APP_NAME, MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND);
    } else if (m->result == UPD_FAILED && m->manual) {
        wchar_t *w = to_w(m->why);
        MessageBoxW(owner, w ? w : L"The update check didn't work.", APP_NAME, MB_OK | MB_ICONWARNING | MB_SETFOREGROUND);
        free(w);
    } else if (m->result == UPD_READY) {
        int go = 1;
        if (m->manual) {
            wchar_t q[200], *wv = to_w(m->ver);
            _snwprintf(q, 200, L"Plug Control %ls is available (you have " PC_VERSION_W L").\n\nInstall it now? Plug Control restarts by itself; your settings and sign-in stay.", wv ? wv : L"");
            q[199] = 0; free(wv);
            go = MessageBoxW(owner, q, APP_NAME, MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND) == IDYES;
        }
        if (go) {
            if (g_upd_file[0] && _wcsicmp(g_upd_file, m->file) != 0) DeleteFileW(g_upd_file);
            wcscpy(g_upd_file, m->file);
            xstrlcpy(g_upd_ver, m->ver, sizeof g_upd_ver);
            if (m->manual && g_setwin) sw_close();                 /* it waits for the Settings window anyway */
            SetTimer(g_hwnd, TIMER_UPDWAIT, 3000, NULL);
        } else DeleteFileW(m->file);
    }
    free(m);
}
static void update_start(PWSTR cmdline) {   /* at start-up */
    if (cmdline && wcsstr(cmdline, L"--updated")) g_upd_note = 1;
    if (cmdline && wcsstr(cmdline, L"--update-failed")) { g_upd_note = 2; g_upd_no_auto = 1; }
    upd_clean_temp();
    if (g_upd_note) SetTimer(g_hwnd, TIMER_UPDNOTE, 2000, NULL);
    SetTimer(g_hwnd, TIMER_UPDATE, UPD_FIRST_MS, NULL);
}
static int update_timer(WPARAM id) {   /* 1 = it was one of ours */
    if (id == TIMER_UPDATE) { SetTimer(g_hwnd, TIMER_UPDATE, UPD_EVERY_MS, NULL); update_check(0); return 1; }
    if (id == TIMER_UPDWAIT) { update_try_install(); return 1; }
    if (id == TIMER_UPDNOTE) {
        KillTimer(g_hwnd, TIMER_UPDNOTE);
        if (g_upd_note == 1) toast_show(PC_TOAST_INFO, "Plug Control updated to " PC_VERSION, -1, -1);
        else if (g_upd_note == 2) toast_show(PC_TOAST_PROBLEM, "Plug Control update didn't install", -1, -1);
        g_upd_note = 0;
        return 1;
    }
    return 0;
}
