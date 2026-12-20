/* Plug Control - where the installed app lives, shared by the app (uninstall) and setup.exe.
   Installed for the current Windows user only: nothing needs administrator rights. */
#ifndef PC_INSTALL_H
#define PC_INSTALL_H
#include <windows.h>
#include <shlobj.h>
#include <wchar.h>

#define PCI_APP_NAME     L"Plug Control"
#define PCI_EXE          L"PlugControl.exe"
#define PCI_DIR          L"Programs\\Plug Control"      /* under %LOCALAPPDATA% */
#define PCI_DATA         L"Plug Control"                 /* under %LOCALAPPDATA% */
#define PCI_LNK          L"Plug Control.lnk"
#define PCI_UNINST_KEY   L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\PlugControl"
#define PCI_RUN_KEY      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run"
#define PCI_RUN_VALUE    L"PlugControl"
#define PCI_POPUP_CLASS  L"PlugControlPopup"
#define PCI_ID_QUIT      106                             /* the tray app's Quit menu command (same in every version) */

/* a known folder (FOLDERID_*) joined with sub; 0 on failure */
static inline int pci_folder(REFKNOWNFOLDERID id, const wchar_t *sub, wchar_t *out, size_t cap) {
    PWSTR base = NULL;
    if (SHGetKnownFolderPath(id, KF_FLAG_CREATE, NULL, &base) != S_OK || !base) { if (base) CoTaskMemFree(base); return 0; }
    int n = sub && *sub ? _snwprintf(out, cap, L"%ls\\%ls", base, sub) : _snwprintf(out, cap, L"%ls", base);
    CoTaskMemFree(base);
    if (n < 0 || (size_t)n >= cap) return 0;
    out[cap - 1] = 0;
    return 1;
}
static inline int pci_install_dir(wchar_t *out, size_t cap) { return pci_folder(&FOLDERID_LocalAppData, PCI_DIR, out, cap); }
static inline int pci_data_dir(wchar_t *out, size_t cap) { return pci_folder(&FOLDERID_LocalAppData, PCI_DATA, out, cap); }
static inline int pci_start_menu_lnk(wchar_t *out, size_t cap) { return pci_folder(&FOLDERID_Programs, PCI_LNK, out, cap); }
static inline int pci_desktop_lnk(wchar_t *out, size_t cap) { return pci_folder(&FOLDERID_Desktop, PCI_LNK, out, cap); }

/* Ask a running Plug Control (any version, installed or not) to quit, and wait for it. path gets its exe path if known. */
static inline void pci_close_running(wchar_t *path, size_t cap) {
    if (path && cap) path[0] = 0;
    for (int round = 0; round < 3; round++) {
        HWND w = FindWindowW(PCI_POPUP_CLASS, NULL);
        if (!w) return;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        HANDLE ph = pid ? OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
        if (ph && path && cap) { DWORD n = (DWORD)cap; if (!QueryFullProcessImageNameW(ph, 0, path, &n)) path[0] = 0; }
        PostMessageW(w, WM_COMMAND, PCI_ID_QUIT, 0);
        if (ph) { WaitForSingleObject(ph, 8000); CloseHandle(ph); }
        else Sleep(1500);
    }
}

/* the folder of the exe named in the "Start with Windows" entry, if there is one */
static inline int pci_run_entry_dir(wchar_t *out, size_t cap) {
    wchar_t v[MAX_PATH * 3];
    DWORD sz = sizeof v;
    if (RegGetValueW(HKEY_CURRENT_USER, PCI_RUN_KEY, PCI_RUN_VALUE, RRF_RT_REG_SZ, NULL, v, &sz) != ERROR_SUCCESS) return 0;
    const wchar_t *p = v;
    wchar_t exe[MAX_PATH * 3];
    if (*p == L'"') { p++; const wchar_t *q = wcschr(p, L'"'); if (!q) return 0; size_t n = (size_t)(q - p); if (n >= MAX_PATH * 3) return 0; wmemcpy(exe, p, n); exe[n] = 0; }
    else { wcsncpy(exe, p, MAX_PATH * 3 - 1); exe[MAX_PATH * 3 - 1] = 0; wchar_t *sp = wcsstr(exe, L" --"); if (sp) *sp = 0; }
    wchar_t *sl = wcsrchr(exe, L'\\');
    if (!sl) return 0;
    *sl = 0;
    if (wcslen(exe) + 1 > cap) return 0;
    wcscpy(out, exe);
    return 1;
}

/* create a shortcut to target (with optional arguments) */
static inline int pci_make_link(const wchar_t *lnk, const wchar_t *target, const wchar_t *args, const wchar_t *workdir, const wchar_t *desc) {
    IShellLinkW *sl = NULL;
    IPersistFile *pf = NULL;
    int ok = 0;
    if (CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl) != S_OK) return 0;
    sl->lpVtbl->SetPath(sl, target);
    if (args) sl->lpVtbl->SetArguments(sl, args);
    if (workdir) sl->lpVtbl->SetWorkingDirectory(sl, workdir);
    if (desc) sl->lpVtbl->SetDescription(sl, desc);
    sl->lpVtbl->SetIconLocation(sl, target, 0);
    if (sl->lpVtbl->QueryInterface(sl, &IID_IPersistFile, (void **)&pf) == S_OK) {
        ok = pf->lpVtbl->Save(pf, lnk, TRUE) == S_OK;
        pf->lpVtbl->Release(pf);
    }
    sl->lpVtbl->Release(sl);
    return ok;
}
#endif
