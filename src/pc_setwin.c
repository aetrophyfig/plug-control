/* Plug Control - the Settings window (right-click the tray icon > Settings...).
   Included by pc_win.c, so it shares its statics. Works on a copy of the settings; OK / Apply hand it to the engine. */

#define SET_CLASS L"PlugControlSettings"
#define SW_W 540
#define SW_H 500
enum {
    SC_TAB = 1000, SC_OK, SC_CANCEL, SC_APPLY,
    /* General */
    SC_STARTUP = 1100, SC_ECHO, SC_THEME, SC_TOASTS, SC_TOASTLEN, SC_SOUND, SC_SHOWNP,
    /* Plugs */
    SC_PLIST = 1200, SC_PALEXA, SC_PLABEL, SC_PSHOW, SC_PDOT, SC_PAUTO, SC_PAUTOMIN, SC_PAT, SC_PATTIME,
    /* Echos */
    SC_ELIST = 1300, SC_EALEXA, SC_ELABEL, SC_ESLIDER, SC_LINKED,
    /* Keypad */
    SC_HK0 = 1400, SC_HKPLUG0 = 1420, SC_KNOBECHO = 1440, SC_STEP, SC_STEPUD, SC_UNMUTE, SC_UNMUTEUD, SC_KEYRESET,
    /* Advanced */
    SC_POLL = 1500, SC_POLLUD, SC_GAP, SC_LOG, SC_OPENDATA
};
enum { PG_GENERAL, PG_PLUGS, PG_ECHOS, PG_KEYPAD, PG_ADVANCED, PG_N };
static HWND g_sw_ctl[PG_N][64];
static int g_sw_nctl[PG_N];
static int g_sw_page, g_sdpi = 96, g_sw_psel = -1, g_sw_esel = -1, g_sw_loading;
static HFONT g_sw_font, g_sw_bold;
static HBRUSH g_sw_bg;
static pc_settings g_ws;              /* the copy being edited */
static const int AUTO_MINS[] = { 15, 30, 45, 60, 90, 120, 180, 240, 360, 480, 720 };
static const int GAP_MS[] = { 1500, 2000, 2500, 3000, 4000, 5000 };

static int D(int v) { return MulDiv(v, g_sdpi, 96); }
#define WIDEN2_(x) L##x
#define WIDEN_(x) WIDEN2_(x)
#define WIDEN_DEFAULT_ECHO WIDEN_(PC_DEFAULT_ECHO)
static int ci_cmp8(const char *a, const char *b) { return _stricmp(a, b); }
static int GetDpiForSystem_(void) {
    typedef UINT(WINAPI * GDFS)(void);
    static GDFS f;
    static int tried;
    if (!tried) { tried = 1; HMODULE u = GetModuleHandleW(L"user32.dll"); if (u) f = (GDFS)(void (*)(void))GetProcAddress(u, "GetDpiForSystem"); }
    if (f) return (int)f();
    HDC dc = GetDC(NULL); int d = GetDeviceCaps(dc, LOGPIXELSY); ReleaseDC(NULL, dc);
    return d;
}
static HWND sw_add(HWND parent, int page, DWORD exstyle, const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id, int bold) {
    HWND c = CreateWindowExW(exstyle, cls, text, WS_CHILD | style, D(x), D(y), D(w), D(h), parent, (HMENU)(INT_PTR)id, g_inst, NULL);
    if (!c) return NULL;
    SendMessageW(c, WM_SETFONT, (WPARAM)(bold ? g_sw_bold : g_sw_font), FALSE);
    if (page >= 0 && g_sw_nctl[page] < 64) g_sw_ctl[page][g_sw_nctl[page]++] = c;
    return c;
}
#define LABEL(pg, txt, x, y, w, h) sw_add(h_, pg, 0, L"STATIC", txt, SS_LEFT | SS_NOPREFIX, x, y, w, h, -1, 0)
#define HEAD(pg, txt, x, y, w) sw_add(h_, pg, 0, L"STATIC", txt, SS_LEFT | SS_NOPREFIX, x, y, w, 18, -1, 1)
#define CHECK_(pg, txt, x, y, w, id) sw_add(h_, pg, 0, L"BUTTON", txt, BS_AUTOCHECKBOX | WS_TABSTOP, x, y, w, 20, id, 0)
#define COMBO(pg, x, y, w, id) sw_add(h_, pg, 0, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, x, y, w, 300, id, 0)
#define EDIT(pg, x, y, w, id) sw_add(h_, pg, WS_EX_CLIENTEDGE, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, x, y, w, 23, id, 0)
#define BUTTON(pg, txt, x, y, w, id) sw_add(h_, pg, 0, L"BUTTON", txt, BS_PUSHBUTTON | WS_TABSTOP, x, y, w, 26, id, 0)
static HWND C(int id) { return GetDlgItem(g_setwin, id); }
static void combo_add(int id, const wchar_t *text, LPARAM data) {
    LRESULT i = SendMessageW(C(id), CB_ADDSTRING, 0, (LPARAM)text);
    if (i >= 0) SendMessageW(C(id), CB_SETITEMDATA, (WPARAM)i, data);
}
static void combo_add8(int id, const char *u8, LPARAM data) { wchar_t *w = to_w(u8); combo_add(id, w ? w : L"?", data); free(w); }
static void combo_select_data(int id, LPARAM data) {
    int n = (int)SendMessageW(C(id), CB_GETCOUNT, 0, 0);
    for (int i = 0; i < n; i++) if (SendMessageW(C(id), CB_GETITEMDATA, (WPARAM)i, 0) == data) { SendMessageW(C(id), CB_SETCURSEL, (WPARAM)i, 0); return; }
    SendMessageW(C(id), CB_SETCURSEL, 0, 0);
}
static LPARAM combo_data(int id) {
    LRESULT i = SendMessageW(C(id), CB_GETCURSEL, 0, 0);
    return i < 0 ? 0 : SendMessageW(C(id), CB_GETITEMDATA, (WPARAM)i, 0);
}
static void set_text8(int id, const char *u8) { wchar_t *w = to_w(u8); SetWindowTextW(C(id), w ? w : L""); free(w); }
static void get_text8(int id, char *out, size_t cap) {
    wchar_t w[256];
    GetWindowTextW(C(id), w, 256);
    char *u = to_u8(w);
    xstrlcpy(out, u ? u : "", cap);
    free(u);
    size_t n = strlen(out);                                   /* trim spaces */
    while (n && out[n - 1] == ' ') out[--n] = 0;
    size_t lead = strspn(out, " ");
    if (lead) memmove(out, out + lead, strlen(out + lead) + 1);
}
static int is_checked(int id) { return SendMessageW(C(id), BM_GETCHECK, 0, 0) == BST_CHECKED; }
static void set_checked(int id, int on) { SendMessageW(C(id), BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0); }
static void fmt_mins_w(wchar_t *out, size_t cap, int m) {
    if (m < 60) _snwprintf(out, cap, L"%d minutes", m);
    else if (m % 60 == 0) _snwprintf(out, cap, m == 60 ? L"%d hour" : L"%d hours", m / 60);
    else _snwprintf(out, cap, L"%d h %d min", m / 60, m % 60);
    out[cap - 1] = 0;
}

