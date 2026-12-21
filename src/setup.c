/* Plug Control setup: installs the tray app for the current Windows user (no administrator rights).
   - closes a running Plug Control (old portable copy or an earlier installed one)
   - copies PlugControl.exe and README.txt to %LOCALAPPDATA%\Programs\Plug Control
   - moves the sign-in and settings over from an old portable copy, if there is one
   - Start menu shortcut, optional desktop shortcut, entry in Settings > Apps > Installed apps
   - optional "Start with Windows" */
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <shlobj.h>
#include <stdio.h>
#include <string.h>
#include "pc_install.h"
#include "pc_version.h"

#define VERSION_W PC_VERSION_W
#define RES_EXE 101
#define RES_README 102
enum { IDC_GO = 100, IDC_CANCEL_, IDC_STARTUP, IDC_DESKTOP, IDC_OPEN, IDC_REMOVEOLD };

static HINSTANCE g_inst;
static HWND g_win;
static HFONT g_font, g_big;
static int g_dpi = 96, g_update;
static wchar_t g_dir[MAX_PATH], g_exe[MAX_PATH], g_old_dir[MAX_PATH];   /* g_old_dir: an old portable copy, "" if none */

static int D(int v) { return MulDiv(v, g_dpi, 96); }
static int file_exists(const wchar_t *p) { DWORD a = GetFileAttributesW(p); return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY); }
static void join(wchar_t *out, size_t cap, const wchar_t *a, const wchar_t *b) { _snwprintf(out, cap, L"%ls\\%ls", a, b); out[cap - 1] = 0; }

/* an old portable copy: where a running Plug Control or the "Start with Windows" entry points, if that isn't the install folder */
static void find_old_copy(void) {
    wchar_t cand[MAX_PATH * 3] = L"";
    g_old_dir[0] = 0;
    HWND w = FindWindowW(PCI_POPUP_CLASS, NULL);
    if (w) {
        DWORD pid = 0, n = MAX_PATH * 3;
        GetWindowThreadProcessId(w, &pid);
        HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (ph) {
            if (QueryFullProcessImageNameW(ph, 0, cand, &n)) { wchar_t *sl = wcsrchr(cand, L'\\'); if (sl) *sl = 0; else cand[0] = 0; }
            else cand[0] = 0;
            CloseHandle(ph);
        }
    }
    if (!cand[0]) pci_run_entry_dir(cand, MAX_PATH * 3);
    if (!cand[0] || wcslen(cand) >= MAX_PATH || !_wcsicmp(cand, g_dir)) return;
    wchar_t p[MAX_PATH * 2];
    join(p, MAX_PATH * 2, cand, PCI_EXE);
    if (file_exists(p)) wcscpy(g_old_dir, cand);
}

