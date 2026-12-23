#include <windows.h>
/* Agent7XP — модальные настройки без вложенного зависшего message-loop.
 * Все сетевые проверки выполняются в отслеживаемом worker'е. */
#include "ui.h"

#include "util.h"
#include "cfg.h"
#include "agent.h"
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define S_CLASS L"Agent7XPSettings"
#define WM_APP_SETTINGS_TEST_DONE (WM_APP + 40) /* wp=ok, lp=UTF-8 text */

enum {
    ID_URL_API = 2001, ID_URL_MODELS = 2002, ID_MODEL = 2003,
    ID_PROXY_MODE = 2004, ID_PROXY = 2005, ID_PUB_FALLBACK = 2006,
    ID_THEME = 2007, ID_FONT = 2008, ID_TIER = 2009, ID_KEYLINE = 2010,
    ID_PROFILE = 2011,
    ID_BTN_SAVE = 2101, ID_BTN_TEST = 2102, ID_BTN_KEYADD = 2103, ID_BTN_CLOSE = 2104
};

typedef struct {
    UI *ui;
    HWND hwnd;
    HWND ed_url, ed_murl, ed_model, ed_proxy, ed_key, st_keys;
    HWND cb_proxy, cb_theme, cb_tier, cb_profile;
    HWND chk_pub, ed_font, btn_test;
    HANDLE test_thread;
    volatile LONG test_stop;
    volatile LONG closed;
} Settings;

typedef struct {
    HWND hwnd;
    Config cfg;
    char *url;
    char *model;
    char *proxy;
    char *key;
    int profile_proxy_mode;
    volatile LONG *stop_flag;
} TestJob;

static HWND g_settings_hwnd = NULL;

static char *txt(HWND h)
{
    int n = (int)SendMessageW(h, WM_GETTEXTLENGTH, 0, 0);
    wchar_t *w = (wchar_t *)xmalloc(((size_t)n + 2) * sizeof(wchar_t));
    char *u = NULL;
    SendMessageW(h, WM_GETTEXT, (WPARAM)(size_t)(n + 1), (LPARAM)w);
    u = w_to_u8(w);
    secure_zero(w, ((size_t)n + 2) * sizeof(wchar_t));
    xfree(w);
    return u;
}

static void put(HWND h, const char *u8)
{
    wchar_t *w = u8 ? u8_to_w(u8) : NULL;
    SetWindowTextW(h, w ? w : L"");
    xfree(w);
}

static int cbi(HWND cb)
{
    LRESULT r = SendMessageW(cb, CB_GETCURSEL, 0, 0);
    return r == CB_ERR ? 0 : (int)r;
}

static void cset(HWND cb, int v)
{
    SendMessageW(cb, CB_SETCURSEL, (WPARAM)v, 0);
}

static BOOL CALLBACK settings_set_font(HWND child, LPARAM font)
{
    /* Отдельный BOOL CALLBACK: SendMessageW нельзя использовать как
     * WNDENUMPROC — на Win32 x86 это другой ABI и другое число аргументов. */
    SendMessageW(child, WM_SETFONT, (WPARAM)font, TRUE);
    return TRUE;
}

static void copy_text(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    strncpy(dst, src ? src : "", cap - 1);
    dst[cap - 1] = 0;
}

static void keys_label(Settings *s)
{
    char b[300];
    _snprintf(b, sizeof(b), "Профилей: %d   встроенный ключ: %s%s",
              keys_count(), builtin_key() ? "есть" : "нет",
              keys_locked() ? "   хранилище заблокировано" : "");
    b[sizeof(b) - 1] = 0;
    put(s->st_keys, b);
}

static int selected_profile(Settings *s)
{
    int pos = cbi(s->cb_profile);
    LRESULT v = SendMessageW(s->cb_profile, CB_GETITEMDATA, (WPARAM)pos, 0);
    return (v == CB_ERR || v < 0) ? -1 : (int)v;
}

