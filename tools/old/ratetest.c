/* Plug Control rate test: finds how often Amazon lets us read the plugs' on/off status.
   Read-only: it never switches anything. Uses the tray app's own Windows code (pc_win.c). */
#define PC_PLATFORM_ONLY
#include "pc_win.c"
#include <stdarg.h>

#define LADDER_STEP_S   180     /* how long each interval is tried */
#define CONFIRM_S       360
#define REST_S          180
#define BURST_REST_S    300
#define BURST_MAX       100
static const double LADDER[] = { 30, 20, 15, 10, 7, 5, 4, 3, 2, 1, 0 };
static const int COOLDOWN_WAITS[] = { 5, 10, 15, 30, 30, 60, 60, 120, 120, 300, 300, 600 };

static FILE *g_csv;
static sbuf g_rep;          /* report, rewritten after every finding */
static int g_seq;
static ULONGLONG g_t0;
static int g_total, g_ok, g_throttled, g_empty, g_net;
static double g_best_ok = -1, g_first_fail = -1;   /* sustained intervals */
static char g_phase[64];

static void out(const char *fmt, ...) {
    char b[600];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    printf("%02u:%02u:%02u  %s\n", st.wHour, st.wMinute, st.wSecond, b);
    fflush(stdout);
}
static void save_report(void) {
    wchar_t p[MAX_PATH * 3];
    path_join(p, MAX_PATH * 3, g_data, L"ratetest-report.txt");
    sbuf all; sb_init(&all);
    sb_adds(&all, "PLUG CONTROL RATE TEST (status checks only; nothing was switched)\r\n\r\n");
    sb_addf(&all, "Requests: %d   ok: %d   refused (rate limit): %d   empty answers: %d   connection errors: %d\r\n",
            g_total, g_ok, g_throttled, g_empty, g_net);
    sb_addf(&all, "Running time: %u min\r\n\r\n", (unsigned)((GetTickCount64() - g_t0) / 60000));
    sb_adds(&all, sb_str(&g_rep));
    HANDLE h = CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(h, all.data, (DWORD)all.len, &w, NULL); CloseHandle(h); }
    sb_free(&all);
}
static void rep(const char *fmt, ...) {
    char b[600];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    sb_addf(&g_rep, "%02u:%02u  %s\r\n", st.wHour, st.wMinute, b);
    out("** %s", b);
    save_report();
}
static const char *rname(int r) {
    switch (r) { case PROBE_OK: return "ok"; case PROBE_EMPTY: return "EMPTY"; case PROBE_THROTTLED: return "REFUSED";
                 case PROBE_NET: return "no-connection"; case PROBE_AUTH: return "SIGN-IN"; default: return "error"; }
}
/* one status request; returns its result and prints/logs it */
static int probe(double interval) {
    pc_probe pr;
    ULONGLONG t = GetTickCount64();
    pc_probe_states(g_eng, &pr);
    unsigned ms = (unsigned)(GetTickCount64() - t);
    g_seq++; g_total++;
    if (pr.result == PROBE_OK) g_ok++;
    else if (pr.result == PROBE_THROTTLED) g_throttled++;
    else if (pr.result == PROBE_EMPTY) g_empty++;
    else if (pr.result == PROBE_NET) g_net++;
    SYSTEMTIME st; GetSystemTime(&st);
    if (g_csv) {
        fprintf(g_csv, "%04u-%02u-%02uT%02u:%02u:%02uZ,%s,%.1f,%d,%s,%d,%d,%u,\"%s\"\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                st.wSecond, g_phase, interval, g_seq, rname(pr.result), pr.http, pr.powered, ms, pr.detail);
        fflush(g_csv);
    }
    out("%-14s #%-4d %-13s HTTP %3d  plugs read %d  %4u ms%s%s", g_phase, g_seq, rname(pr.result), pr.http, pr.powered, ms,
        pr.detail[0] ? "  " : "", pr.detail);
    if (pr.result == PROBE_AUTH) {
        rep("Amazon no longer accepts the sign-in. Stopping. (Open Plug Control and sign in again.)");
        save_report();
        printf("\nPress Enter to close.\n"); getchar(); ExitProcess(1);
    }
    return pr.result;
}
static int is_limit(int r) { return r == PROBE_THROTTLED || r == PROBE_EMPTY; }
static void wait_s(double s) {   /* shows a live countdown so the window visibly keeps working */
    if (s <= 0) return;
    ULONGLONG end = GetTickCount64() + (ULONGLONG)(s * 1000);
    if (s < 10) { Sleep((DWORD)(s * 1000)); return; }
    for (;;) {
        ULONGLONG t = GetTickCount64();
        if (t >= end) break;
        printf("\r          waiting... %3u s left ", (unsigned)((end - t + 999) / 1000));
        fflush(stdout);
        Sleep(end - t > 1000 ? 1000 : (DWORD)(end - t));
    }
    printf("\r                                    \r");
    fflush(stdout);
}

/* after a refusal: how long until Amazon answers again? */
static void cooldown(const char *what) {
    ULONGLONG hit = GetTickCount64();
    snprintf(g_phase, sizeof g_phase, "cooldown");
    for (size_t i = 0; i < sizeof COOLDOWN_WAITS / sizeof *COOLDOWN_WAITS; i++) {
        out("waiting %d s, then trying again...", COOLDOWN_WAITS[i]);
        wait_s(COOLDOWN_WAITS[i]);
        int r = probe(0);
        while (r == PROBE_NET) { wait_s(30); r = probe(0); }
        if (r == PROBE_OK) {
            rep("  after %s: Amazon answered again %u s later (%u tries in between).", what, (unsigned)((GetTickCount64() - hit) / 1000), (unsigned)(i + 1));
            return;
        }
    }
    rep("  after %s: still refused after %u min.", what, (unsigned)((GetTickCount64() - hit) / 60000));
}
/* ask every `interval` seconds for `secs`; returns 1 if Amazon refused, 0 if all fine */
static int run_interval(double interval, int secs, const char *label) {
    snprintf(g_phase, sizeof g_phase, "%s %gs", label, interval);
    ULONGLONG start = GetTickCount64();
    int n = 0;
    while (GetTickCount64() - start < (ULONGLONG)secs * 1000) {
        ULONGLONG t = GetTickCount64();
        int r = probe(interval);
        n++;
        if (is_limit(r)) {
            rep("%s every %g s: REFUSED after %d requests in %u s (%s).", label, interval, n,
                (unsigned)((GetTickCount64() - start) / 1000), rname(r));
            return 1;
        }
        if (r == PROBE_NET) { wait_s(30); continue; }
        ULONGLONG used = GetTickCount64() - t;
        if (interval * 1000 > used) Sleep((DWORD)(interval * 1000 - used));
    }
    rep("%s every %g s: all %d requests answered over %d min.", label, interval, n, secs / 60);
    return 0;
}
static void burst(int nr) {
    snprintf(g_phase, sizeof g_phase, "burst %d", nr);
    ULONGLONG start = GetTickCount64();
    for (int n = 1; n <= BURST_MAX; n++) {
        int r = probe(0);
        if (is_limit(r)) {
            rep("Burst %d (back to back, after a %d min rest): REFUSED at request %d, %.1f s after the start.", nr, BURST_REST_S / 60, n,
                (GetTickCount64() - start) / 1000.0);
            cooldown("the burst");
            return;
        }
    }
    rep("Burst %d: all %d back-to-back requests answered in %.1f s.", nr, BURST_MAX, (GetTickCount64() - start) / 1000.0);
}
static BOOL WINAPI on_ctrl(DWORD t) {
    (void)t;
    rep("Stopped early (window closed or Ctrl+C).");
    save_report();
    if (g_csv) fflush(g_csv);
    return FALSE;
}

int wmain(void) {
    SetConsoleOutputCP(CP_UTF8);
    {   /* a click in the window would otherwise start "Select" mode and freeze the test */
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode;
        if (GetConsoleMode(in, &mode)) SetConsoleMode(in, (mode & ~(DWORD)ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS);
    }
    SetConsoleTitleW(L"Plug Control rate test");
    printf("PLUG CONTROL RATE TEST\n======================\n"
           "Finds how often Amazon lets Plug Control read your plugs' on/off status.\n"
           "It only READS status. It never switches anything on or off.\n"
           "Takes about an hour. Leave this window open; close it any time to stop.\n"
           "Results: data\\ratetest-report.txt (summary) and data\\ratetest.csv (every request).\n\n");
    HANDLE tray = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\PlugControlTray-7c1f");
    if (tray) {
        printf("Plug Control is running in the tray. Quit it first (right-click its icon > Quit),\n"
               "so it doesn't use up Amazon's allowance during the test. Then start this again.\n\nPress Enter to close.\n");
        getchar();
        return 1;
    }
    InitializeCriticalSection(&g_cs);
    InitializeCriticalSection(&g_logcs);
    DWORD n = GetModuleFileNameW(NULL, g_exe, MAX_PATH * 2);
    if (!n || n >= MAX_PATH * 2) return 1;
    wcscpy(g_dir, g_exe);
    wchar_t *slash = wcsrchr(g_dir, L'\\');
    if (slash) *slash = 0;
    path_join(g_data, MAX_PATH * 2, g_dir, L"data");
    g_session = WinHttpOpen(L"PlugControl/1.0", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!g_session) g_session = WinHttpOpen(L"PlugControl/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    g_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    pc_platform p; memset(&p, 0, sizeof p);
    p.http = p_http; p.lock = p_lock; p.unlock = p_unlock; p.changed = p_changed; p.wake = p_wake;
    p.mono_ms = p_mono; p.wall_ms = p_wall; p.sleep_ms = p_sleep; p.random = p_random;
    p.read_file = p_read; p.write_file = p_write; p.delete_file = p_delete; p.log = p_log;
    g_eng = pc_engine_new(&p);
    if (!g_session || !g_eng) { printf("Could not start the network connection.\n"); getchar(); return 1; }
    sb_init(&g_rep);
    g_t0 = GetTickCount64();

    out("connecting to Alexa with the saved sign-in...");
    pc_post(g_eng, J_STARTUP);
    pc_job j; uint64_t w;
    while (pc_next_job(g_eng, &j, &w)) pc_run_job(g_eng, &j);
    pc_snapshot(g_eng, &g_m);
    if (g_m.phase != PH_READY || !g_m.nplugs) {
        printf("\nCould not connect (%s). Open Plug Control, make sure your plugs show up, quit it, then run this again.\n\nPress Enter to close.\n",
               g_m.phase == PH_SIGNED_OUT ? "not signed in" : g_m.status[0] ? g_m.status : "no plugs found");
        getchar();
        return 1;
    }
    wchar_t cp[MAX_PATH * 3];
    path_join(cp, MAX_PATH * 3, g_data, L"ratetest.csv");
    g_csv = _wfopen(cp, L"w");
    if (g_csv) fprintf(g_csv, "time_utc,phase,interval_s,seq,result,http,plugs_read,ms,detail\n");
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    rep("Connected. %d plugs. Each request reads all of them at once (one request = one status check).", g_m.nplugs);
    out("quiet minute first, so start-up requests don't count...");
    wait_s(60);

    /* 1. faster and faster, until Amazon refuses */
    for (size_t i = 0; i < sizeof LADDER / sizeof *LADDER; i++) {
        double iv = LADDER[i];
        if (run_interval(iv, iv == 0 ? 120 : LADDER_STEP_S, "steady")) {
            g_first_fail = iv;
            cooldown("that refusal");
            break;
        }
        g_best_ok = iv;
    }
    /* 2. confirm the fastest steady rate that worked, for longer; step back if it doesn't hold */
    if (g_first_fail >= 0) {
        for (int tries = 0; tries < 3 && g_best_ok >= 0; tries++) {
            out("resting %d min before confirming...", REST_S / 60);
            wait_s(REST_S);
            if (!run_interval(g_best_ok, CONFIRM_S, "confirm")) break;
            cooldown("that refusal");
            g_first_fail = g_best_ok;
            double slower = -1;
            for (size_t i = 0; i < sizeof LADDER / sizeof *LADDER; i++) if (LADDER[i] > g_best_ok) slower = LADDER[i];
            g_best_ok = slower;
        }
    }
    /* 3. how many quick requests in a row are allowed after a rest? (twice, to see if it's consistent) */
    for (int b = 1; b <= 2; b++) {
        out("resting %d min before burst test %d...", BURST_REST_S / 60, b);
        wait_s(BURST_REST_S);
        burst(b);
    }
    /* summary */
    sb_adds(&g_rep, "\r\nSUMMARY\r\n");
    if (g_first_fail < 0) sb_addf(&g_rep, "Amazon never refused a steady rate, down to back-to-back requests.\r\n");
    else sb_addf(&g_rep, "Fastest steady rate that held: one check every %g s. Refused at: every %g s.\r\n", g_best_ok, g_first_fail);
    double rec = g_best_ok < 0 ? 60 : (g_best_ok * 2 < 10 ? 10 : g_best_ok * 2);
    if (g_first_fail < 0) rec = 10;
    sb_addf(&g_rep, "Suggested background check for the keypad lights: every %g s (twice the fastest rate that held, at least 10 s),\r\n"
                    "which leaves room for button presses and other PCs.\r\n", rec);
    save_report();
    out("DONE. Summary saved to data\\ratetest-report.txt");
    printf("\n%s\nPress Enter to close.\n", sb_str(&g_rep));
    if (g_csv) fclose(g_csv);
    getchar();
    return 0;
}