static int write_resource(int id, const wchar_t *path) {
    HRSRC r = FindResourceW(g_inst, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
    HGLOBAL g = r ? LoadResource(g_inst, r) : NULL;
    const void *data = g ? LockResource(g) : NULL;
    DWORD n = r ? SizeofResource(g_inst, r) : 0;
    if (!data || !n) return 0;
    wchar_t tmp[MAX_PATH + 8];
    _snwprintf(tmp, MAX_PATH + 8, L"%ls.new", path);
    tmp[MAX_PATH + 7] = 0;
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD put = 0;
    BOOL ok = WriteFile(h, data, n, &put, NULL) && put == n && FlushFileBuffers(h);
    CloseHandle(h);
    for (int t = 0; ok && t < 20; t++) {                     /* the old exe may take a moment to let go */
        if (MoveFileExW(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 1;
        Sleep(250);
    }
    DeleteFileW(tmp);
    return 0;
}
static void set_str(HKEY k, const wchar_t *name, const wchar_t *v) { RegSetValueExW(k, name, 0, REG_SZ, (const BYTE *)v, (DWORD)((wcslen(v) + 1) * sizeof(wchar_t))); }
static void set_dw(HKEY k, const wchar_t *name, DWORD v) { RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE *)&v, sizeof v); }

/* moves the old copy's sign-in and settings, unless this PC's installed copy already has its own */
static void migrate_data(int remove_old) {
    if (!g_old_dir[0]) return;
    wchar_t olddata[MAX_PATH * 2], newdata[MAX_PATH * 2];
    join(olddata, MAX_PATH * 2, g_old_dir, L"data");
    if (!pci_data_dir(newdata, MAX_PATH * 2)) return;
    SHCreateDirectoryExW(NULL, newdata, NULL);
    static const wchar_t *keep[] = { L"login.json", L"settings.json" };
    for (size_t i = 0; i < sizeof keep / sizeof *keep; i++) {
        wchar_t a[MAX_PATH * 3], b[MAX_PATH * 3];
        join(a, MAX_PATH * 3, olddata, keep[i]);
        join(b, MAX_PATH * 3, newdata, keep[i]);
        if (file_exists(a) && !file_exists(b)) CopyFileW(a, b, TRUE);
    }
    if (!remove_old) return;
    static const wchar_t *old_files[] = { L"login.json", L"settings.json", L"debug.log", L"login.json.tmp", L"settings.json.tmp" };
    for (size_t i = 0; i < sizeof old_files / sizeof *old_files; i++) { wchar_t a[MAX_PATH * 3]; join(a, MAX_PATH * 3, olddata, old_files[i]); DeleteFileW(a); }
    RemoveDirectoryW(olddata);
    wchar_t a[MAX_PATH * 3];
    join(a, MAX_PATH * 3, g_old_dir, PCI_EXE); DeleteFileW(a);
    join(a, MAX_PATH * 3, g_old_dir, L"README.txt"); DeleteFileW(a);
    join(a, MAX_PATH * 3, g_old_dir, L"PlugControl-error.txt"); DeleteFileW(a);
    RemoveDirectoryW(g_old_dir);                              /* only if nothing else is in it */
}

static const wchar_t *install(int startup, int desktop, int remove_old) {
    pci_close_running(NULL, 0);
    if (SHCreateDirectoryExW(NULL, g_dir, NULL) != ERROR_SUCCESS && GetFileAttributesW(g_dir) == INVALID_FILE_ATTRIBUTES)
        return L"Couldn't create the program folder.";
    if (!write_resource(RES_EXE, g_exe)) return L"Couldn't copy PlugControl.exe. If Plug Control is still running, quit it from its tray icon and try again.";
    wchar_t p[MAX_PATH * 2];
    join(p, MAX_PATH * 2, g_dir, L"README.txt");
    write_resource(RES_README, p);
    migrate_data(remove_old);
    if (pci_start_menu_lnk(p, MAX_PATH * 2)) pci_make_link(p, g_exe, NULL, g_dir, L"Switch your Alexa smart plugs from the tray");
    if (pci_desktop_lnk(p, MAX_PATH * 2)) {
        if (desktop) pci_make_link(p, g_exe, NULL, g_dir, L"Switch your Alexa smart plugs from the tray");
        else if (g_update) DeleteFileW(p);
    }
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, PCI_UNINST_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) == ERROR_SUCCESS) {
        wchar_t v[MAX_PATH + 40];
        set_str(k, L"DisplayName", PCI_APP_NAME);
        set_str(k, L"DisplayVersion", VERSION_W);
        _snwprintf(v, MAX_PATH + 40, L"%ls,0", g_exe); v[MAX_PATH + 39] = 0;
        set_str(k, L"DisplayIcon", v);
        set_str(k, L"InstallLocation", g_dir);
        _snwprintf(v, MAX_PATH + 40, L"\"%ls\" --uninstall", g_exe); v[MAX_PATH + 39] = 0;
        set_str(k, L"UninstallString", v);
        SYSTEMTIME st; GetLocalTime(&st);
        _snwprintf(v, 40, L"%04u%02u%02u", st.wYear, st.wMonth, st.wDay);
        set_str(k, L"InstallDate", v);
        set_dw(k, L"NoModify", 1);
        set_dw(k, L"NoRepair", 1);
        HRSRC r = FindResourceW(g_inst, MAKEINTRESOURCEW(RES_EXE), (LPCWSTR)RT_RCDATA);
        set_dw(k, L"EstimatedSize", r ? (SizeofResource(g_inst, r) + 1023) / 1024 + 8 : 300);
        RegCloseKey(k);
    }
    if (RegOpenKeyExW(HKEY_CURRENT_USER, PCI_RUN_KEY, 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {   /* replaces an old copy's entry */
        if (startup) {
            wchar_t v[MAX_PATH + 20];
            _snwprintf(v, MAX_PATH + 20, L"\"%ls\" --startup", g_exe); v[MAX_PATH + 19] = 0;
            set_str(k, PCI_RUN_VALUE, v);
        } else RegDeleteValueW(k, PCI_RUN_VALUE);
        RegCloseKey(k);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return NULL;
}

static void launch(const wchar_t *args) {   /* starts the installed Plug Control */
    STARTUPINFOW si; PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si); si.cb = sizeof si;
    wchar_t cmd[MAX_PATH + 64];
    _snwprintf(cmd, MAX_PATH + 64, L"\"%ls\"%ls%ls", g_exe, args && *args ? L" " : L"", args ? args : L""); cmd[MAX_PATH + 63] = 0;
    if (CreateProcessW(g_exe, cmd, NULL, NULL, FALSE, 0, NULL, g_dir, &si, &pi)) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
}
static HWND add(const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id, HFONT f) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | WS_VISIBLE | style, D(x), D(y), D(w), D(h), g_win, (HMENU)(INT_PTR)id, g_inst, NULL);
    if (c) SendMessageW(c, WM_SETFONT, (WPARAM)f, FALSE);
    return c;
}
static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND:
        if (LOWORD(wp) == IDC_GO || LOWORD(wp) == IDOK) {
            int startup = IsDlgButtonChecked(h, IDC_STARTUP) == BST_CHECKED, desktop = IsDlgButtonChecked(h, IDC_DESKTOP) == BST_CHECKED;
            int open = IsDlgButtonChecked(h, IDC_OPEN) == BST_CHECKED, remove_old = IsDlgButtonChecked(h, IDC_REMOVEOLD) == BST_CHECKED;
            EnableWindow(GetDlgItem(h, IDC_GO), FALSE);
            EnableWindow(GetDlgItem(h, IDC_CANCEL_), FALSE);
            SetCursor(LoadCursorW(NULL, IDC_WAIT));
            const wchar_t *err = install(startup, desktop, remove_old);
            if (err) {
                MessageBoxW(h, err, L"Plug Control setup", MB_OK | MB_ICONERROR);
                EnableWindow(GetDlgItem(h, IDC_GO), TRUE);
                EnableWindow(GetDlgItem(h, IDC_CANCEL_), TRUE);
                return 0;
            }
            if (open) launch(NULL);
            MessageBoxW(h, g_update ? L"Plug Control is updated." :
                        L"Plug Control is installed.\n\nIt runs from the tray next to the clock, and you can start it from the Start menu. "
                        L"To remove it later: Settings > Apps > Installed apps > Plug Control > Uninstall.",
                        L"Plug Control setup", MB_OK | MB_ICONINFORMATION);
            DestroyWindow(h);
        } else if (LOWORD(wp) == IDC_CANCEL_ || LOWORD(wp) == IDCANCEL) DestroyWindow(h);
        return 0;
    case WM_CTLCOLORSTATIC: case WM_CTLCOLORBTN:
        SetBkColor((HDC)wp, GetSysColor(COLOR_WINDOW));
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdline, int show) {
    (void)prev; (void)show;
    g_inst = inst;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    INITCOMMONCONTROLSEX icc; icc.dwSize = sizeof icc; icc.dwICC = ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);
    if (!pci_install_dir(g_dir, MAX_PATH) || wcslen(g_dir) + 20 >= MAX_PATH) {
        MessageBoxW(NULL, L"Couldn't find your user's program folder.", L"Plug Control setup", MB_OK | MB_ICONERROR);
        return 1;
    }
    join(g_exe, MAX_PATH, g_dir, PCI_EXE);
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, PCI_UNINST_KEY, 0, KEY_READ, &k) == ERROR_SUCCESS) { g_update = file_exists(g_exe); RegCloseKey(k); }
    find_old_copy();
    int startup_now = 0;
    {   wchar_t v[MAX_PATH * 3]; DWORD sz = sizeof v;
        startup_now = RegGetValueW(HKEY_CURRENT_USER, PCI_RUN_KEY, PCI_RUN_VALUE, RRF_RT_REG_SZ, NULL, v, &sz) == ERROR_SUCCESS; }
    wchar_t desk[MAX_PATH * 2];
    int desktop_now = pci_desktop_lnk(desk, MAX_PATH * 2) && file_exists(desk);
    if (cmdline && wcsstr(cmdline, L"/update")) {   /* started by Plug Control's automatic update: no window, keep every choice */
        const wchar_t *err = install(startup_now, desktop_now, 0);
        launch(err ? L"--startup --update-failed" : L"--startup --updated");
        CoUninitialize();
        return err ? 1 : 0;
    }

    POINT cp; GetCursorPos(&cp);
    HMONITOR mon = MonitorFromPoint(cp, MONITOR_DEFAULTTOPRIMARY);
    {   typedef HRESULT(WINAPI * GDFM)(HMONITOR, int, UINT *, UINT *);
        HMODULE sh = LoadLibraryW(L"shcore.dll");
        GDFM f = sh ? (GDFM)(void (*)(void))GetProcAddress(sh, "GetDpiForMonitor") : NULL;
        UINT dx = 96, dy = 96;
        if (f && f(mon, 0, &dx, &dy) == S_OK && dx) g_dpi = (int)dx; }
    g_font = CreateFontW(-D(14), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_big = CreateFontW(-D(20), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

    WNDCLASSEXW wc; memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc; wc.lpfnWndProc = proc; wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1)); wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW); wc.lpszClassName = L"PlugControlSetup";
    if (!RegisterClassExW(&wc)) return 1;
    int W = 480, H = g_old_dir[0] ? 330 : 280;
    RECT wr = { 0, 0, D(W), D(H) };
    AdjustWindowRectEx(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU, FALSE, 0);
    MONITORINFO mi; mi.cbSize = sizeof mi; GetMonitorInfoW(mon, &mi);
    int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    g_win = CreateWindowExW(0, wc.lpszClassName, g_update ? L"Update Plug Control" : L"Install Plug Control", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                            (mi.rcWork.left + mi.rcWork.right - ww) / 2, (mi.rcWork.top + mi.rcWork.bottom - wh) / 2, ww, wh, NULL, NULL, inst, NULL);
    if (!g_win) return 1;
    add(L"STATIC", g_update ? L"Update Plug Control to " VERSION_W : L"Install Plug Control " VERSION_W, SS_LEFT, 24, 18, W - 48, 28, -1, g_big);
    wchar_t info[MAX_PATH + 300];
    _snwprintf(info, MAX_PATH + 300, L"Switch your Alexa smart plugs from the tray. It's installed for your Windows user only, "
               L"so no administrator permission is needed.\n\nFolder: %ls", g_dir);
    info[MAX_PATH + 299] = 0;
    add(L"STATIC", info, SS_LEFT | SS_NOPREFIX, 24, 54, W - 48, 76, -1, g_font);
    int y = 138;
    HWND c = add(L"BUTTON", L"Start Plug Control when Windows starts", BS_AUTOCHECKBOX | WS_TABSTOP, 24, y, W - 48, 22, IDC_STARTUP, g_font);
    SendMessageW(c, BM_SETCHECK, (g_update || g_old_dir[0]) ? (startup_now ? BST_CHECKED : BST_UNCHECKED) : BST_CHECKED, 0);
    c = add(L"BUTTON", L"Put a shortcut on the desktop", BS_AUTOCHECKBOX | WS_TABSTOP, 24, y + 26, W - 48, 22, IDC_DESKTOP, g_font);
    SendMessageW(c, BM_SETCHECK, desktop_now ? BST_CHECKED : BST_UNCHECKED, 0);
    c = add(L"BUTTON", L"Open Plug Control when done", BS_AUTOCHECKBOX | WS_TABSTOP, 24, y + 52, W - 48, 22, IDC_OPEN, g_font);
    SendMessageW(c, BM_SETCHECK, BST_CHECKED, 0);
    if (g_old_dir[0]) {
        wchar_t t[MAX_PATH + 200];
        _snwprintf(t, MAX_PATH + 200, L"Remove the old copy in %ls (your sign-in and settings move over)", g_old_dir);
        t[MAX_PATH + 199] = 0;
        c = add(L"BUTTON", t, BS_AUTOCHECKBOX | BS_MULTILINE | WS_TABSTOP, 24, y + 80, W - 48, 44, IDC_REMOVEOLD, g_font);
        SendMessageW(c, BM_SETCHECK, BST_CHECKED, 0);
    }
    add(L"BUTTON", g_update ? L"Update" : L"Install", BS_DEFPUSHBUTTON | WS_TABSTOP, W - 24 - 200 - 10, H - 46, 100, 30, IDC_GO, g_font);
    add(L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, W - 24 - 100, H - 46, 100, 30, IDC_CANCEL_, g_font);
    ShowWindow(g_win, SW_SHOW);
    SetFocus(GetDlgItem(g_win, IDC_GO));
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if (IsDialogMessageW(g_win, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}