static void profiles_fill(Settings *s)
{
    int i, count = keys_count();
    int wanted = -1;
    int select_pos = 0;
    Config *cfg = ui_cfg(s->ui);

    if (cfg->active_tier >= 0 && cfg->active_tier < TIER_COUNT &&
        cfg->tiers[cfg->active_tier].enabled) {
        wanted = cfg->tiers[cfg->active_tier].profile;
    }
    SendMessageW(s->cb_profile, CB_RESETCONTENT, 0, 0);
    SendMessageW(s->cb_profile, CB_ADDSTRING, 0,
                 (LPARAM)L"Авто — встроенный ключ или первый профиль");
    SendMessageW(s->cb_profile, CB_SETITEMDATA, 0, (LPARAM)-1);
    for (i = 0; i < count; i++) {
        const KeyEntry *k = keys_at(i);
        wchar_t *label;
        char line[160];
        LRESULT pos;
        if (!k) continue;
        _snprintf(line, sizeof(line), "%s — %s", k->label, k->provider);
        line[sizeof(line) - 1] = 0;
        label = u8_to_w(line);
        pos = SendMessageW(s->cb_profile, CB_ADDSTRING, 0,
                           (LPARAM)(label ? label : L"профиль"));
        if (pos != CB_ERR && pos != CB_ERRSPACE) {
            SendMessageW(s->cb_profile, CB_SETITEMDATA, (WPARAM)pos, (LPARAM)i);
            if (i == wanted) select_pos = (int)pos;
        }
        xfree(label);
    }
    cset(s->cb_profile, select_pos);
}

static void tiers_fill(Settings *s)
{
    static const char *fallback[TIER_COUNT] = {"Быстро", "Обычно", "Тщательно"};
    Config *cfg = ui_cfg(s->ui);
    int i, selected = -1, first_enabled = -1;
    for (i = 0; i < TIER_COUNT; i++) {
        const Tier *t = &cfg->tiers[i];
        wchar_t line[160];
        _snwprintf(line, sizeof(line) / sizeof(line[0]), L"%d — ", i);
        line[sizeof(line) / sizeof(line[0]) - 1] = 0;
        { wchar_t *name = u8_to_w(t->name[0] ? t->name : fallback[i]);
          if (name) {
              wcsncat(line, name, (sizeof(line) / sizeof(line[0])) - wcslen(line) - 1);
              xfree(name);
          } }
        if (!t->enabled) {
            wcsncat(line, L" (выключен)",
                    (sizeof(line) / sizeof(line[0])) - wcslen(line) - 1);
        } else if (first_enabled < 0) first_enabled = i;
        SendMessageW(s->cb_tier, CB_ADDSTRING, 0, (LPARAM)line);
    }
    if (cfg->active_tier >= 0 && cfg->active_tier < TIER_COUNT &&
        cfg->tiers[cfg->active_tier].enabled) selected = cfg->active_tier;
    else selected = first_enabled;
    if (selected < 0) selected = (cfg->active_tier >= 0 &&
                                 cfg->active_tier < TIER_COUNT) ? cfg->active_tier : 1;
    cset(s->cb_tier, selected);
}

static void show_save_result(HWND hwnd, int ok)
{
    wchar_t *path = cfg_path(APP_INI_NAME);
    size_t cap = (path ? wcslen(path) : 0) + 256;
    wchar_t *msg = (wchar_t *)xmalloc(cap * sizeof(wchar_t));
    _snwprintf(msg, cap, L"%s\n%s",
               ok ? L"Настройки сохранены:" : L"Не удалось сохранить настройки:",
               path ? path : L"путь к agent7xp.ini недоступен");
    msg[cap - 1] = 0;
    MessageBoxW(hwnd, msg, L"Настройки", MB_OK |
                (ok ? MB_ICONINFORMATION : MB_ICONWARNING));
    xfree(msg);
    xfree(path);
}