/* ---- hotkey boxes: Backspace clears; any key is allowed, with or without Ctrl/Alt/Shift ---- */
static WNDPROC g_hk_orig;
static LRESULT CALLBACK hk_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_BACK && !(GetKeyState(VK_CONTROL) & 0x8000) && !(GetKeyState(VK_MENU) & 0x8000) && !(GetKeyState(VK_SHIFT) & 0x8000)) {
        SendMessageW(h, HKM_SETHOTKEY, 0, 0);
        return 0;
    }
    return CallWindowProcW(g_hk_orig, h, msg, wp, lp);
}
static int hk_to_key(WORD v) {    /* hotkey control value -> virtual key | MOD_ flags << 8 */
    int vk = LOBYTE(v), f = HIBYTE(v), mods = 0;
    if (!vk) return 0;
    if (f & HOTKEYF_ALT) mods |= MOD_ALT;
    if (f & HOTKEYF_CONTROL) mods |= MOD_CONTROL;
    if (f & HOTKEYF_SHIFT) mods |= MOD_SHIFT;
    return vk | (mods << 8);
}
static WORD key_to_hk(int key) {
    int vk = key & 0xFF, mods = (key >> 8) & 0xFF, f = 0;
    if (!vk) return 0;
    if (mods & MOD_ALT) f |= HOTKEYF_ALT;
    if (mods & MOD_CONTROL) f |= HOTKEYF_CONTROL;
    if (mods & MOD_SHIFT) f |= HOTKEYF_SHIFT;
    if (vk == VK_INSERT || vk == VK_DELETE || vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT ||
        vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN) f |= HOTKEYF_EXT;
    return MAKEWORD(vk, f);
}
static HWND hk_box(HWND h_, int x, int y, int w, int id) {
    HWND c = sw_add(h_, PG_KEYPAD, WS_EX_CLIENTEDGE, HOTKEY_CLASSW, L"", WS_TABSTOP, x, y, w, 23, id, 0);
    if (c) {
        SendMessageW(c, HKM_SETRULES, 0, 0);                    /* nothing is refused */
        g_hk_orig = (WNDPROC)SetWindowLongPtrW(c, GWLP_WNDPROC, (LONG_PTR)hk_proc);
    }
    return c;
}

