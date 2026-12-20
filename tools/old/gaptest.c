/* Plug Control gap test: how close together can two On/Off commands be, and how well does
   "retry once after 5 s, then check it really switched" work at a normal pace?
   Switches only the Exhaust plug. Uses the tray app's own Windows code and the On/Off buttons' command. */
#define PC_PLATFORM_ONLY
#include "pc_win.c"
#include <stdarg.h>

#define TEST_PLUG   "Exhaust"
#define MAIN_ECHO   "AE Trophy Alexa"
#define OTHER_ECHO  "Robert's Echo Dot"
#define REST_S      30
#define ROUNDS      4
#define PACE_S      10
#define PACE_MIN    5
static const double GAPS[] = { 4, 3, 2, 1.5, 1, 0.5 };
#define NGAPS ((int)(sizeof GAPS / sizeof *GAPS))

static FILE *g_csv;
static sbuf g_rep;
static ULONGLONG g_t0;
static int g_total, g_refused;
static char g_phase[64];
static const char *g_echo = MAIN_ECHO;
static int g_orig = -1;
/* results per gap: pairs where the first command went through, second accepted, end state right */
static int g_pairs[NGAPS], g_second_ok[NGAPS], g_end_ok[NGAPS];
static int o_pairs[NGAPS], o_second_ok[NGAPS];

