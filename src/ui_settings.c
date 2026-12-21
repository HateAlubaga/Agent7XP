#include <windows.h>
/* Agent7XP — окно настроек (провайдер, модель, прокси, режим, ключ).
 * Модальное, дочерние контролы без .rc. */
#include "ui.h"

#include "util.h"
#include "cfg.h"
#include "agent.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

#define S_CLASS L"Agent7XPSettings"

enum {
    ID_URL_API = 2001, ID_URL_MODELS = 2002, ID_MODEL = 2003,
    ID_PROXY_MODE = 2004, ID_PROXY = 2005, ID_PUB_FALLBACK = 2006,
    ID_THEME = 2007, ID_FONT = 2008, ID_TIER = 2009, ID_KEYLINE = 2010,
    ID_BTN_SAVE = 2101, ID_BTN_TEST = 2102, ID_BTN_KEYADD = 2103, ID_BTN_CLOSE = 2104
};

typedef struct { UI *ui; HWND hwnd; HWND ed_url, ed_murl, ed_model, ed_proxy, ed_key, st_keys;
                 HWND cb_proxy, cb_theme, cb_tier; HWND chk_pub; HWND ed_font; } Settings;

static char *txt(HWND h)
{
    int n = (int)SendMessageW(h, WM_GETTEXTLENGTH, 0, 0);
    wchar_t *w = (wchar_t *)xmalloc(((size_t)n + 2) * sizeof(wchar_t));
    char *u = NULL;
    SendMessageW(h, WM_GETTEXT, (WPARAM)(size_t)(n + 1), (LPARAM)w);
    u = w_to_u8(w);
    xfree(w);
    return u;
}

static void put(HWND h, const char *u8)
{
    wchar_t *w = u8 ? u8_to_w(u8) : NULL;
    SetWindowTextW(h, w ? w : L"");
    xfree(w);
}

static int cbi(HWND cb) { LRESULT r = SendMessageW(cb, CB_GETCURSEL, 0, 0); return r == CB_ERR ? 0 : (int)r; }
static void cset(HWND cb, int v) { SendMessageW(cb, CB_SETCURSEL, (WPARAM)v, 0); }

static void keys_label(Settings *s)
{
    char b[300];
    _snprintf(b, sizeof(b), "Профилей: %d   встроенный ключ: %s", keys_count(), builtin_key() ? "есть" : "нет");
    { wchar_t *w = u8_to_w(b); SetWindowTextW(s->st_keys, w ? w : L""); xfree(w); }
}