/* ---- plug and Echo pages: a list on the left, the chosen one's details on the right ---- */
static const char *ws_plug_name(int i) { return g_ws.plugs[i].label[0] ? g_ws.plugs[i].label : g_ws.plugs[i].name; }
static void plug_list_text(int i, wchar_t *out, size_t cap) {
    wchar_t *w = to_w(ws_plug_name(i));
    _snwprintf(out, cap, L"%ls%ls", w ? w : L"?", g_ws.plugs[i].hidden ? L"  (hidden)" : L"");
    out[cap - 1] = 0;
    free(w);
}
static void plugs_fill_list(void) {
    SendMessageW(C(SC_PLIST), LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < g_ws.nplugs; i++) { wchar_t t[200]; plug_list_text(i, t, 200); SendMessageW(C(SC_PLIST), LB_ADDSTRING, 0, (LPARAM)t); }
}
static void plug_store(void) {      /* the right-hand fields -> g_ws for the plug shown */
    int i = g_sw_psel;
    if (i < 0 || i >= g_ws.nplugs) return;
    pc_plugset *o = &g_ws.plugs[i];
    get_text8(SC_PLABEL, o->label, sizeof o->label);
    if (!strcmp(o->label, o->name)) o->label[0] = 0;
    o->hidden = !is_checked(SC_PSHOW);
    o->dot = is_checked(SC_PDOT);
    o->auto_min = is_checked(SC_PAUTO) ? (int)combo_data(SC_PAUTOMIN) : 0;
    if (is_checked(SC_PAT)) {
        SYSTEMTIME st;
        if (SendMessageW(C(SC_PATTIME), DTM_GETSYSTEMTIME, 0, (LPARAM)&st) == GDT_VALID) o->off_at = st.wHour * 60 + st.wMinute;
    } else o->off_at = -1;
    wchar_t t[200];
    plug_list_text(i, t, 200);
    g_sw_loading = 1;
    SendMessageW(C(SC_PLIST), LB_DELETESTRING, (WPARAM)i, 0);
    SendMessageW(C(SC_PLIST), LB_INSERTSTRING, (WPARAM)i, (LPARAM)t);
    SendMessageW(C(SC_PLIST), LB_SETCURSEL, (WPARAM)i, 0);
    g_sw_loading = 0;
}
static void plug_enable(void) {
    int have = g_sw_psel >= 0;
    int ids[] = { SC_PLABEL, SC_PSHOW, SC_PDOT, SC_PAUTO, SC_PAT };
    for (size_t k = 0; k < sizeof ids / sizeof *ids; k++) EnableWindow(C(ids[k]), have);
    EnableWindow(C(SC_PAUTOMIN), have && is_checked(SC_PAUTO));
    EnableWindow(C(SC_PATTIME), have && is_checked(SC_PAT));
}
static void plug_load(int i) {      /* g_ws -> the right-hand fields */
    g_sw_psel = i >= 0 && i < g_ws.nplugs ? i : -1;
    g_sw_loading = 1;
    SendMessageW(C(SC_PAUTOMIN), CB_RESETCONTENT, 0, 0);
    int cur = g_sw_psel >= 0 ? g_ws.plugs[i].auto_min : 0, found = 0;
    for (size_t k = 0; k < sizeof AUTO_MINS / sizeof *AUTO_MINS; k++) {
        if (cur > 0 && !found && cur < AUTO_MINS[k]) { wchar_t t[40]; fmt_mins_w(t, 40, cur); combo_add(SC_PAUTOMIN, t, cur); found = 1; }
        wchar_t t[40]; fmt_mins_w(t, 40, AUTO_MINS[k]); combo_add(SC_PAUTOMIN, t, AUTO_MINS[k]);
        if (AUTO_MINS[k] == cur) found = 1;
    }
    if (cur > 0 && !found) { wchar_t t[40]; fmt_mins_w(t, 40, cur); combo_add(SC_PAUTOMIN, t, cur); }
    if (g_sw_psel < 0) {
        set_text8(SC_PALEXA, "");
        SetWindowTextW(C(SC_PLABEL), L"");
        combo_select_data(SC_PAUTOMIN, 120);
    } else {
        const pc_plugset *o = &g_ws.plugs[i];
        char line[200];
        snprintf(line, sizeof line, "Name in Alexa: %s", o->name);
        set_text8(SC_PALEXA, line);
        set_text8(SC_PLABEL, o->label);
        set_checked(SC_PSHOW, !o->hidden);
        set_checked(SC_PDOT, o->dot);
        set_checked(SC_PAUTO, o->auto_min > 0);
        combo_select_data(SC_PAUTOMIN, o->auto_min > 0 ? o->auto_min : 120);
        set_checked(SC_PAT, o->off_at >= 0);
        SYSTEMTIME st; GetLocalTime(&st);
        int at = o->off_at >= 0 ? o->off_at : 18 * 60;
        st.wHour = (WORD)(at / 60); st.wMinute = (WORD)(at % 60); st.wSecond = 0; st.wMilliseconds = 0;
        SendMessageW(C(SC_PATTIME), DTM_SETSYSTEMTIME, GDT_VALID, (LPARAM)&st);
    }
    g_sw_loading = 0;
    plug_enable();
}
static int sliders_ticked(void) { int n = 0; for (int i = 0; i < g_ws.nechos; i++) n += g_ws.echos[i].slider; return n; }
static void echo_list_text(int i, wchar_t *out, size_t cap) {
    const pc_echoset *o = &g_ws.echos[i];
    wchar_t *w = to_w(o->label[0] ? o->label : o->name);
    _snwprintf(out, cap, L"%ls%ls%ls", w ? w : L"?", o->slider ? L"  (slider)" : L"", o->online ? L"" : L"  (offline)");
    out[cap - 1] = 0;
    free(w);
}
static void echos_fill_list(void) {
    SendMessageW(C(SC_ELIST), LB_RESETCONTENT, 0, 0);
    for (int i = 0; i < g_ws.nechos; i++) { wchar_t t[220]; echo_list_text(i, t, 220); SendMessageW(C(SC_ELIST), LB_ADDSTRING, 0, (LPARAM)t); }
}
static void echo_store(void) {
    int i = g_sw_esel;
    if (i < 0 || i >= g_ws.nechos) return;
    pc_echoset *o = &g_ws.echos[i];
    get_text8(SC_ELABEL, o->label, sizeof o->label);
    if (!strcmp(o->label, o->name)) o->label[0] = 0;
    o->slider = is_checked(SC_ESLIDER);
    wchar_t t[220];
    echo_list_text(i, t, 220);
    g_sw_loading = 1;
    SendMessageW(C(SC_ELIST), LB_DELETESTRING, (WPARAM)i, 0);
    SendMessageW(C(SC_ELIST), LB_INSERTSTRING, (WPARAM)i, (LPARAM)t);
    SendMessageW(C(SC_ELIST), LB_SETCURSEL, (WPARAM)i, 0);
    g_sw_loading = 0;
}
static void echo_load(int i) {
    g_sw_esel = i >= 0 && i < g_ws.nechos ? i : -1;
    g_sw_loading = 1;
    if (g_sw_esel < 0) { set_text8(SC_EALEXA, ""); SetWindowTextW(C(SC_ELABEL), L""); set_checked(SC_ESLIDER, 0); }
    else {
        const pc_echoset *o = &g_ws.echos[i];
        char line[200];
        snprintf(line, sizeof line, "Name in Alexa: %s%s", o->name, o->online ? "" : " (offline)");
        set_text8(SC_EALEXA, line);
        set_text8(SC_ELABEL, o->label);
        set_checked(SC_ESLIDER, o->slider);
    }
    EnableWindow(C(SC_ELABEL), g_sw_esel >= 0);
    EnableWindow(C(SC_ESLIDER), g_sw_esel >= 0);
    g_sw_loading = 0;
}

