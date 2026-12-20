/* Plug Control command rate test: switches ONE plug (Exhaust) on and off, faster and faster,
   to find how many On/Off commands Amazon accepts and how long it refuses after that.
   Uses the tray app's own Windows code (pc_win.c) and exactly the command the On/Off buttons send. */
#define PC_PLATFORM_ONLY
#include "pc_win.c"
#include <stdarg.h>

#define TEST_PLUG       "Exhaust"
#define LADDER_STEP_S   180
#define CONFIRM_S       360
#define REST_S          180
#define BURST_REST_S    300
#define BURST_MAX       30
#define VERIFY_MIN_IV   4.0     /* at this interval or slower, check 2.5 s later that the plug really switched */
static const double LADDER[] = { 30, 20, 15, 10, 7, 5, 4, 3, 2, 1, 0 };
static const int COOLDOWN_WAITS[] = { 5, 10, 15, 30, 30, 60, 60, 120, 120, 300, 300, 600 };

static FILE *g_csv;
static sbuf g_rep;
static int g_seq, g_total, g_ok, g_refused, g_net, g_confirmed, g_not_confirmed, g_unverifiable;
static ULONGLONG g_t0;
static double g_best_ok = -1, g_first_fail = -1;
static char g_phase[64];
static int g_next_on = 1;       /* commands alternate on / off */
static int g_orig = -1;         /* the bulb's state before the test */

static void out(const char *fmt, ...) {
    char b[600];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    printf("%02u:%02u:%02u  %s\n", st.wHour, st.wMinute, st.wSecond, b);
    fflush(stdout);
}
static void save_report(void) {
    wchar_t p[MAX_PATH * 3];
    path_join(p, MAX_PATH * 3, g_data, L"cmdtest-report.txt");
    sbuf all; sb_init(&all);
    sb_adds(&all, "PLUG CONTROL COMMAND RATE TEST (On/Off commands to \"" TEST_PLUG "\" only)\r\n\r\n");
    sb_addf(&all, "Commands: %d   accepted: %d   refused (rate limit): %d   connection errors: %d\r\n", g_total, g_ok, g_refused, g_net);
    sb_addf(&all, "Checked afterwards: plug really switched %d times, did NOT switch %d times, couldn't tell %d times\r\n",
            g_confirmed, g_not_confirmed, g_unverifiable);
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
    switch (r) { case PROBE_OK: return "accepted"; case PROBE_THROTTLED: return "REFUSED"; case PROBE_NET: return "no-connection";
                 case PROBE_AUTH: return "SIGN-IN"; default: return "error"; }
}
static const char *sname(int v) { return v == 1 ? "on" : v == 0 ? "off" : v == -2 ? "not responding" : "unknown"; }