static void out(const char *fmt, ...) {
    char b[600];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    SYSTEMTIME st; GetLocalTime(&st);
    printf("%02u:%02u:%02u  %s\n", st.wHour, st.wMinute, st.wSecond, b);
    fflush(stdout);
}
static void save_report(void) {
    wchar_t p[MAX_PATH * 3];
    path_join(p, MAX_PATH * 3, g_data, L"gaptest-report.txt");
    sbuf all; sb_init(&all);
    sb_adds(&all, "PLUG CONTROL GAP TEST (On/Off commands to \"" TEST_PLUG "\" only)\r\n\r\n");
    sb_addf(&all, "Commands: %d   refused: %d   running time: %u min\r\n\r\n", g_total, g_refused, (unsigned)((GetTickCount64() - g_t0) / 60000));
    sb_adds(&all, sb_str(&g_rep));
    HANDLE h = CreateFileW(p, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) { DWORD w; WriteFile(h, all.data, (DWORD)all.len, &w, NULL); CloseHandle(h); }
    sb_free(&all);
}
static void rep(const char *fmt, ...) {
    char b[700];
    va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    sb_addf(&g_rep, "%s\r\n", b);
    out("** %s", b);
    save_report();
}
static void wait_s(double s) {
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
static const char *sname(int v) { return v == 1 ? "on" : v == 0 ? "off" : v == -2 ? "not responding" : "unknown"; }
static int read_plug(void) { return pc_read_plug(g_eng, TEST_PLUG); }

/* one command; returns PROBE_* and logs it */
static int cmd(int on, const char *note) {
    pc_probe pr;
    ULONGLONG t = GetTickCount64();
    pc_probe_command_via(g_eng, TEST_PLUG, on, g_echo, &pr);
    unsigned ms = (unsigned)(GetTickCount64() - t);
    g_total++;
    if (pr.result == PROBE_THROTTLED) g_refused++;
    const char *res = pr.result == PROBE_OK ? "accepted" : pr.result == PROBE_THROTTLED ? "REFUSED" : pr.result == PROBE_NET ? "no-connection" :
                      pr.result == PROBE_AUTH ? "SIGN-IN" : "error";
    SYSTEMTIME st; GetSystemTime(&st);
    if (g_csv) {
        fprintf(g_csv, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ,%s,\"%s\",%s,%s,%d,%u,\"%s\"\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                st.wSecond, st.wMilliseconds, g_phase, g_echo, on ? "on" : "off", res, pr.http, ms, note);
        fflush(g_csv);
    }
    out("%-22s turn %-3s %-9s HTTP %3d %4u ms  %s", g_phase, on ? "on" : "off", res, pr.http, ms, note);
    if (pr.result == PROBE_AUTH) { rep("Amazon no longer accepts the sign-in. Stopping."); printf("\nPress Enter to close.\n"); getchar(); ExitProcess(1); }
    if (pr.result == PROBE_BAD && pr.detail[0]) { rep("Could not send (%s). Stopping.", pr.detail); printf("\nPress Enter to close.\n"); getchar(); ExitProcess(1); }
    return pr.result;
}
static void note_row(const char *what, const char *detail) {
    SYSTEMTIME st; GetSystemTime(&st);
    if (g_csv) { fprintf(g_csv, "%04u-%02u-%02uT%02u:%02u:%02u.%03uZ,%s,\"%s\",%s,,,,\"%s\"\n", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                         st.wSecond, st.wMilliseconds, g_phase, g_echo, what, detail); fflush(g_csv); }
}

/* two commands `gap` seconds apart (from the first one's answer to the second one's start) */
static void pair(int gi, int *pairs, int *second_ok, int *end_ok) {
    double gap = GAPS[gi];
    int cur = read_plug();
    if (cur != 0 && cur != 1) cur = 0;
    int first = !cur, second = cur;
    int r1 = cmd(first, "pair: first");
    if (r1 == PROBE_NET) { wait_s(REST_S); return; }
    if (r1 != PROBE_OK) { note_row("pair", "first command refused: pair not counted"); return; }
    Sleep((DWORD)(gap * 1000));
    int r2 = cmd(second, "pair: second");
    Sleep(3000);
    int end = read_plug();
    int expect = r2 == PROBE_OK ? second : first;
    pairs[gi]++;
    if (r2 == PROBE_OK) second_ok[gi]++;
    if (end_ok && end == expect) end_ok[gi]++;
    char d[120];
    snprintf(d, sizeof d, "gap %.1f s: second %s; Exhaust ended %s, expected %s", gap, r2 == PROBE_OK ? "accepted" : "refused", sname(end), sname(expect));
    note_row("pair result", d);
    out("   -> %s", d);
}

int wmain(void) {
    SetConsoleOutputCP(CP_UTF8);
    SetConsoleTitleW(L"Plug Control gap test");
    {
        HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode;
        if (GetConsoleMode(in, &mode)) SetConsoleMode(in, (mode & ~(DWORD)ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS);
    }
    printf("PLUG CONTROL GAP TEST\n=====================\n"
           "Finds how close together two On/Off commands can be, and tests 'retry once, then check'\n"
           "at a normal pace. Switches only \"" TEST_PLUG "\" (it will go on and off). About 25 minutes.\n"
           "Commands go through " MAIN_ECHO " (and a few through " OTHER_ECHO " for comparison).\n"
           "Results: data\\gaptest-report.txt and data\\gaptest.csv. Close the window any time to stop.\n\n");
    if (OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\PlugControlTray-7c1f")) {
        printf("Plug Control is running in the tray. Quit it first (right-click its icon > Quit), then start this again.\n\nPress Enter to close.\n");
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
    int found = 0, main_online = 0, other_online = 0;
    for (int i = 0; i < g_m.nplugs; i++) if (!_stricmp(g_m.plugs[i].name, TEST_PLUG)) found = 1;
    for (int i = 0; i < g_m.nechos; i++) {
        if (!_stricmp(g_m.echos[i].name, MAIN_ECHO) && g_m.echos[i].online) main_online = 1;
        if (!_stricmp(g_m.echos[i].name, OTHER_ECHO) && g_m.echos[i].online) other_online = 1;
    }
    if (g_m.phase != PH_READY || !found || !main_online) {
        printf("\nCould not start: %s.\n\nPress Enter to close.\n",
               g_m.phase != PH_READY ? "not connected to Alexa (open Plug Control, check it works, then quit it)" :
               !found ? "there is no plug called \"" TEST_PLUG "\"" : MAIN_ECHO " is not online");
        getchar();
        return 1;
    }
    g_orig = read_plug();
    wchar_t cp[MAX_PATH * 3];
    path_join(cp, MAX_PATH * 3, g_data, L"gaptest.csv");
    g_csv = _wfopen(cp, L"w");
    if (g_csv) fprintf(g_csv, "time_utc,phase,echo,command,result,http,ms,note\n");
    rep("Connected. " TEST_PLUG " is %s at the start.%s", sname(g_orig), other_online ? "" : " " OTHER_ECHO " is offline, so the comparison part is skipped.");
    out("short quiet pause first...");
    wait_s(30);

    /* 1. pairs at different gaps, mixed in rounds */
    for (int round = 1; round <= ROUNDS; round++) {
        for (int gi = 0; gi < NGAPS; gi++) {
            snprintf(g_phase, sizeof g_phase, "round %d gap %.1fs", round, GAPS[gi]);
            pair(gi, g_pairs, g_second_ok, g_end_ok);
            wait_s(REST_S);
        }
    }
    sb_adds(&g_rep, "\r\n1. TWO COMMANDS IN A ROW (through " MAIN_ECHO ", 30 s rest between pairs)\r\n");
    sb_adds(&g_rep, "   gap after the first   second command accepted   Exhaust ended as expected\r\n");
    for (int gi = 0; gi < NGAPS; gi++)
        sb_addf(&g_rep, "   %4.1f s                %d of %d                    %d of %d\r\n", GAPS[gi], g_second_ok[gi], g_pairs[gi], g_end_ok[gi], g_pairs[gi]);
    save_report();

    /* 2. a normal pace with the policy the app would use */
    snprintf(g_phase, sizeof g_phase, "pace %ds", PACE_S);
    int sends = 0, first_ok = 0, retried = 0, retry_ok = 0, verified = 0, resent = 0, final_ok = 0;
    ULONGLONG start = GetTickCount64();
    while (GetTickCount64() - start < (ULONGLONG)PACE_MIN * 60000) {
        ULONGLONG t = GetTickCount64();
        int cur = read_plug();
        if (cur != 0 && cur != 1) cur = 0;
        int want = !cur;
        sends++;
        int r = cmd(want, "pace");
        if (r == PROBE_OK) first_ok++;
        else if (r == PROBE_THROTTLED) {
            retried++;
            Sleep(5000);
            r = cmd(want, "pace: retry after 5 s");
            if (r == PROBE_OK) retry_ok++;
        }
        if (r == PROBE_OK) {
            Sleep(3000);
            int s = read_plug();
            if (s == want) { verified++; final_ok++; }
            else {                                   /* accepted but didn't switch: send once more */
                resent++;
                note_row("check", "accepted but did not switch; sending again");
                if (cmd(want, "pace: sent again after check") == PROBE_OK) { Sleep(3000); if (read_plug() == want) final_ok++; }
            }
        }
        ULONGLONG used = GetTickCount64() - t;
        if (used < PACE_S * 1000) Sleep((DWORD)(PACE_S * 1000 - used));
    }
    sb_addf(&g_rep, "\r\n2. ONE COMMAND EVERY %d s FOR %d MIN, RETRYING ONCE AFTER 5 s, THEN CHECKING\r\n", PACE_S, PACE_MIN);
    sb_addf(&g_rep, "   commands: %d   accepted first time: %d   refused then retried: %d (retry accepted: %d)\r\n", sends, first_ok, retried, retry_ok);
    sb_addf(&g_rep, "   switched on the first check: %d   accepted but didn't switch, sent again: %d\r\n", verified, resent);
    sb_addf(&g_rep, "   ended in the right state: %d of %d\r\n", final_ok, sends);
    save_report();

    /* 3. a few pairs through the other Echo */
    if (other_online) {
        wait_s(REST_S);
        g_echo = OTHER_ECHO;
        for (int round = 1; round <= 2; round++) {
            for (int gi = 2; gi <= 4; gi += 2) {            /* gaps 2 s and 1 s */
                snprintf(g_phase, sizeof g_phase, "other echo gap %.1fs", GAPS[gi]);
                pair(gi, o_pairs, o_second_ok, NULL);
                wait_s(REST_S);
            }
        }
        sb_adds(&g_rep, "\r\n3. SAME TEST THROUGH " OTHER_ECHO "\r\n");
        for (int gi = 2; gi <= 4; gi += 2)
            sb_addf(&g_rep, "   gap %.1f s: second command accepted %d of %d   (" MAIN_ECHO ": %d of %d)\r\n", GAPS[gi], o_second_ok[gi], o_pairs[gi], g_second_ok[gi], g_pairs[gi]);
        g_echo = MAIN_ECHO;
        save_report();
    }

    /* put it back */
    snprintf(g_phase, sizeof g_phase, "restore");
    if (g_orig == 0 || g_orig == 1) {
        for (int tries = 0; tries < 4 && read_plug() != g_orig; tries++) {
            if (cmd(g_orig, "restore") != PROBE_OK) Sleep(5000); else Sleep(3000);
        }
        sb_addf(&g_rep, "\r\n" TEST_PLUG " %s %s at the end.\r\n", read_plug() == g_orig ? "is back to" : "could NOT be put back to", sname(g_orig));
    }
    save_report();
    out("DONE. Results saved to data\\gaptest-report.txt");
    printf("\n%s\nPress Enter to close.\n", sb_str(&g_rep));
    if (g_csv) fclose(g_csv);
    getchar();
    return 0;
}