/* ---- keypad page ---- */
static int plug_matches(const pc_plugset *p, const char *name) { return !ci_cmp8(p->name, name) || (p->label[0] && !ci_cmp8(p->label, name)); }
static void keypad_fill(void) {
    for (int k = 0; k < PC_HOTKEYS; k++) {
        int id = SC_HKPLUG0 + k, found = -1;
        SendMessageW(C(id), CB_RESETCONTENT, 0, 0);
        combo_add(id, L"(nothing)", 0);
        for (int i = 0; i < g_ws.nplugs; i++) {
            combo_add8(id, ws_plug_name(i), i + 1);
            if (found < 0 && g_ws.hk_plug[k][0] && plug_matches(&g_ws.plugs[i], g_ws.hk_plug[k])) found = i;
        }
        if (g_ws.hk_plug[k][0] && found < 0) {                 /* a plug that isn't on the account right now: keep it */
            char t[180]; snprintf(t, sizeof t, "%s (not found)", g_ws.hk_plug[k]);
            combo_add8(id, t, 1000 + k);
            combo_select_data(id, 1000 + k);
        } else combo_select_data(id, found >= 0 ? found + 1 : 0);
    }
    for (int k = 0; k < PC_NKEYS; k++) SendMessageW(C(SC_HK0 + k), HKM_SETHOTKEY, key_to_hk(g_ws.hk_key[k]), 0);
    SendMessageW(C(SC_KNOBECHO), CB_RESETCONTENT, 0, 0);
    combo_add(SC_KNOBECHO, L"The Echo that commands go through", 0);
    int kf = -1;
    for (int i = 0; i < g_ws.nechos; i++) {
        const pc_echoset *o = &g_ws.echos[i];
        combo_add8(SC_KNOBECHO, o->label[0] ? o->label : o->name, i + 1);
        if (kf < 0 && g_ws.knob_name[0] && (!ci_cmp8(o->name, g_ws.knob_name) || (o->label[0] && !ci_cmp8(o->label, g_ws.knob_name)))) kf = i;
    }
    if (g_ws.knob_name[0] && kf < 0) {
        char t[180]; snprintf(t, sizeof t, "%s (not found)", g_ws.knob_name);
        combo_add8(SC_KNOBECHO, t, 1000);
        combo_select_data(SC_KNOBECHO, 1000);
    } else combo_select_data(SC_KNOBECHO, kf >= 0 ? kf + 1 : 0);
    SendMessageW(C(SC_STEPUD), UDM_SETPOS32, 0, g_ws.knob_step);
    SendMessageW(C(SC_UNMUTEUD), UDM_SETPOS32, 0, g_ws.unmute_default);
}