static void settings_save(Settings *s)
{
    Config next = *ui_cfg(s->ui);
    char *v;
    int mode;

    v = txt(s->ed_url); if (v) { copy_text(next.api_url, sizeof(next.api_url), v); xfree(v); }
    v = txt(s->ed_murl); if (v) { copy_text(next.models_url, sizeof(next.models_url), v); xfree(v); }
    v = txt(s->ed_model); if (v) { copy_text(next.model, sizeof(next.model), v); xfree(v); }
    v = txt(s->ed_proxy); if (v) { copy_text(next.proxy, sizeof(next.proxy), v); xfree(v); }
    mode = cbi(s->cb_proxy);
    next.proxy_mode = (mode >= 0 && mode <= 2) ? mode : 0;
    next.proxy_public_fallback =
        ((int)SendMessageW(s->chk_pub, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
    next.theme = cbi(s->cb_theme) ? 1 : 0;
    {
        int fs;
        wchar_t t[8];
        GetWindowTextW(s->ed_font, t, 8);
        fs = _wtoi(t);
        if (fs < 8) fs = 8;
        if (fs > 20) fs = 20;
        next.font_size = fs;
    }
    next.active_tier = cbi(s->cb_tier);
    if (next.active_tier < 0 || next.active_tier >= TIER_COUNT) next.active_tier = 1;
    if (!next.tiers[next.active_tier].enabled) {
        MessageBoxW(s->hwnd, L"Выбранный режим выключен. Выберите включённый режим.",
                    L"Настройки", MB_OK | MB_ICONWARNING);
        return;
    }
    if (cfg_save(&next) != 0) {
        show_save_result(s->hwnd, 0);
        return;                       /* live Config не меняем при ошибке записи */
    }
    *ui_cfg(s->ui) = next;
    ui_apply_look(s->ui);
    show_save_result(s->hwnd, 1);
}

static void settings_add_key(Settings *s)
{
    char *line = txt(s->ed_key);
    char label[64] = "", prov[32] = "", url[512] = "", model[128] = "", secret[512] = "";
    int rc = -1;
    int parsed = 0;

    if (line) {
        char *sep = strchr(line, '|');
        size_t length = strlen(line);
        if (sep && !strchr(sep+1, '|')) {
            *sep = 0;
            if ((!_strnicmp(line,"https://",8) || !_strnicmp(line,"http://127.0.0.1:",17)) &&
                !strpbrk(line," \r\n\t?#@") && strlen(line) < sizeof(url)-24 &&
                strlen(sep+1) >= 32 && strlen(sep+1) < sizeof(secret) && !strpbrk(sep+1," \r\n\t")) {
                size_t len = strlen(line);
                while (len && line[len-1]=='/') line[--len]=0;
                strcpy(url,line);
                if (len < 3 || strcmp(line+len-3,"/v1")) strcat(url,"/v1");
                strcat(url,"/chat/completions");
                strcpy(label,"Agent7XP");
                strcpy(prov,"agent7xp");
                strcpy(model,"agent-normal");
                strcpy(secret,sep+1);
                parsed = 5;
            }
        } else parsed = sscanf(line, "%63[^|]|%31[^|]|%511[^|]|%127[^|]|%511s",
                        label, prov, url, model, secret);
        if (parsed >= 5 && secret[0]) {
            rc = keys_add_ex(label[0] ? label : "профиль",
                             prov[0] ? prov : "custom", url, model,
                             0, NULL, secret);       /* proxy наследуется */
        }
        SetWindowTextW(s->ed_key, L"");
        secure_zero(secret, sizeof(secret));
        secure_zero(line, length);
        xfree(line);
    }
    if (rc == 0) {
        MessageBoxW(s->hwnd, L"Профиль добавлен.", L"Ключи", MB_OK | MB_ICONINFORMATION);
    } else if (parsed < 5) {
        MessageBoxW(s->hwnd, L"Agent7XP: https://домен|токен (от 32 символов).\nДругой API: label|provider|url|model|secret",
                    L"Ключи", MB_OK | MB_ICONWARNING);
    } else {
        MessageBoxW(s->hwnd, L"Не удалось добавить профиль: секрет обязателен, максимум 32; проверьте запись хранилища.",
                    L"Ключи", MB_OK | MB_ICONWARNING);
    }
    keys_label(s);
    profiles_fill(s);
}

static void free_test_job(TestJob *job)
{
    if (!job) return;
    if (job->key) {
        secure_zero(job->key, strlen(job->key));
        xfree(job->key);
    }
    xfree(job->url);
    xfree(job->model);
    xfree(job->proxy);
    xfree(job);
}

static DWORD WINAPI settings_test_thread(LPVOID param)
{
    TestJob *job = (TestJob *)param;
    char err[512];
    char *message;
    int ok;
    err[0] = 0;
    ok = agent_test_connection_ex(job->url, job->key, job->model, &job->cfg,
                                  job->profile_proxy_mode, job->proxy,
                                  job->stop_flag, err, sizeof(err));
    message = xstrdup(err[0] ? err : (ok ? "Связь есть." : "Нет соединения."));
    if (!PostMessageW(job->hwnd, WM_APP_SETTINGS_TEST_DONE,
                      (WPARAM)ok, (LPARAM)message)) xfree(message);
    free_test_job(job);
    return 0;
}

static void settings_reap_test(Settings *s)
{
    if (!s->test_thread) return;
    WaitForSingleObject(s->test_thread, INFINITE);
    CloseHandle(s->test_thread);
    s->test_thread = NULL;
}

static void replace_text(char **dst, const char *src)
{
    xfree(*dst);
    *dst = xstrdup(src ? src : "");
}

static void settings_start_test(Settings *s)
{
    TestJob *job;
    const KeyEntry *k = NULL;
    const char *key = NULL;
    int profile = selected_profile(s);
    int i, count;
    DWORD tid;

    settings_reap_test(s);            /* предыдущий result уже доставлен в GUI */
    job = (TestJob *)xcalloc(1, sizeof(*job));
    job->hwnd = s->hwnd;
    job->cfg = *ui_cfg(s->ui);
    job->url = txt(s->ed_url);
    job->model = txt(s->ed_model);
    job->proxy = txt(s->ed_proxy);
    job->cfg.proxy_mode = cbi(s->cb_proxy);
    job->cfg.proxy_public_fallback = SendMessageW(s->chk_pub, BM_GETCHECK, 0, 0) == BST_CHECKED;
    copy_text(job->cfg.proxy, sizeof(job->cfg.proxy), job->proxy);

    if (profile >= 0 && profile < keys_count()) k = keys_at(profile);
    if (k && k->secret && *k->secret) key = k->secret;
    if (!key && profile < 0 && builtin_key() && *builtin_key()) key = builtin_key();
    if (!key && profile < 0) {
        count = keys_count();
        for (i = 0; i < count; i++) {
            k = keys_at(i);
            if (k && k->secret && *k->secret) { key = k->secret; profile = i; break; }
        }
    }
    if (k && key) {
        if (k->url[0]) replace_text(&job->url, k->url);
        if (k->model[0]) replace_text(&job->model, k->model);
        if (k->proxy[0]) replace_text(&job->proxy, k->proxy);
        job->profile_proxy_mode = k->proxy_mode;
    }
    if (k && !_stricmp(k->provider, "agent7xp")) {
        replace_text(&job->model, profile_model(&job->cfg, k, cbi(s->cb_tier)));
    } else if (ui_cfg(s->ui)->active_tier >= 0 &&
        ui_cfg(s->ui)->active_tier < TIER_COUNT) {
        const Tier *t = &ui_cfg(s->ui)->tiers[ui_cfg(s->ui)->active_tier];
        if (t->enabled && t->model[0] &&
            (t->profile == TIER_PROFILE_AUTO || t->profile == profile)) {
            replace_text(&job->model, t->model);
        }
    }
    if (!key || !*key) {
        free_test_job(job);
        MessageBoxW(s->hwnd, L"Выберите профиль с API-ключом или добавьте новый профиль.",
                    L"Проверка связи", MB_OK | MB_ICONWARNING);
        return;
    }
    job->key = xstrdup(key);
    job->stop_flag = &s->test_stop;
    InterlockedExchange(&s->test_stop, 0);
    EnableWindow(s->btn_test, FALSE);
    put(s->st_keys, "Проверяю соединение в фоне…");
    s->test_thread = CreateThread(NULL, 0, settings_test_thread, job, 0, &tid);
    if (!s->test_thread) {
        free_test_job(job);
        EnableWindow(s->btn_test, TRUE);
        keys_label(s);
        MessageBoxW(s->hwnd, L"Не удалось запустить фоновую проверку.",
                    L"Проверка связи", MB_OK | MB_ICONWARNING);
    }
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
        s->ed_url = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 10, 28, 540, 22, hwnd, (HMENU)(INT_PTR)ID_URL_API, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"URL списка моделей:", WS_CHILD | WS_VISIBLE, 10, 56, 200, 16, hwnd, NULL, NULL, NULL);
        s->ed_murl = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 10, 74, 540, 22, hwnd, (HMENU)(INT_PTR)ID_URL_MODELS, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"Модель:", WS_CHILD | WS_VISIBLE, 10, 102, 120, 16, hwnd, NULL, NULL, NULL);
        s->ed_model = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 10, 120, 320, 22, hwnd, (HMENU)(INT_PTR)ID_MODEL, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"Прокси host:port (в авто — резерв):", WS_CHILD | WS_VISIBLE, 10, 148, 260, 16, hwnd, NULL, NULL, NULL);
        s->cb_proxy = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 280, 146, 270, 120, hwnd, (HMENU)(INT_PTR)ID_PROXY_MODE, NULL, NULL);
        s->ed_proxy = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 10, 168, 540, 22, hwnd, (HMENU)(INT_PTR)ID_PROXY, NULL, NULL);
        s->chk_pub = CreateWindowExW(0, L"BUTTON", L"Пробовать публичные прокси при сбое", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 10, 194, 330, 18, hwnd, (HMENU)(INT_PTR)ID_PUB_FALLBACK, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"Тема:                 Шрифт (пт):       Режим:", WS_CHILD | WS_VISIBLE, 10, 218, 520, 16, hwnd, NULL, NULL, NULL);
        s->cb_theme = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 10, 236, 150, 80, hwnd, (HMENU)(INT_PTR)ID_THEME, NULL, NULL);
        s->ed_font = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_NUMBER, 170, 234, 55, 22, hwnd, (HMENU)(INT_PTR)ID_FONT, NULL, NULL);
        s->cb_tier = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 235, 236, 315, 160, hwnd, (HMENU)(INT_PTR)ID_TIER, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"Agent7XP: https://домен|токен     •     Другой API: имя|провайдер|URL|модель|ключ", WS_CHILD | WS_VISIBLE, 10, 264, 540, 16, hwnd, NULL, NULL, NULL);
        s->ed_key = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_PASSWORD, 10, 282, 540, 22, hwnd, (HMENU)(INT_PTR)ID_KEYLINE, NULL, NULL);
        s->st_keys = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 10, 310, 540, 16, hwnd, NULL, NULL, NULL);
        CreateWindowExW(0, L"STATIC", L"Профиль для проверки:", WS_CHILD | WS_VISIBLE, 10, 332, 200, 16, hwnd, NULL, NULL, NULL);
        s->cb_profile = CreateWindowExW(0, L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST, 10, 350, 540, 160, hwnd, (HMENU)(INT_PTR)ID_PROFILE, NULL, NULL);
        CreateWindowExW(0, L"BUTTON", L"Сохранить", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 10, 382, 110, 28, hwnd, (HMENU)(INT_PTR)ID_BTN_SAVE, NULL, NULL);
        s->btn_test = CreateWindowExW(0, L"BUTTON", L"Проверить связь", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 126, 382, 120, 28, hwnd, (HMENU)(INT_PTR)ID_BTN_TEST, NULL, NULL);
        CreateWindowExW(0, L"BUTTON", L"Добавить ключ", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 252, 382, 116, 28, hwnd, (HMENU)(INT_PTR)ID_BTN_KEYADD, NULL, NULL);
        CreateWindowExW(0, L"BUTTON", L"Закрыть", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 460, 382, 90, 28, hwnd, (HMENU)(INT_PTR)ID_BTN_CLOSE, NULL, NULL);
        EnumChildWindows(hwnd, settings_set_font,
                         (LPARAM)GetStockObject(DEFAULT_GUI_FONT));
        put(s->ed_url, ui_cfg(s->ui)->api_url);
        put(s->ed_murl, ui_cfg(s->ui)->models_url);
        put(s->ed_model, ui_cfg(s->ui)->model);
        put(s->ed_proxy, ui_cfg(s->ui)->proxy);
        SendMessageW(s->cb_proxy, CB_ADDSTRING, 0, (LPARAM)L"0 — авто: Windows, напрямую, резерв");
        SendMessageW(s->cb_proxy, CB_ADDSTRING, 0, (LPARAM)L"1 — прямое");
        SendMessageW(s->cb_proxy, CB_ADDSTRING, 0, (LPARAM)L"2 — вручную (host:port)");
        cset(s->cb_proxy, ui_cfg(s->ui)->proxy_mode >= 0 &&
                          ui_cfg(s->ui)->proxy_mode <= 2 ? ui_cfg(s->ui)->proxy_mode : 0);
        SendMessageW(s->chk_pub, BM_SETCHECK,
                     ui_cfg(s->ui)->proxy_public_fallback ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(s->cb_theme, CB_ADDSTRING, 0, (LPARAM)L"0 — светлая");
        SendMessageW(s->cb_theme, CB_ADDSTRING, 0, (LPARAM)L"1 — тёмная");
        cset(s->cb_theme, ui_cfg(s->ui)->theme ? 1 : 0);
        { wchar_t t[8];
          _snwprintf(t, 8, L"%d", ui_cfg(s->ui)->font_size > 0 ? ui_cfg(s->ui)->font_size : 10);
          t[7] = 0;
          SetWindowTextW(s->ed_font, t); }
        tiers_fill(s);
        keys_label(s);
        profiles_fill(s);
        return 0;
    }
    case WM_COMMAND:
        if (HIWORD(wp) == BN_CLICKED) switch (LOWORD(wp)) {
        case ID_BTN_CLOSE: InterlockedExchange(&s->test_stop, 1); DestroyWindow(hwnd); return 0;
        case ID_BTN_SAVE: settings_save(s); return 0;
        case ID_BTN_KEYADD: settings_add_key(s); return 0;
        case ID_BTN_TEST: settings_start_test(s); return 0;
        default: break;
        }
        break;
    case WM_APP_SETTINGS_TEST_DONE:
        if (s && !s->closed) {
            wchar_t *w = u8_to_w((const char *)lp ? (const char *)lp : "");
            EnableWindow(s->btn_test, TRUE);
            keys_label(s);
            MessageBoxW(hwnd, w ? w : L"", L"Проверка связи",
                        MB_OK | (wp ? MB_ICONINFORMATION : MB_ICONWARNING));
            xfree(w);
        }
        xfree((void *)lp);
        return 0;
    case WM_CLOSE:
        if (s) InterlockedExchange(&s->test_stop, 1);
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (s) {
            InterlockedExchange(&s->closed, 1);
            InterlockedExchange(&s->test_stop, 1);
        }
        if (g_settings_hwnd == hwnd) g_settings_hwnd = NULL;
        return 0;
    default: break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void ui_open_settings(UI *u)
{
    WNDCLASSEXW wc;
    Settings *s;
    HWND hwnd, owner;
    MSG msg;

    if (!u) return;
    if (g_settings_hwnd && IsWindow(g_settings_hwnd)) {
        SetForegroundWindow(g_settings_hwnd);
        return;
    }
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = sproc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)32);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = S_CLASS;
    RegisterClassExW(&wc);

    s = (Settings *)xcalloc(1, sizeof(*s));
    s->ui = u;
    owner = ui_hwnd(u);
    if (owner) EnableWindow(owner, FALSE);
    hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, S_CLASS, L"Agent7XP — настройки",
                           WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                           CW_USEDEFAULT, CW_USEDEFAULT, 590, 455,
                           owner, NULL, wc.hInstance, s);
    if (!hwnd) {
        if (owner) EnableWindow(owner, TRUE);
        xfree(s);
        return;
    }
    g_settings_hwnd = hwnd;

    while (!s->closed) {
        BOOL r = GetMessageW(&msg, NULL, 0, 0);
        if (r <= 0) {
            if (r == 0) PostQuitMessage((int)msg.wParam); /* вернуть WM_QUIT главному loop */
            break;
        }
        if (!IsDialogMessageW(hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    InterlockedExchange(&s->test_stop, 1);
    settings_reap_test(s);
    while (PeekMessageW(&msg, NULL, WM_APP_SETTINGS_TEST_DONE,
                        WM_APP_SETTINGS_TEST_DONE, PM_REMOVE)) {
        xfree((void *)msg.lParam);
    }
    if (owner && IsWindow(owner)) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    g_settings_hwnd = NULL;
    xfree(s);
}