static LRESULT CALLBACK sproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    Settings *s = (Settings *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_CREATE: {
        s = (Settings *)(((CREATESTRUCTW *)lp)->lpCreateParams);
        s->hwnd = hwnd;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)s);
        CreateWindowExW(0, L"STATIC", L"URL chat/completions:", WS_CHILD | WS_VISIBLE, 10, 10, 200, 16, hwnd, NULL, NULL, NULL);
        s->ed_url = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 10, 28, 520, 22, hwnd, (HMENU)(INT_PTR)ID_URL_API, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"URL списка моделей:", WS_CHILD | WS_VISIBLE, 10, 56, 200, 16, hwnd, NULL, NULL, NULL);
        s->ed_murl = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 10, 74, 520, 22, hwnd, (HMENU)(INT_PTR)ID_URL_MODELS, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"Модель:", WS_CHILD | WS_VISIBLE, 10, 102, 120, 16, hwnd, NULL, NULL, NULL);
        s->ed_model = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 10, 120, 320, 22, hwnd, (HMENU)(INT_PTR)ID_MODEL, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"Прокси (0=авто / 1=прямое / 2=вручную):", WS_CHILD | WS_VISIBLE, 10, 148, 260, 16, hwnd, NULL, NULL, NULL);
        s->cb_proxy = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 280, 146, 250, 120, hwnd, (HMENU)(INT_PTR)ID_PROXY_MODE, NULL, NULL);
        s->ed_proxy = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 10, 168, 520, 22, hwnd, (HMENU)(INT_PTR)ID_PROXY, NULL, NULL);
        s->chk_pub = CreateWindowExW(0, L"BUTTON", L"Пробовать публичные прокси при сбое", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 10, 194, 300, 18, hwnd, (HMENU)(INT_PTR)ID_PUB_FALLBACK, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"Тема: 0 светлая / 1 тёмная     Шрифт (пт):     Режим: 0 Быстро / 1 Обычно / 2 Тщательно", WS_CHILD | WS_VISIBLE, 10, 218, 520, 16, hwnd, NULL, NULL, NULL);
        s->cb_theme = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 10, 236, 150, 80, hwnd, (HMENU)(INT_PTR)ID_THEME, NULL, NULL);
        s->ed_font = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_NUMBER, 170, 234, 55, 22, hwnd, (HMENU)(INT_PTR)ID_FONT, NULL, NULL);
        s->cb_tier = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 235, 236, 295, 120, hwnd, (HMENU)(INT_PTR)ID_TIER, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"Добавить профиль: label | provider | url | model | secret  (обязательно 5 полей, secret непустой)", WS_CHILD | WS_VISIBLE, 10, 264, 540, 16, hwnd, NULL, NULL, NULL);
        s->ed_key = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 10, 282, 520, 22, hwnd, (HMENU)(INT_PTR)ID_KEYLINE, NULL, NULL);
        s->st_keys = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 10, 310, 520, 16, hwnd, NULL, NULL, NULL);
        CreateWindowExW(0, L"BUTTON", L"Сохранить", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 10, 336, 110, 28, hwnd, (HMENU)(INT_PTR)ID_BTN_SAVE, NULL, NULL);
        CreateWindowExW(0, L"BUTTON", L"Проверить связь", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 126, 336, 120, 28, hwnd, (HMENU)(INT_PTR)ID_BTN_TEST, NULL, NULL);
        CreateWindowExW(0, L"BUTTON", L"Добавить ключ", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 252, 336, 116, 28, hwnd, (HMENU)(INT_PTR)ID_BTN_KEYADD, NULL, NULL);
        CreateWindowExW(0, L"BUTTON", L"Закрыть", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 474, 336, 90, 28, hwnd, (HMENU)(INT_PTR)ID_BTN_CLOSE, NULL, NULL);
        { HFONT f = (HFONT)SendMessageW(ui_hwnd(s->ui), WM_GETFONT, 0, 0); if (!f) f = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
          EnumChildWindows(hwnd, (WNDENUMPROC)(void*)(SendMessageW), (LPARAM)f); }
        put(s->ed_url, ui_cfg(s->ui)->api_url);
        put(s->ed_murl, ui_cfg(s->ui)->models_url);
        put(s->ed_model, ui_cfg(s->ui)->model);
        put(s->ed_proxy, ui_cfg(s->ui)->proxy);
        { wchar_t t[8]; _snwprintf(t, 8, L"%d", ui_cfg(s->ui)->proxy_mode); SetWindowTextW(s->cb_proxy, t); }
        SendMessageW(s->cb_proxy, CB_ADDSTRING, 0, (LPARAM)L"0 — авто (системный)");
        SendMessageW(s->cb_proxy, CB_ADDSTRING, 0, (LPARAM)L"1 — прямое");
        SendMessageW(s->cb_proxy, CB_ADDSTRING, 0, (LPARAM)L"2 — вручную (host:port)");
        cset(s->cb_proxy, ui_cfg(s->ui)->proxy_mode >= 0 && ui_cfg(s->ui)->proxy_mode <= 2 ? ui_cfg(s->ui)->proxy_mode : 0);
        SendMessageW(s->chk_pub, BM_SETCHECK, ui_cfg(s->ui)->proxy_public_fallback ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(s->cb_theme, CB_ADDSTRING, 0, (LPARAM)L"0 — светлая");
        SendMessageW(s->cb_theme, CB_ADDSTRING, 0, (LPARAM)L"1 — тёмная");
        cset(s->cb_theme, ui_cfg(s->ui)->theme ? 1 : 0);
        { wchar_t t[8]; _snwprintf(t, 8, L"%d", ui_cfg(s->ui)->font_size > 0 ? ui_cfg(s->ui)->font_size : 10); SetWindowTextW(s->ed_font, t); }
        SendMessageW(s->cb_tier, CB_ADDSTRING, 0, (LPARAM)L"0 — Быстро");
        SendMessageW(s->cb_tier, CB_ADDSTRING, 0, (LPARAM)L"1 — Обычно");
        SendMessageW(s->cb_tier, CB_ADDSTRING, 0, (LPARAM)L"2 — Тщательно");
        cset(s->cb_tier, ui_cfg(s->ui)->active_tier >= 0 && ui_cfg(s->ui)->active_tier < TIER_COUNT ? ui_cfg(s->ui)->active_tier : 1);
        keys_label(s);
        return 0;
    }
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED) switch (LOWORD(wp)) {
        case ID_BTN_CLOSE: DestroyWindow(hwnd); return 0;
        case ID_BTN_SAVE: {
            char *v;
            int mode;
            v = txt(s->ed_url); if (v) { strncpy(ui_cfg(s->ui)->api_url, v ? v : "", sizeof(ui_cfg(s->ui)->api_url)-1); ui_cfg(s->ui)->api_url[sizeof(ui_cfg(s->ui)->api_url)-1]=0; xfree(v); }
            v = txt(s->ed_murl); if (v) { strncpy(ui_cfg(s->ui)->models_url, v ? v : "", sizeof(ui_cfg(s->ui)->models_url)-1); ui_cfg(s->ui)->models_url[sizeof(ui_cfg(s->ui)->models_url)-1]=0; xfree(v); }
            v = txt(s->ed_model); if (v) { strncpy(ui_cfg(s->ui)->model, v ? v : "", sizeof(ui_cfg(s->ui)->model)-1); ui_cfg(s->ui)->model[sizeof(ui_cfg(s->ui)->model)-1]=0; xfree(v); }
            v = txt(s->ed_proxy); if (v) { strncpy(ui_cfg(s->ui)->proxy, v ? v : "", sizeof(ui_cfg(s->ui)->proxy)-1); ui_cfg(s->ui)->proxy[sizeof(ui_cfg(s->ui)->proxy)-1]=0; xfree(v); }
            mode = cbi(s->cb_proxy); ui_cfg(s->ui)->proxy_mode = (mode >= 0 && mode <= 2) ? mode : 0;
            ui_cfg(s->ui)->proxy_public_fallback = ((int)SendMessageW(s->chk_pub,BM_GETCHECK,0,0) == BST_CHECKED) ? 1 : 0;
            ui_cfg(s->ui)->theme = cbi(s->cb_theme) ? 1 : 0;
            { int fs = 10; wchar_t t[8]; GetWindowTextW(s->ed_font, t, 8); fs = _wtoi(t); if (fs < 8) fs = 8; if (fs > 20) fs = 20; ui_cfg(s->ui)->font_size = fs; }
            ui_cfg(s->ui)->active_tier = cbi(s->cb_tier); if (ui_cfg(s->ui)->active_tier < 0 || ui_cfg(s->ui)->active_tier >= TIER_COUNT) ui_cfg(s->ui)->active_tier = 1;
            cfg_save(ui_cfg(s->ui));
            ui_apply_look(s->ui);
            MessageBoxW(hwnd, L"Сохранено в agent7xp.ini рядом с EXE.", L"Настройки", MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        case ID_BTN_KEYADD: {
            char *line = txt(s->ed_key);
            char label[64] = "", prov[32] = "", url[512] = "", model[128] = "", secret[512] = "";
            if (line) {
                int n = sscanf(line, "%63[^|]|%31[^|]|%511[^|]|%127[^|]|%511s", label, prov, url, model, secret);
                if (n >= 5 && secret[0]) {
                    int rc = keys_add_ex(label[0] ? label : "профиль", prov[0] ? prov : "custom",
                                         url[0] ? url : "", model[0] ? model : "", 0, NULL, secret);
                    MessageBoxW(hwnd, rc == 0 ? L"Профиль добавлен." : L"Не удалось (секрет обязателен, макс. 32).",
                                L"Ключи", MB_OK | (rc == 0 ? MB_ICONINFORMATION : MB_ICONWARNING));
                } else MessageBoxW(hwnd, L"Формат: label|provider|url|model|secret (пять полей через |)", L"Ключи", MB_OK | MB_ICONWARNING);
                xfree(line);
            }
            keys_label(s);
            return 0;
        }
        case ID_BTN_TEST: {
            char err[256] = "", url[520] = "", model[130] = "";
            char *u = txt(s->ed_url), *m = txt(s->ed_model);
            if (u) { strncpy(url, u, sizeof(url) - 1); url[sizeof(url) - 1] = 0; xfree(u); }
            if (m) { strncpy(model, m, sizeof(model) - 1); model[sizeof(model) - 1] = 0; xfree(m); }
            int rc = agent_test_connection(url[0] ? url : ui_cfg(s->ui)->api_url, "local",
                                           model[0] ? model : ui_cfg(s->ui)->model, err, sizeof(err));
            wchar_t *w = u8_to_w(rc ? "Связь есть." : (err[0] ? err : "нет соединения"));
            MessageBoxW(hwnd, w ? w : L"", L"Проверка связи", MB_OK | (rc ? MB_ICONINFORMATION : MB_ICONWARNING));
            xfree(w);
            return 0;
        }
        }
        break;
    case WM_CLOSE: DestroyWindow(hwnd); return 0;
    default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

extern void ui_apply_look(UI *u);
void ui_open_settings(UI *u)
{
    WNDCLASSEXW wc;
    Settings st;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = sproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)32);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = S_CLASS;
    RegisterClassExW(&wc);

    memset(&st, 0, sizeof(st));
    st.ui = u;

    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, S_CLASS, L"Agent7XP — настройки",
                                WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                                CW_USEDEFAULT, CW_USEDEFAULT, 570, 380,
                                ui_hwnd(u), NULL, GetModuleHandleW(NULL), &st);
    if (!hwnd) return;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)&st);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(hwnd, &msg)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    }
}