/* one command (alternating on/off); with verify, reads the bulb 2.5 s later */
static int command(double interval, int verify) {
    pc_probe pr;
    int want = g_next_on;
    ULONGLONG t = GetTickCount64();
    pc_probe_command(g_eng, TEST_PLUG, want, &pr);
    unsigned ms = (unsigned)(GetTickCount64() - t);
    g_seq++; g_total++;
    if (pr.result == PROBE_OK) { g_ok++; g_next_on = !g_next_on; }
    else if (pr.result == PROBE_THROTTLED) g_refused++;
    else if (pr.result == PROBE_NET) g_net++;
    const char *ver = "";
    if (verify && pr.result == PROBE_OK) {
        Sleep(2500);
        int s = pc_read_plug(g_eng, TEST_PLUG);
        if (s == want) { g_confirmed++; ver = "switched"; }
        else if (s == 0 || s == 1) { g_not_confirmed++; ver = "DID NOT SWITCH"; }
        else { g_unverifiable++; ver = s == -2 ? "plug not responding" : "couldn't read"; }
    }
    SYSTEMTIME st; GetSystemTime(&st);
    if (g_csv) {
        fprintf(g_csv, "%04u-%02u-%02uT%02u:%02u:%02uZ,%s,%.1f,%d,%s,%s,%d,%u,%s\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                st.wSecond, g_phase, interval, g_seq, want ? "on" : "off", rname(pr.result), pr.http, ms, ver);
        fflush(g_csv);
    }
    out("%-14s #%-4d turn %-3s %-13s HTTP %3d %4u ms  %s", g_phase, g_seq, want ? "on" : "off", rname(pr.result), pr.http, ms, ver);
    if (pr.result == PROBE_AUTH) {
        rep("Amazon no longer accepts the sign-in. Stopping. (Open Plug Control and sign in again.)");
        printf("\nPress Enter to close.\n"); getchar(); ExitProcess(1);
    }
    if (pr.result == PROBE_BAD && !strcmp(pr.detail, "plug not found")) {
        rep("\"" TEST_PLUG "\" is not in the plug list any more. Stopping.");
        printf("\nPress Enter to close.\n"); getchar(); ExitProcess(1);
    }
    return pr.result;
}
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
static void cooldown(const char *what) {
    ULONGLONG hit = GetTickCount64();
    snprintf(g_phase, sizeof g_phase, "cooldown");
    for (size_t i = 0; i < sizeof COOLDOWN_WAITS / sizeof *COOLDOWN_WAITS; i++) {
        out("waiting %d s, then trying one command...", COOLDOWN_WAITS[i]);
        wait_s(COOLDOWN_WAITS[i]);
        int r = command(0, 0);
        while (r == PROBE_NET) { wait_s(30); r = command(0, 0); }
        if (r == PROBE_OK) {
            rep("  after %s: Amazon accepted a command again %u s later (%u tries in between).", what,
                (unsigned)((GetTickCount64() - hit) / 1000), (unsigned)(i + 1));
            return;
        }
    }
    rep("  after %s: still refused after %u min.", what, (unsigned)((GetTickCount64() - hit) / 60000));
}
static int run_interval(double interval, int secs, const char *label) {
    snprintf(g_phase, sizeof g_phase, "%s %gs", label, interval);
    ULONGLONG start = GetTickCount64();
    int n = 0;
    while (GetTickCount64() - start < (ULONGLONG)secs * 1000) {
        ULONGLONG t = GetTickCount64();
        int r = command(interval, interval >= VERIFY_MIN_IV);
        n++;
        if (r == PROBE_THROTTLED) {
            rep("%s, one command every %g s: REFUSED at command %d, %u s after the start of this step.", label, interval, n,
                (unsigned)((GetTickCount64() - start) / 1000));
            return 1;
        }
        if (r == PROBE_NET) { wait_s(30); continue; }
        ULONGLONG used = GetTickCount64() - t;
        if (interval * 1000 > used) Sleep((DWORD)(interval * 1000 - used));
    }
    rep("%s, one command every %g s: all %d accepted over %d min.", label, interval, n, secs / 60);
    return 0;
}
static void burst(int nr) {
    snprintf(g_phase, sizeof g_phase, "burst %d", nr);
    ULONGLONG start = GetTickCount64();
    for (int n = 1; n <= BURST_MAX; n++) {
        int r = command(0, 0);
        if (r == PROBE_THROTTLED) {
            rep("Burst %d (back to back, after a %d min rest): %d accepted, refused at command %d, %.1f s after the start.",
                nr, BURST_REST_S / 60, n - 1, n, (GetTickCount64() - start) / 1000.0);
            cooldown("the burst");
            return;
        }
    }
    rep("Burst %d: all %d back-to-back commands accepted in %.1f s.", nr, BURST_MAX, (GetTickCount64() - start) / 1000.0);
}
static void restore(void) {
    if (g_orig != 0 && g_orig != 1) return;
    snprintf(g_phase, sizeof g_phase, "restore");
    int now = pc_read_plug(g_eng, TEST_PLUG);
    if (now == g_orig) { rep("" TEST_PLUG " is back the way it was (%s).", sname(g_orig)); return; }
    for (int tries = 0; tries < 6; tries++) {
        g_next_on = g_orig;
        int r = command(0, 1);
        if (r == PROBE_OK) { rep("Put " TEST_PLUG " back to %s.", sname(g_orig)); return; }
        wait_s(30);
    }
    rep("Could not put " TEST_PLUG " back to %s; please switch it yourself.", sname(g_orig));
}
static BOOL WINAPI on_ctrl(DWORD t) {
    (void)t;
    rep("Stopped early (window closed or Ctrl+C). " TEST_PLUG " may be left %s.", g_next_on ? "off" : "on");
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
    SetConsoleTitleW(L"Plug Control command rate test");
    printf("PLUG CONTROL COMMAND RATE TEST\n==============================\n"
           "Switches \"" TEST_PLUG "\" on and off, faster and faster, to find how many On/Off commands\n"
           "Amazon accepts and how long it refuses after that. Nothing else is switched.\n"
           "The plug will switch on and off during the test. At the end it is put back the way it was.\n"
           "Takes about an hour. Leave this window open; close it any time to stop.\n"
           "Results: data\\cmdtest-report.txt (summary) and data\\cmdtest.csv (every command).\n\n");
    HANDLE tray = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\PlugControlTray-7c1f");
    if (tray) {
        printf("Plug Control is running in the tray. Quit it first (right-click its icon > Quit),\n"
               "so its commands don't mix with the test. Then start this again.\n\nPress Enter to close.\n");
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
    int found = 0;
    for (int i = 0; i < g_m.nplugs; i++) if (!_stricmp(g_m.plugs[i].name, TEST_PLUG)) found = 1;
    if (g_m.phase != PH_READY || !found || !g_m.echo_used[0]) {
        printf("\nCould not start: %s.\n\nPress Enter to close.\n",
               g_m.phase != PH_READY ? "not connected to Alexa (open Plug Control and check it works, then quit it)" :
               !found ? "there is no plug called \"" TEST_PLUG "\"" : "no Echo is online to send the commands through");
        getchar();
        return 1;
    }
    g_orig = pc_read_plug(g_eng, TEST_PLUG);
    wchar_t cp[MAX_PATH * 3];
    path_join(cp, MAX_PATH * 3, g_data, L"cmdtest.csv");
    g_csv = _wfopen(cp, L"w");
    if (g_csv) fprintf(g_csv, "time_utc,phase,interval_s,seq,command,result,http,ms,checked_afterwards\n");
    SetConsoleCtrlHandler(on_ctrl, TRUE);
    rep("Connected. Commands go through %s. " TEST_PLUG " is %s at the start.", g_m.echo_used, sname(g_orig));
    if (g_orig == -2) rep("Note: Alexa says " TEST_PLUG " is not responding, so the test can't check whether it really switched.");
    g_next_on = g_orig == 1 ? 0 : 1;
    out("quiet minute first...");
    wait_s(60);

    for (size_t i = 0; i < sizeof LADDER / sizeof *LADDER; i++) {
        double iv = LADDER[i];
        if (run_interval(iv, iv == 0 ? 60 : LADDER_STEP_S, "steady")) { g_first_fail = iv; cooldown("that refusal"); break; }
        g_best_ok = iv;
    }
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
    for (int b = 1; b <= 2; b++) {
        out("resting %d min before burst test %d...", BURST_REST_S / 60, b);
        wait_s(BURST_REST_S);
        burst(b);
    }
    out("resting 1 min, then putting " TEST_PLUG " back...");
    wait_s(60);
    restore();
    sb_adds(&g_rep, "\r\nSUMMARY\r\n");
    if (g_first_fail < 0) sb_addf(&g_rep, "Amazon never refused a steady rate of commands, down to back-to-back.\r\n");
    else sb_addf(&g_rep, "Fastest steady rate that held: one command every %g s. Refused at: one every %g s.\r\n", g_best_ok, g_first_fail);
    sb_adds(&g_rep, "The burst lines above show how many quick commands in a row are allowed after a rest,\r\n"
                    "and the cooldown lines how long Amazon keeps refusing after that.\r\n");
    save_report();
    out("DONE. Summary saved to data\\cmdtest-report.txt");
    printf("\n%s\nPress Enter to close.\n", sb_str(&g_rep));
    if (g_csv) fclose(g_csv);
    getchar();
    return 0;
}