/* ---- the whole window ---- */
static void general_fill(void) {
    set_checked(SC_STARTUP, startup_enabled());
    SendMessageW(C(SC_ECHO), CB_RESETCONTENT, 0, 0);
    combo_add(SC_ECHO, L"Automatic (" WIDEN_DEFAULT_ECHO L", or the first one online)", 0);
    int sel = 0;
    for (int i = 0; i < g_ws.nechos; i++) {
        const pc_echoset *o = &g_ws.echos[i];
        char t[200];
        snprintf(t, sizeof t, "%s%s", o->label[0] ? o->label : o->name, o->online ? "" : " (offline)");
        combo_add8(SC_ECHO, t, i + 1);
        if (g_ws.echo_sel[0] && !strcmp(o->serial, g_ws.echo_sel)) sel = i + 1;
    }
    combo_select_data(SC_ECHO, sel);
    SendMessageW(C(SC_THEME), CB_RESETCONTENT, 0, 0);
    combo_add(SC_THEME, L"Same as Windows", 0); combo_add(SC_THEME, L"Light", 1); combo_add(SC_THEME, L"Dark", 2);
    combo_select_data(SC_THEME, g_ws.theme);
    set_checked(SC_TOASTS, g_ws.toast_on);
    SendMessageW(C(SC_TOASTLEN), CB_RESETCONTENT, 0, 0);
    combo_add(SC_TOASTLEN, L"Short", 0); combo_add(SC_TOASTLEN, L"Normal", 1); combo_add(SC_TOASTLEN, L"Long", 2);
    combo_select_data(SC_TOASTLEN, g_ws.toast_len);
    set_checked(SC_SOUND, g_ws.toast_sound);
    set_checked(SC_SHOWNP, g_ws.show_np);
}
static void advanced_fill(void) {
    SendMessageW(C(SC_POLLUD), UDM_SETPOS32, 0, g_ws.poll_s);
    SendMessageW(C(SC_GAP), CB_RESETCONTENT, 0, 0);
    int best = 0;
    for (size_t k = 0; k < sizeof GAP_MS / sizeof *GAP_MS; k++) {
        wchar_t t[40];
        _snwprintf(t, 40, GAP_MS[k] % 1000 ? L"%d.%d seconds" : L"%d seconds", GAP_MS[k] / 1000, GAP_MS[k] % 1000 / 100);
        t[39] = 0;
        combo_add(SC_GAP, t, GAP_MS[k]);
        if (abs(GAP_MS[k] - g_ws.gap_ms) < abs(GAP_MS[best] - g_ws.gap_ms)) best = (int)k;
    }
    combo_select_data(SC_GAP, GAP_MS[best]);
    set_checked(SC_LOG, g_ws.debug_log);
}
static void sw_show_page(int pg) {
    if (pg < 0 || pg >= PG_N) pg = 0;
    g_sw_page = pg;
    for (int p = 0; p < PG_N; p++) for (int i = 0; i < g_sw_nctl[p]; i++) ShowWindow(g_sw_ctl[p][i], p == pg ? SW_SHOW : SW_HIDE);
}
static int sw_collect(void) {       /* everything on the pages -> g_ws; 0 = something needs fixing (a message says what) */
    plug_store();
    echo_store();
    LPARAM es = combo_data(SC_ECHO);
    if (es > 0 && es <= g_ws.nechos) xstrlcpy(g_ws.echo_sel, g_ws.echos[es - 1].serial, sizeof g_ws.echo_sel);
    else g_ws.echo_sel[0] = 0;
    g_ws.theme = (int)combo_data(SC_THEME);
    g_ws.toast_on = is_checked(SC_TOASTS);
    g_ws.toast_len = (int)combo_data(SC_TOASTLEN);
    g_ws.toast_sound = is_checked(SC_SOUND);
    g_ws.show_np = is_checked(SC_SHOWNP);
    g_ws.vol_linked = is_checked(SC_LINKED);
    for (int k = 0; k < PC_HOTKEYS; k++) {
        LPARAM d = combo_data(SC_HKPLUG0 + k);
        if (d > 0 && d <= g_ws.nplugs) xstrlcpy(g_ws.hk_plug[k], g_ws.plugs[d - 1].name, sizeof g_ws.hk_plug[k]);
        else if (d < 1000) g_ws.hk_plug[k][0] = 0;          /* (nothing); 1000+ = keep the missing plug's name */
    }
    for (int k = 0; k < PC_NKEYS; k++) g_ws.hk_key[k] = hk_to_key((WORD)SendMessageW(C(SC_HK0 + k), HKM_GETHOTKEY, 0, 0));
    for (int a = 0; a < PC_NKEYS; a++) {                    /* the same key for two jobs */
        if (!g_ws.hk_key[a]) continue;
        for (int b = a + 1; b < PC_NKEYS; b++)
            if (g_ws.hk_key[a] == g_ws.hk_key[b]) {
                wchar_t kt[64], msg[200];
                key_text(g_ws.hk_key[a], kt, 64);
                _snwprintf(msg, 200, L"%ls is set for two different jobs on the Keypad tab. Change one of them.", kt);
                msg[199] = 0;
                sw_show_page(PG_KEYPAD);
                TabCtrl_SetCurSel(C(SC_TAB), PG_KEYPAD);
                MessageBoxW(g_setwin, msg, L"Plug Control settings", MB_OK | MB_ICONINFORMATION);
                return 0;
            }
    }
    LPARAM ke = combo_data(SC_KNOBECHO);
    if (ke > 0 && ke <= g_ws.nechos) xstrlcpy(g_ws.knob_name, g_ws.echos[ke - 1].name, sizeof g_ws.knob_name);
    else if (ke == 0) g_ws.knob_name[0] = 0;
    BOOL ok;
    UINT v = GetDlgItemInt(g_setwin, SC_STEP, &ok, FALSE);
    g_ws.knob_step = ok ? (int)(v < 1 ? 1 : v > 25 ? 25 : v) : 5;
    v = GetDlgItemInt(g_setwin, SC_UNMUTE, &ok, FALSE);
    g_ws.unmute_default = ok ? (int)(v < 1 ? 1 : v > 100 ? 100 : v) : 30;
    v = GetDlgItemInt(g_setwin, SC_POLL, &ok, FALSE);
    g_ws.poll_s = ok ? (int)(v < 5 ? 5 : v > 60 ? 60 : v) : 5;
    g_ws.gap_ms = (int)combo_data(SC_GAP);
    g_ws.debug_log = is_checked(SC_LOG);
    return 1;
}
static int sw_apply(void) {
    if (!sw_collect()) return 0;
    startup_set(is_checked(SC_STARTUP));
    pc_apply_settings(g_eng, &g_ws);
    pc_get_settings(g_eng, &g_ws);
    advanced_fill();                                           /* shows the values as clamped */
    SendMessageW(C(SC_STEPUD), UDM_SETPOS32, 0, g_ws.knob_step);
    SendMessageW(C(SC_UNMUTEUD), UDM_SETPOS32, 0, g_ws.unmute_default);
    return 1;
}
static void sw_close(void) {
    if (!g_setwin) return;
    DestroyWindow(g_setwin);
}
static void sw_build(HWND h_) {
    memset(g_sw_nctl, 0, sizeof g_sw_nctl);
    int L0 = 28, TOP = 52;
    HWND tab = sw_add(h_, -1, 0, WC_TABCONTROLW, L"", WS_CLIPSIBLINGS | WS_TABSTOP | WS_VISIBLE, 12, 12, SW_W - 24, SW_H - 64, SC_TAB, 0);
    const wchar_t *names[PG_N] = { L"General", L"Plugs", L"Echos", L"Keypad", L"Advanced" };
    for (int i = 0; i < PG_N; i++) { TCITEMW ti; memset(&ti, 0, sizeof ti); ti.mask = TCIF_TEXT; ti.pszText = (LPWSTR)names[i]; TabCtrl_InsertItem(tab, i, &ti); }
    /* General */
    CHECK_(PG_GENERAL, L"Start Plug Control when Windows starts", L0, TOP, 440, SC_STARTUP);
    LABEL(PG_GENERAL, L"Commands go through this Echo:", L0, TOP + 36, 220, 20);
    COMBO(PG_GENERAL, L0, TOP + 56, 330, SC_ECHO);
    LABEL(PG_GENERAL, L"Panel colours:", L0, TOP + 96, 220, 20);
    COMBO(PG_GENERAL, L0, TOP + 116, 180, SC_THEME);
    CHECK_(PG_GENERAL, L"Show what's playing on the Echos in the panel", L0, TOP + 156, 440, SC_SHOWNP);
    HEAD(PG_GENERAL, L"Pop-up messages", L0, TOP + 196, 300);
    CHECK_(PG_GENERAL, L"Show one when a key or a timer switches a plug", L0, TOP + 220, 440, SC_TOASTS);
    LABEL(PG_GENERAL, L"Pop-ups for the volume knob and for problems always show.", L0 + 18, TOP + 242, 430, 18);
    LABEL(PG_GENERAL, L"How long they stay up:", L0, TOP + 272, 150, 20);
    COMBO(PG_GENERAL, L0 + 150, TOP + 268, 120, SC_TOASTLEN);
    CHECK_(PG_GENERAL, L"Play a sound with them", L0, TOP + 304, 300, SC_SOUND);
    /* Plugs */
    sw_add(h_, PG_PLUGS, WS_EX_CLIENTEDGE, L"LISTBOX", L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP, L0, TOP, 170, 340, SC_PLIST, 0);
    int R = L0 + 186, RW = SW_W - 24 - R - 8;
    LABEL(PG_PLUGS, L"", R, TOP, RW, 20);
    SetWindowLongPtrW(g_sw_ctl[PG_PLUGS][g_sw_nctl[PG_PLUGS] - 1], GWLP_ID, SC_PALEXA);
    LABEL(PG_PLUGS, L"Name in Plug Control:", R, TOP + 28, RW, 20);
    HWND pl = EDIT(PG_PLUGS, R, TOP + 48, RW, SC_PLABEL);
    if (pl) { SendMessageW(pl, EM_SETCUEBANNER, TRUE, (LPARAM)L"Same as in Alexa"); SendMessageW(pl, EM_LIMITTEXT, 100, 0); }
    CHECK_(PG_PLUGS, L"Show in the panel", R, TOP + 84, RW, SC_PSHOW);
    CHECK_(PG_PLUGS, L"Dot on the tray icon while it's on", R, TOP + 108, RW, SC_PDOT);
    HEAD(PG_PLUGS, L"Turn off automatically", R, TOP + 148, RW);
    CHECK_(PG_PLUGS, L"After it has been on for", R, TOP + 172, RW, SC_PAUTO);
    COMBO(PG_PLUGS, R + 18, TOP + 194, 140, SC_PAUTOMIN);
    CHECK_(PG_PLUGS, L"Every day at", R, TOP + 232, 110, SC_PAT);
    sw_add(h_, PG_PLUGS, 0, DATETIMEPICK_CLASSW, L"", DTS_TIMEFORMAT | DTS_UPDOWN | WS_TABSTOP, R + 112, TOP + 230, 110, 24, SC_PATTIME, 0);
    LABEL(PG_PLUGS, L"if it's still on", R + 18, TOP + 258, RW - 18, 18);
    LABEL(PG_PLUGS, L"The time-on count starts when Plug Control first sees the plug on. "
                    L"Timers need Plug Control running; while the PC is locked it still checks once a minute.", R, TOP + 284, RW, 64);
    /* Echos */
    sw_add(h_, PG_ECHOS, WS_EX_CLIENTEDGE, L"LISTBOX", L"", LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP, L0, TOP, 170, 250, SC_ELIST, 0);
    LABEL(PG_ECHOS, L"", R, TOP, RW, 20);
    SetWindowLongPtrW(g_sw_ctl[PG_ECHOS][g_sw_nctl[PG_ECHOS] - 1], GWLP_ID, SC_EALEXA);
    LABEL(PG_ECHOS, L"Name in Plug Control:", R, TOP + 28, RW, 20);
    HWND el = EDIT(PG_ECHOS, R, TOP + 48, RW, SC_ELABEL);
    if (el) { SendMessageW(el, EM_SETCUEBANNER, TRUE, (LPARAM)L"Same as in Alexa"); SendMessageW(el, EM_LIMITTEXT, 100, 0); }
    CHECK_(PG_ECHOS, L"Volume slider in the panel", R, TOP + 84, RW, SC_ESLIDER);
    LABEL(PG_ECHOS, L"Up to 4 sliders. With none ticked, the panel shows one for the Echo that commands go through.", R, TOP + 108, RW, 54);
    CHECK_(PG_ECHOS, L"Link the volume sliders (moving one moves them all)", L0, TOP + 266, 440, SC_LINKED);
    /* Keypad */
    LABEL(PG_KEYPAD, L"Click a box and press the key (Ctrl, Alt and Shift combinations work too). Backspace clears it.", L0, TOP, 470, 34);
    HEAD(PG_KEYPAD, L"Key", L0, TOP + 40, 150);
    HEAD(PG_KEYPAD, L"Turns this plug on or off", L0 + 170, TOP + 40, 280);
    for (int k = 0; k < PC_HOTKEYS; k++) {
        hk_box(h_, L0, TOP + 62 + k * 30, 150, SC_HK0 + k);
        COMBO(PG_KEYPAD, L0 + 170, TOP + 62 + k * 30, 220, SC_HKPLUG0 + k);
    }
    int ky = TOP + 62 + PC_HOTKEYS * 30 + 8;
    HEAD(PG_KEYPAD, L"Volume knob", L0, ky, 200);
    const wchar_t *kn[3] = { L"Turn left (down)", L"Turn right (up)", L"Press (mute)" };
    for (int k = 0; k < 3; k++) {
        LABEL(PG_KEYPAD, kn[k], L0 + (k * 160), ky + 22, 150, 18);
        hk_box(h_, L0 + (k * 160), ky + 40, 150, SC_HK0 + PC_HOTKEYS + k);
    }
    LABEL(PG_KEYPAD, L"Echo:", L0, ky + 76, 50, 20);
    COMBO(PG_KEYPAD, L0 + 50, ky + 72, 250, SC_KNOBECHO);
    LABEL(PG_KEYPAD, L"Step:", L0 + 318, ky + 76, 40, 20);
    EDIT(PG_KEYPAD, L0 + 358, ky + 72, 50, SC_STEP);
    sw_add(h_, PG_KEYPAD, 0, UPDOWN_CLASSW, L"", UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_NOTHOUSANDS, 0, 0, 0, 0, SC_STEPUD, 0);
    LABEL(PG_KEYPAD, L"Un-mute to (when no earlier volume is known):", L0, ky + 108, 290, 20);
    EDIT(PG_KEYPAD, L0 + 290, ky + 104, 50, SC_UNMUTE);
    sw_add(h_, PG_KEYPAD, 0, UPDOWN_CLASSW, L"", UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_NOTHOUSANDS, 0, 0, 0, 0, SC_UNMUTEUD, 0);
    BUTTON(PG_KEYPAD, L"Default keys", L0 + 400, TOP + 62, 82, SC_KEYRESET);
    /* Advanced */
    LABEL(PG_ADVANCED, L"Check the plugs' status every", L0, TOP + 4, 200, 20);
    EDIT(PG_ADVANCED, L0 + 200, TOP, 50, SC_POLL);
    sw_add(h_, PG_ADVANCED, 0, UPDOWN_CLASSW, L"", UDS_SETBUDDYINT | UDS_ALIGNRIGHT | UDS_ARROWKEYS | UDS_NOTHOUSANDS, 0, 0, 0, 0, SC_POLLUD, 0);
    LABEL(PG_ADVANCED, L"seconds (5-60)", L0 + 258, TOP + 4, 150, 20);
    LABEL(PG_ADVANCED, L"Wait between commands:", L0, TOP + 40, 200, 20);
    COMBO(PG_ADVANCED, L0 + 200, TOP + 36, 130, SC_GAP);
    LABEL(PG_ADVANCED, L"Amazon turns away about half of all commands at random however they are spaced; "
                       L"refused ones are retried for up to 45 seconds.", L0, TOP + 66, 460, 36);
    CHECK_(PG_ADVANCED, L"Keep a log for troubleshooting (no passwords or cookies)", L0, TOP + 116, 460, SC_LOG);
    BUTTON(PG_ADVANCED, L"Open data folder", L0, TOP + 146, 140, SC_OPENDATA);
    {
        wchar_t info[MAX_PATH * 2 + 200];
        _snwprintf(info, sizeof info / sizeof *info, L"Plug Control 1.8.0\nSettings and the Amazon sign-in are kept in:\n%ls\n"
                   L"The sign-in is encrypted for your Windows account, so the file is no use on another PC.", g_data);
        info[sizeof info / sizeof *info - 1] = 0;
        LABEL(PG_ADVANCED, info, L0, TOP + 190, 460, 90);
    }
    /* buttons */
    sw_add(h_, -1, 0, L"BUTTON", L"OK", BS_DEFPUSHBUTTON | WS_TABSTOP | WS_VISIBLE, SW_W - 12 - 3 * 88 - 16, SW_H - 42, 88, 28, SC_OK, 0);
    sw_add(h_, -1, 0, L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP | WS_VISIBLE, SW_W - 12 - 2 * 88 - 8, SW_H - 42, 88, 28, SC_CANCEL, 0);
    sw_add(h_, -1, 0, L"BUTTON", L"Apply", BS_PUSHBUTTON | WS_TABSTOP | WS_VISIBLE, SW_W - 12 - 88, SW_H - 42, 88, 28, SC_APPLY, 0);
    /* up-down buddies and ranges */
    SendMessageW(C(SC_STEPUD), UDM_SETBUDDY, (WPARAM)C(SC_STEP), 0);
    SendMessageW(C(SC_STEPUD), UDM_SETRANGE32, 1, 25);
    SendMessageW(C(SC_UNMUTEUD), UDM_SETBUDDY, (WPARAM)C(SC_UNMUTE), 0);
    SendMessageW(C(SC_UNMUTEUD), UDM_SETRANGE32, 1, 100);
    SendMessageW(C(SC_POLLUD), UDM_SETBUDDY, (WPARAM)C(SC_POLL), 0);
    SendMessageW(C(SC_POLLUD), UDM_SETRANGE32, 5, 60);
    SendMessageW(C(SC_PATTIME), DTM_SETFORMATW, 0, (LPARAM)L"h:mm tt");
    SetWindowLongPtrW(C(SC_STEP), GWL_STYLE, GetWindowLongPtrW(C(SC_STEP), GWL_STYLE) | ES_NUMBER);
    SetWindowLongPtrW(C(SC_UNMUTE), GWL_STYLE, GetWindowLongPtrW(C(SC_UNMUTE), GWL_STYLE) | ES_NUMBER);
    SetWindowLongPtrW(C(SC_POLL), GWL_STYLE, GetWindowLongPtrW(C(SC_POLL), GWL_STYLE) | ES_NUMBER);
}
static LRESULT CALLBACK settings_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NOTIFY: {
        NMHDR *nh = (NMHDR *)lp;
        if (nh->idFrom == SC_TAB && nh->code == TCN_SELCHANGE) sw_show_page(TabCtrl_GetCurSel(nh->hwndFrom));
        else if (nh->idFrom == SC_PATTIME && nh->code == DTN_DATETIMECHANGE && !g_sw_loading) plug_store();
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (id == SC_OK || id == IDOK) { if (sw_apply()) sw_close(); }
        else if (id == SC_CANCEL || id == IDCANCEL) sw_close();
        else if (id == SC_APPLY) sw_apply();
        else if (id == SC_PLIST && code == LBN_SELCHANGE && !g_sw_loading) {
            int ni = (int)SendMessageW(C(SC_PLIST), LB_GETCURSEL, 0, 0);
            plug_store();                                      /* (re-selects the old row while it updates its text) */
            SendMessageW(C(SC_PLIST), LB_SETCURSEL, (WPARAM)ni, 0);
            plug_load(ni);
        }
        else if (id == SC_ELIST && code == LBN_SELCHANGE && !g_sw_loading) {
            int ni = (int)SendMessageW(C(SC_ELIST), LB_GETCURSEL, 0, 0);
            echo_store();
            SendMessageW(C(SC_ELIST), LB_SETCURSEL, (WPARAM)ni, 0);
            echo_load(ni);
        }
        else if ((id == SC_PSHOW || id == SC_PDOT || id == SC_PAUTO || id == SC_PAT) && code == BN_CLICKED && !g_sw_loading) { plug_store(); plug_enable(); }
        else if (id == SC_PAUTOMIN && code == CBN_SELCHANGE && !g_sw_loading) plug_store();
        else if (id == SC_PLABEL && code == EN_KILLFOCUS && !g_sw_loading) plug_store();
        else if (id == SC_ELABEL && code == EN_KILLFOCUS && !g_sw_loading) echo_store();
        else if (id == SC_ESLIDER && code == BN_CLICKED && !g_sw_loading) {
            if (is_checked(SC_ESLIDER) && g_sw_esel >= 0 && !g_ws.echos[g_sw_esel].slider && sliders_ticked() >= PC_MAXV) {
                set_checked(SC_ESLIDER, 0);
                MessageBoxW(h, L"The panel has room for 4 volume sliders. Untick another Echo first.", L"Plug Control settings", MB_OK | MB_ICONINFORMATION);
            }
            echo_store();
        }
        else if (id == SC_KEYRESET) {
            static const int dk[PC_NKEYS] = { VK_F16, VK_F17, VK_F18, VK_F19, 0, 0, VK_F22, VK_F23, VK_F24 };
            for (int k = 0; k < PC_NKEYS; k++) SendMessageW(C(SC_HK0 + k), HKM_SETHOTKEY, key_to_hk(dk[k]), 0);
        }
        else if (id == SC_OPENDATA) { CreateDirectoryW(g_data, NULL); ShellExecuteW(h, L"open", g_data, NULL, NULL, SW_SHOWNORMAL); }
        return 0;
    }
    case WM_CTLCOLORSTATIC: case WM_CTLCOLORBTN:
        SetBkColor((HDC)wp, GetSysColor(COLOR_WINDOW));
        SetTextColor((HDC)wp, GetSysColor(COLOR_WINDOWTEXT));
        return (LRESULT)g_sw_bg;
    case WM_ERASEBKGND: { RECT r; GetClientRect(h, &r); FillRect((HDC)wp, &r, g_sw_bg); return 1; }
    case WM_CLOSE: sw_close(); return 0;
    case WM_DESTROY:
        g_setwin = NULL;
        g_settings_open = 0;
        hotkeys_register(1);                                   /* the keys work again */
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
static void settings_open(void) {
    if (g_setwin) { ShowWindow(g_setwin, SW_RESTORE); SetForegroundWindow(g_setwin); return; }
    popup_hide();
    POINT cp; GetCursorPos(&cp);
    HMONITOR mon = MonitorFromPoint(cp, MONITOR_DEFAULTTONEAREST);
    g_sdpi = monitor_dpi(mon);
    if (g_sw_font) { DeleteObject(g_sw_font); DeleteObject(g_sw_bold); }
    NONCLIENTMETRICSW ncm; memset(&ncm, 0, sizeof ncm); ncm.cbSize = sizeof ncm;
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0);
    LOGFONTW lf = ncm.lfMessageFont;
    int sys = GetDpiForSystem_();
    lf.lfHeight = MulDiv(lf.lfHeight ? lf.lfHeight : -12, g_sdpi, sys ? sys : 96);
    g_sw_font = CreateFontIndirectW(&lf);
    lf.lfWeight = FW_SEMIBOLD;
    g_sw_bold = CreateFontIndirectW(&lf);
    if (!g_sw_bg) g_sw_bg = GetSysColorBrush(COLOR_WINDOW);
    pc_get_settings(g_eng, &g_ws);
    RECT wr = { 0, 0, D(SW_W), D(SW_H) };
    AdjustWindowRectEx(&wr, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX, FALSE, 0);
    MONITORINFO mi; mi.cbSize = sizeof mi; GetMonitorInfoW(mon, &mi);
    int w = wr.right - wr.left, hh = wr.bottom - wr.top;
    int x = (mi.rcWork.left + mi.rcWork.right - w) / 2, y = (mi.rcWork.top + mi.rcWork.bottom - hh) / 2;
    g_settings_open = 1;
    hotkeys_unregister();                                       /* so the key boxes can record them */
    g_setwin = CreateWindowExW(0, SET_CLASS, L"Plug Control settings", WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN,
                               x, y, w, hh, NULL, NULL, g_inst, NULL);
    if (!g_setwin) { g_settings_open = 0; hotkeys_register(0); return; }
    sw_build(g_setwin);
    general_fill();
    plugs_fill_list();
    g_sw_psel = g_sw_esel = -1;
    if (g_ws.nplugs) SendMessageW(C(SC_PLIST), LB_SETCURSEL, 0, 0);
    plug_load(g_ws.nplugs ? 0 : -1);
    echos_fill_list();
    if (g_ws.nechos) SendMessageW(C(SC_ELIST), LB_SETCURSEL, 0, 0);
    echo_load(g_ws.nechos ? 0 : -1);
    set_checked(SC_LINKED, g_ws.vol_linked);
    keypad_fill();
    advanced_fill();
    sw_show_page(PG_GENERAL);
    ShowWindow(g_setwin, SW_SHOW);
    SetForegroundWindow(g_setwin);
}
