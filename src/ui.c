/* Agent7XP — нативный чат RichEdit. */
#include "ui.h"

#include "util.h"
#include "app.h"
#include "agent.h"
#include "json.h"
#include "net.h"
#include "tools.h"
#include "cfg.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <commctrl.h>
#include <richedit.h>

#define ID_CHAT       1101
#define ID_INPUT      1102
#define ID_BTN_SEND   1103
#define ID_STATUS     1104
#define ID_PROGRESS   1105
#define ID_BTN_SETTINGS 1110
#define ID_BTN_NET       1111
#define ID_BTN_DIAG      1112
#define ID_BTN_DRIVERS   1113
#define ID_BTN_REPORT    1114
#define ID_BTN_CLEAR     1115
#define ID_BTN_STOP      1116
#define ID_BTN_ABOUT     1117
#define ID_BTN_ADMIN     1118
#define ID_BTN_DNS       1119
#define ID_BTN_MORE      1120
#define ID_HINT          1121

static const struct { int id; const wchar_t *text; int w; } btns[] = {
    {ID_BTN_CLEAR, L"Новый чат", 100}, {ID_BTN_DIAG, L"Диагностика", 120},
    {ID_BTN_NET, L"Сеть", 72}, {ID_BTN_DRIVERS, L"Драйверы", 100},
    {ID_BTN_MORE, L"Ещё…", 72}, {ID_BTN_SETTINGS, L"Настройки", 108}
};
static const int btn_count = sizeof(btns) / sizeof(btns[0]);

struct UI {
    HINSTANCE   inst;
    HWND        hwnd;
    HWND        chat;
    HWND        input;
    HWND        send_btn;
    HWND        status;
    HWND        progress;
    Config     *cfg;
    Agent      *agent;
    HMODULE     rich_lib;
    wchar_t     rich_class[32];
    HFONT       font_ui;
    HFONT       font_chat;
    HBRUSH      bg_brush;
    COLORREF    chat_bg;
    COLORREF    chat_text;
    int         pt_chat;
    volatile LONG busy;
    volatile LONG workers_stop;
    volatile LONG closing;
    HANDLE      tool_thread;
    HANDLE      probe_thread;
    int         stream_active;
    Str         stream_text;
};

static UI *g_ui = NULL;
static void show_about(UI *u);

Config *ui_cfg(UI *u){ return u ? u->cfg : NULL; }
HINSTANCE ui_inst(UI *u){ return u ? u->inst : NULL; }
HWND ui_hwnd(UI *u) { return u ? u->hwnd : NULL; }
static int os_major(void)
{
    typedef LONG (WINAPI *RtlFn)(void *);
    HMODULE n = GetModuleHandleW(L"ntdll.dll");
    OSVERSIONINFOW v; int r = 5;
    ZeroMemory(&v, sizeof(v)); v.dwOSVersionInfoSize = sizeof(v);
    if (n) { RtlFn f = (RtlFn)GetProcAddress(n, "RtlGetVersion"); if (f) { f(&v); r = (int)v.dwMajorVersion; } }
    else { GetVersionExW(&v); r = (int)v.dwMajorVersion; }
    return r;
}

/* ---------------- тема ---------------- */

static void apply_colors(UI *u)
{
    if (!u) return;
    u->chat_bg = u->cfg->theme ? RGB(31,33,37) : RGB(247,248,250);
    u->chat_text = u->cfg->theme ? RGB(232,234,238) : RGB(31,38,47);
    if (u->bg_brush) DeleteObject(u->bg_brush);
    u->bg_brush = CreateSolidBrush(u->chat_bg);
    if (u->chat) {
        SendMessageW(u->chat, EM_SETBKGNDCOLOR, 0, (LPARAM)u->chat_bg);
        { CHARFORMAT2W cf; memset(&cf, 0, sizeof(cf)); cf.cbSize = sizeof(cf);
          cf.dwMask = CFM_COLOR | CFM_FACE | CFM_SIZE; cf.crTextColor = u->chat_text;
          wcscpy(cf.szFaceName, os_major() >= 6 ? L"Segoe UI" : L"Tahoma");
          cf.yHeight = u->pt_chat * 20;
          SendMessageW(u->chat, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf); }
        InvalidateRect(u->chat, NULL, TRUE);
    }
    if (u->input) {
        CHARFORMAT2W cf = {0};
        cf.cbSize = sizeof(cf);
        cf.dwMask = CFM_COLOR;
        cf.crTextColor = u->chat_text;
        SendMessageW(u->input, EM_SETBKGNDCOLOR, 0, u->cfg->theme ? RGB(47,50,56) : RGB(255,255,255));
        SendMessageW(u->input, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);
        SendMessageW(u->input, EM_SETCHARFORMAT, SCF_DEFAULT, (LPARAM)&cf);
    }
    InvalidateRect(u->hwnd, NULL, TRUE);
}

static BOOL CALLBACK set_child_font(HWND child, LPARAM font)
{
    SendMessageW(child, WM_SETFONT, (WPARAM)font, TRUE);
    return TRUE;
}

/* ---------------- мелочи ---------------- */

static HFONT make_font(const wchar_t *face, int pt, int bold)
{
    HDC hdc = GetDC(NULL);
    int h = -MulDiv(pt, GetDeviceCaps(hdc, LOGPIXELSY), 72);
    ReleaseDC(NULL, hdc);
    return CreateFontW(h, 0, 0, 0, bold ? FW_BOLD : FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, FF_DONTCARE, face);
}

static void set_status(UI *u, const char *utf8)
{
    wchar_t *w;
    if (!u || !u->status) return;
    w = u8_to_w(utf8 ? utf8 : "");
    if (w) { SetWindowTextW(u->status, w); xfree(w); }
}

static void set_busy(UI *u, int busy)
{
    if (!u) return;
    InterlockedExchange(&u->busy, busy ? 1 : 0);
    if (u->progress) ShowWindow(u->progress, busy ? SW_SHOW : SW_HIDE);
    ShowWindow(GetDlgItem(u->hwnd, ID_HINT), busy ? SW_HIDE : SW_SHOWNA);
    if (u->send_btn) {
        EnableWindow(u->send_btn, !busy);
        ShowWindow(u->send_btn, busy ? SW_HIDE : SW_SHOWNA);
        ShowWindow(GetDlgItem(u->hwnd, ID_BTN_STOP), busy ? SW_SHOWNA : SW_HIDE);
    }
    for (int i = 0; i < btn_count; i++) {
        int id = btns[i].id;
        HWND h = GetDlgItem(u->hwnd, id);
        if (h && id != ID_BTN_ABOUT) EnableWindow(h, id == ID_BTN_STOP ? busy : !busy);
    }
}

/* ---------------- чат: добавить простой текст ---------------- */

static void chat_append(UI *u, const char *text, size_t len, COLORREF color, int bold)
{
    wchar_t *w;
    Str tmp;
    size_t i;
    CHARFORMAT2W cf;
    if (!u || !u->chat || !text || len == 0) return;

    str_init(&tmp);
    for (i = 0; i < len; i++) {
        if (text[i] == '\n') str_addz(&tmp, "\r\n");
        else if (text[i] != '\r') str_addch(&tmp, text[i]);
    }
    if (tmp.len == 0) { str_free(&tmp); return; }
    w = u8_to_w(tmp.data);
    str_free(&tmp);
    if (!w) return;

    memset(&cf, 0, sizeof(cf));
    cf.cbSize = sizeof(cf);
    cf.dwMask = CFM_COLOR | CFM_BOLD;
    cf.crTextColor = color;
    cf.dwEffects = bold ? CFE_BOLD : 0;

    { LONG_PTR st = GetWindowLongPtrW(u->chat, GWL_STYLE);
      SetWindowLongPtrW(u->chat, GWL_STYLE, st & ~(LONG_PTR)ES_READONLY); }
    SendMessageW(u->chat, EM_SETSEL, (WPARAM)-1, (LPARAM)-1);
    SendMessageW(u->chat, EM_SETCHARFORMAT, SCF_SELECTION, (LPARAM)&cf);
    SendMessageW(u->chat, EM_REPLACESEL, FALSE, (LPARAM)w);
    { LONG_PTR st = GetWindowLongPtrW(u->chat, GWL_STYLE);
      SetWindowLongPtrW(u->chat, GWL_STYLE, st | (LONG_PTR)ES_READONLY); }
    SendMessageW(u->chat, EM_SCROLLCARET, 0, 0);
    xfree(w);
}

static void chat_appendz(UI *u, const char *text, COLORREF color, int bold)
{
    if (text) chat_append(u, text, strlen(text), color, bold);
}

static void chat_newline(UI *u) { chat_append(u, "\n", 1, u->chat_text, 0); }
static void chat_scroll_end(UI *u)
{
    if (!u || !u->chat) return;
    SendMessageW(u->chat, EM_SETSEL, (WPARAM)-1, (LPARAM)-1);
    SendMessageW(u->chat, EM_SCROLLCARET, 0, 0);
}

static COLORREF kind_color(UI *u, int kind)
{
    if (u->cfg->theme) {
        if (kind == MSG_ERROR) return RGB(255,154,143);
        if (kind == MSG_RESULT) return RGB(143,216,185);
        if (kind == MSG_USER) return RGB(140,193,255);
        return u->chat_text;
    }
    switch (kind) {
    case MSG_USER:    return RGB(0,90,170);
    case MSG_AGENT:   return u->chat_text;
    case MSG_TOOL:    return RGB(150,100,0);
    case MSG_RESULT:  return RGB(20,110,40);
    case MSG_PLAN:    return RGB(110,70,150);
    case MSG_ERROR:   return RGB(180,30,30);
    case MSG_INFO:    return RGB(90,90,90);
    default:          return RGB(100,100,100);
    }
}

static void add_header(UI *u, int kind)
{
    if (kind == MSG_USER || kind == MSG_AGENT || kind == MSG_SYSTEM) {
        if (GetWindowTextLengthW(u->chat)) chat_newline(u);
        chat_appendz(u, kind == MSG_USER ? "Вы\n" : "Agent7XP\n", kind_color(u,kind), 1);
        return;
    }
    char stamp[16];
    SYSTEMTIME st;
    Str s;
    GetLocalTime(&st);
    _snprintf(stamp, sizeof(stamp), "[%02d:%02d] ", st.wHour, st.wMinute);

    str_init(&s);
    str_addz(&s, stamp);
    switch (kind) {
    case MSG_USER: str_addz(&s, "Вы: "); break;
    case MSG_AGENT: str_addz(&s, "Агент: "); break;
    case MSG_TOOL: str_addz(&s, "> "); break;
    case MSG_RESULT: str_addz(&s, "[результат] "); break;
    case MSG_PLAN: str_addz(&s, "[план] "); break;
    case MSG_ERROR: str_addz(&s, "[ошибка] "); break;
    default: str_addz(&s, "[инфо] "); break;
    }
    chat_append(u, s.data, s.len, kind_color(u, kind), 1);
    str_free(&s);
}

void ui_add_message(UI *u, int kind, const char *text)
{
    if (!u || !text) return;
    add_header(u, kind);
    chat_appendz(u, text, kind_color(u, kind), 0);
    chat_newline(u);
    chat_scroll_end(u);
}

void ui_stream_begin(UI *u)
{
    if (!u) return;
    if (u->stream_active) str_free(&u->stream_text);
    str_init(&u->stream_text);
    u->stream_active = 1;
    add_header(u, MSG_AGENT);
}
void ui_stream_delta(UI *u, const char *text)
{
    if (!u || !text || !*text) return;
    if (!u->stream_active) ui_stream_begin(u);
    str_addz(&u->stream_text, text);
    chat_appendz(u, text, u->chat_text, 0);
    chat_scroll_end(u);
}
void ui_stream_end(UI *u, const char *full)
{
    size_t full_len;
    if (!u) return;
    if (!u->stream_active) {
        if (full && *full) ui_add_message(u, MSG_AGENT, full);
        return;
    }
    full_len = full ? strlen(full) : 0;
    if (full_len > 0 && u->stream_text.len == 0) {
        chat_appendz(u, full, u->chat_text, 0);       /* non-stream: тот же header */
    } else if (full_len > u->stream_text.len &&
               memcmp(full, u->stream_text.data, u->stream_text.len) == 0) {
        /* Последняя SSE-строка могла быть разобрана в stream_finish() после
         * последнего callback. Дописываем только недостающий суффикс. */
        chat_append(u, full + u->stream_text.len, full_len - u->stream_text.len,
                    u->chat_text, 0);
    }
    chat_newline(u);
    u->stream_active = 0;
    str_free(&u->stream_text);
    chat_scroll_end(u);
}

/* ---------------- события агента (можно из рабочего потока) ---------------- */

static void post_ui_text(UI *u, int kind, const char *text)
{
    char *copy;
    if (!u || !u->hwnd) return;
    copy = xstrdup(text ? text : "");
    if (!PostMessageW(u->hwnd, WM_APP_UI_TEXT, (WPARAM)kind, (LPARAM)copy)) xfree(copy);
}

static int ui_confirm_cb(const char *title, const char *text, void *ud)
{
    UI *u = (UI *)ud;
    return (u && !u->closing) ? agent_confirm_local(u->agent, title, text, &u->workers_stop) : 0;
}

static void ui_progress_cb(const char *msg, void *ud)
{
    UI *u = (UI *)ud;
    char *copy;
    if (!u || !u->hwnd) return;
    copy = xstrdup(msg ? msg : "");
    if (!PostMessageW(u->hwnd, WM_APP_UI_STATUS, 0, (LPARAM)copy)) xfree(copy);
}

typedef struct { UI *u; char *action; JVal *args; } ToolJob;

static void wait_ui_worker(HANDLE *handle)
{
    if (!handle || !*handle) return;
    WaitForSingleObject(*handle, INFINITE);
    CloseHandle(*handle);
    *handle = NULL;
}

static DWORD WINAPI tool_job_thread(LPVOID param)
{
    ToolJob *job = (ToolJob *)param;
    UI *u = job->u;
    HWND hwnd = u->hwnd;
    ToolCtx ctx;
    char *res;
    memset(&ctx, 0, sizeof(ctx));
    ctx.confirm = ui_confirm_cb;
    ctx.progress = ui_progress_cb;
    ctx.ud = u;
    ctx.stop_flag = &u->workers_stop;
    res = tool_execute(job->action, job->args, &ctx);
    post_ui_text(u, MSG_RESULT, res ? res : "(нет результата)");
    xfree(res);
    PostMessageW(hwnd, WM_APP_UI_BUSY, 0, 0);
    json_free(job->args);
    xfree(job->action);
    xfree(job);
    return 0;
}

static void start_tool_job(UI *u, const char *action, const char *args_json)
{
    ToolJob *job;
    HANDLE h;
    DWORD tid;
    char err[128];
    if (!u || u->closing || agent_busy(u->agent) ||
        InterlockedCompareExchange(&u->busy, 1, 1)) return;
    wait_ui_worker(&u->tool_thread);
    wait_ui_worker(&u->probe_thread);
    InterlockedExchange(&u->workers_stop, 0);
    job = (ToolJob *)xcalloc(1, sizeof(ToolJob));
    job->u = u;
    job->action = xstrdup(action);
    job->args = args_json ? json_parse_str(args_json, err, sizeof(err)) : NULL;
    set_busy(u, 1);
    set_status(u, "Выполняю...");
    h = CreateThread(NULL, 0, tool_job_thread, job, 0, &tid);
    if (!h) { json_free(job->args); xfree(job->action); xfree(job); set_busy(u, 0); set_status(u, "Не удалось запустить действие."); return; }
    u->tool_thread = h;
}

typedef struct {
    UI *u;
    Config cfg;
    char url[512];
    char model[128];
    char proxy[256];
    int profile_proxy_mode;
    char *key;
} ProbeJob;

static void free_probe_job(ProbeJob *job)
{
    if (!job) return;
    if (job->key) {
        secure_zero(job->key, strlen(job->key));
        xfree(job->key);
    }
    xfree(job);
}

static DWORD WINAPI probe_thread(LPVOID param)
{
    ProbeJob *job = (ProbeJob *)param;
    UI *u = job->u;
    HWND hwnd = u->hwnd;
    char err[512];
    int ok;
    err[0] = 0;
    ok = agent_test_connection_ex(job->url, job->key, job->model, &job->cfg,
                                  job->profile_proxy_mode, job->proxy,
                                  &u->workers_stop, err, sizeof(err));
    { Str msg; str_init(&msg);
      str_addf(&msg, "Проверка связи с %s: %s", job->url, ok ? "УСПЕХ" : "НЕ УДАЛОСЬ");
      if (err[0]) str_addf(&msg, "\r\n%s", err);
      post_ui_text(u, ok ? MSG_INFO : MSG_ERROR, msg.data ? msg.data : "");
      str_free(&msg); }
    PostMessageW(hwnd, WM_APP_UI_BUSY, 0, 0);
    free_probe_job(job);
    return 0;
}

static void start_probe(UI *u)
{
    ProbeJob *job;
    HANDLE h;
    DWORD tid;
    const KeyEntry *selected = NULL;
    const Tier *tier = NULL;
    const char *key = NULL;
    int i, count;
    if (!u || u->closing || agent_busy(u->agent) ||
        InterlockedCompareExchange(&u->busy, 1, 1)) return;
    wait_ui_worker(&u->tool_thread);
    wait_ui_worker(&u->probe_thread);
    InterlockedExchange(&u->workers_stop, 0);
    job = (ProbeJob *)xcalloc(1, sizeof(ProbeJob));
    job->u = u;
    job->cfg = *u->cfg;
    strncpy(job->url, u->cfg->api_url[0] ? u->cfg->api_url : DEFAULT_API_URL, sizeof(job->url) - 1);
    job->url[sizeof(job->url) - 1] = 0;
    strncpy(job->model, u->cfg->model, sizeof(job->model) - 1);
    job->model[sizeof(job->model) - 1] = 0;
    strncpy(job->proxy, u->cfg->proxy, sizeof(job->proxy) - 1);
    job->proxy[sizeof(job->proxy) - 1] = 0;

    if (u->cfg->active_tier >= 0 && u->cfg->active_tier < TIER_COUNT) {
        tier = &u->cfg->tiers[u->cfg->active_tier];
        if (!tier->enabled) tier = NULL;
    }
    if (tier && tier->profile >= 0 && tier->profile < keys_count()) {
        const KeyEntry *k = keys_at(tier->profile);
        if (k && k->secret && *k->secret) selected = k;
    }
    if (selected) key = selected->secret;
    else if (builtin_key() && *builtin_key()) key = builtin_key();
    else {
        count = keys_count();
        for (i = 0; i < count; i++) {
            const KeyEntry *k = keys_at(i);
            if (k && k->secret && *k->secret) { selected = k; key = k->secret; break; }
        }
    }
    if (selected) {
        if (selected->url[0]) {
            strncpy(job->url, selected->url, sizeof(job->url) - 1);
            job->url[sizeof(job->url) - 1] = 0;
        }
        if (selected->model[0]) {
            strncpy(job->model, selected->model, sizeof(job->model) - 1);
            job->model[sizeof(job->model) - 1] = 0;
        }
        if (selected->proxy[0]) {
            strncpy(job->proxy, selected->proxy, sizeof(job->proxy) - 1);
            job->proxy[sizeof(job->proxy) - 1] = 0;
        }
        job->profile_proxy_mode = selected->proxy_mode;
    }
    if (selected && !_stricmp(selected->provider,"agent7xp")) {
        strcpy(job->model, profile_model(u->cfg,selected,u->cfg->active_tier));
    } else if (tier && tier->model[0]) {
        strncpy(job->model, tier->model, sizeof(job->model) - 1);
        job->model[sizeof(job->model) - 1] = 0;
    }
    if (!key || !*key) {
        ui_add_message(u, MSG_INFO, "Ключ не задан. Показываю настройки Windows без обращения к провайдеру.");
        free_probe_job(job);
        start_tool_job(u, "network", NULL);
        return;
    }
    job->key = xstrdup(key);
    set_busy(u, 1);
    set_status(u, "Проверяю соединение...");
    h = CreateThread(NULL, 0, probe_thread, job, 0, &tid);
    if (!h) { free_probe_job(job); set_busy(u, 0); set_status(u, "Не удалось запустить проверку."); return; }
    u->probe_thread = h;
}

/* ---------------- отправка ---------------- */

void ui_submit_text(UI *u, const char *text)
{
    if (!u || !text || !*text) return;
    if (agent_busy(u->agent) || InterlockedCompareExchange(&u->busy, 1, 1)) {
        set_status(u, "Агент занят — дождитесь ответа или нажмите «Стоп».");
        return;
    }
    ui_add_message(u, MSG_USER, text);
    set_busy(u, 1);
    set_status(u, "Отправляю...");
    if (!agent_submit(u->agent, text)) { set_busy(u, 0); set_status(u, "Не удалось запустить агента."); }
}

static void send_from_input(UI *u)
{
    wchar_t *wbuf;
    char *u8;
    long len;
    GETTEXTEX gt;
    if (!u || !u->input || u->busy || agent_busy(u->agent)) return;
    len = (long)SendMessageW(u->input, WM_GETTEXTLENGTH, 0, 0);
    if (len <= 0) return;
    wbuf = (wchar_t *)xmalloc(((size_t)len + 2) * sizeof(wchar_t));
    memset(&gt, 0, sizeof(gt));
    gt.cb = (DWORD)(((size_t)len + 2) * sizeof(wchar_t));
    gt.flags = GT_DEFAULT; gt.codepage = 1200;
    len = (long)SendMessageW(u->input, EM_GETTEXTEX, (WPARAM)&gt, (LPARAM)wbuf);
    if (len <= 0) { xfree(wbuf); return; }
    for (long j = 0; j < len; ++j) if (wbuf[j] == L'\r') wbuf[j] = L'\n';
    wbuf[len] = 0;
    { long i = len; while (i > 0 && (wbuf[i-1] == L'\r' || wbuf[i-1] == L'\n' || wbuf[i-1] == L' ' || wbuf[i-1] == L'\t')) wbuf[--i] = 0; len = i; }
    if (len <= 0) { xfree(wbuf); return; }
    u8 = w_to_u8(wbuf);
    xfree(wbuf);
    if (!u8) return;
    SetWindowTextW(u->input, L"");
    SetFocus(u->input);
    ui_submit_text(u, u8);
    xfree(u8);
}

/* ---------------- настройки (заглушка) ---------------- */

/* ui_open_settings реализуется в ui_settings.c */

static void on_command(UI *u, int id)
{
    switch (id) {
    case ID_BTN_MORE: {
        RECT r;
        HMENU menu = CreatePopupMenu();
        GetWindowRect(GetDlgItem(u->hwnd, id), &r);
        AppendMenuW(menu, MF_STRING, ID_BTN_REPORT, L"Сохранить отчёт…");
        AppendMenuW(menu, MF_STRING, ID_BTN_DNS, L"Очистить кэш DNS…");
        if (!is_admin()) AppendMenuW(menu, MF_STRING, ID_BTN_ADMIN, L"Запустить от администратора…");
        AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
        AppendMenuW(menu, MF_STRING, ID_BTN_ABOUT, L"О программе");
        TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_TOPALIGN, r.left, r.bottom, 0, u->hwnd, NULL);
        DestroyMenu(menu);
        break;
    }
    case ID_BTN_SEND: send_from_input(u); break;
    case ID_BTN_SETTINGS: ui_open_settings(u); break;
    case ID_BTN_NET: start_probe(u); break;
    case ID_BTN_DIAG: start_tool_job(u, "quick_check", NULL); break;
    case ID_BTN_DRIVERS: start_tool_job(u, "devices", NULL); break;
    case ID_BTN_REPORT: start_tool_job(u, "health_report", NULL); break;
    case ID_BTN_DNS: start_tool_job(u, "net_flush_dns", NULL); break;
    case ID_BTN_CLEAR:
        if (agent_busy(u->agent)) break;
        agent_clear_history(u->agent);
        if (u->chat) SetWindowTextW(u->chat, L"");
        ui_add_message(u, MSG_INFO, "Чат очищен.");
        break;
    case ID_BTN_STOP:
        InterlockedExchange(&u->workers_stop, 1);
        agent_stop(u->agent);
        set_status(u, "Останавливаю...");
        break;
    case ID_BTN_ABOUT: show_about(u); break;
    case ID_BTN_ADMIN:
        if (relaunch_as_admin()) PostQuitMessage(0);
        else MessageBoxW(u->hwnd, L"Не удалось запросить права администратора.", L"Agent7XP", MB_OK | MB_ICONWARNING);
        break;
    default: break;
    }
}

static void on_agent_event(UI *u, WPARAM wParam, LPARAM lParam)
{
    AgentEventType t = (AgentEventType)wParam;
    char *text = (char *)lParam;
    switch (t) {
    case AE_STATUS: set_status(u, text ? text : ""); break;
    case AE_INFO: ui_add_message(u, MSG_INFO, text ? text : ""); break;
    case AE_PLAN: ui_add_message(u, MSG_PLAN, text ? text : ""); break;
    case AE_TOOL: ui_add_message(u, MSG_TOOL, text ? text : ""); break;
    case AE_TOOL_RESULT: ui_add_message(u, MSG_RESULT, text ? text : ""); break;
    case AE_ANSWER_BEGIN: ui_stream_begin(u); break;
    case AE_ANSWER_DELTA: ui_stream_delta(u, text ? text : ""); break;
    case AE_ANSWER_END: ui_stream_end(u, text ? text : ""); break;
    case AE_ERROR: ui_add_message(u, MSG_ERROR, text ? text : ""); break;
    case AE_DONE: set_busy(u, 0); set_status(u, text ? text : "Готов"); break;
    default: break;
    }
    xfree(text);
}

static void show_about(UI *u)
{
    Str s; wchar_t *w;
    if (!u) return;
    str_init(&s);
    str_addline(&s, "%s %s", APP_NAME, APP_VERSION);
    str_addline(&s, "ИИ-агент для диагностики и лечения ПК.");
    str_addline(&s, "Windows XP SP2+ / 7 / 8 / 10 / 11, один EXE.");
    str_addline(&s, "Права администратора: %s", is_admin() ? "есть" : "нет");
    { wchar_t *dir = cfg_path(L""); if (dir) { char *u8 = w_to_u8(dir); if (u8) { str_addline(&s, "Каталог данных: %s", u8); xfree(u8); } xfree(dir); } }
    str_addline(&s, "Провайдер: %s", u->cfg->api_url);
    str_addline(&s, "Модель: %s", u->cfg->model[0] ? u->cfg->model : DEFAULT_MODEL);
    w = u8_to_w(s.data ? s.data : "");
    MessageBoxW(u->hwnd, w ? w : L"", L"О программе", MB_OK | MB_ICONINFORMATION);
    xfree(w);
    str_free(&s);
}

static void layout(UI *u)
{
    RECT rc;
    int pad = 12, toolbar_h, input_h, y, lines;
    int k, bx, by, rows = 1, ww, hh;

    if (!u || !u->hwnd || !u->input || !u->status) return;
    GetClientRect(u->hwnd, &rc);
    ww = rc.right - rc.left; hh = rc.bottom - rc.top;
    if (ww <= 0 || hh <= 0) return;

    if (ww > 920) pad = (ww - 896) / 2;
    bx = pad; by = 10;
    for (k = 0; k < btn_count; k++) {
        HWND h = GetDlgItem(u->hwnd, btns[k].id);
        if (!h) continue;
        if (bx + btns[k].w > ww - pad && bx > pad) { bx = pad; by += 34; rows++; }
        if (btns[k].id == ID_BTN_SETTINGS) bx = ww-pad-btns[k].w;
        SetWindowPos(h, NULL, bx, by, btns[k].w, 30, SWP_NOZORDER | SWP_NOACTIVATE);
        bx += btns[k].w + 4;
    }
    toolbar_h = rows * 34 + 20;
    lines = (int)SendMessageW(u->input, EM_GETLINECOUNT, 0, 0);
    input_h = min(hh/3, max(48, 20 + min(6,lines) * (u->pt_chat*2+2)));
    y = hh - 34 - input_h;
    SetWindowPos(u->status,NULL,pad,hh-26,ww-2*pad-342,22,SWP_NOZORDER|SWP_NOACTIVATE);
    SetWindowPos(GetDlgItem(u->hwnd,ID_HINT),NULL,ww-pad-330,hh-26,330,22,SWP_NOZORDER|SWP_NOACTIVATE);
    SetWindowPos(u->progress,NULL,ww-pad-108,hh-26,108,16,SWP_NOZORDER|SWP_NOACTIVATE);
    SetWindowPos(u->input,NULL,pad,y,ww-2*pad-116,input_h,SWP_NOZORDER|SWP_NOACTIVATE);
    SetWindowPos(u->send_btn,NULL,ww-pad-108,hh-82,108,48,SWP_NOZORDER|SWP_NOACTIVATE);
    SetWindowPos(GetDlgItem(u->hwnd,ID_BTN_STOP),NULL,ww-pad-108,hh-82,108,48,SWP_NOZORDER|SWP_NOACTIVATE);
    SetWindowPos(u->chat,NULL,pad,toolbar_h,ww-2*pad,y-toolbar_h-12,SWP_NOZORDER|SWP_NOACTIVATE);
    RECT edit = {10, 10, ww-2*pad-145, input_h-6};
    SendMessageW(u->input, EM_SETRECT, 0, (LPARAM)&edit);
}

static LRESULT CALLBACK main_proc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    UI *u = (UI *)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    switch (msg) {
    case WM_CREATE: { CREATESTRUCTW *cs = (CREATESTRUCTW *)lParam; u = (UI *)cs->lpCreateParams; SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)u); u->hwnd = hwnd; return 0; }
    case WM_SIZE: if (u) layout(u); return 0;
    case WM_GETMINMAXINFO: { MINMAXINFO *mmi = (MINMAXINFO *)lParam; if (mmi) { mmi->ptMinTrackSize.x = 640; mmi->ptMinTrackSize.y = 440; } return 0; }
    case WM_ERASEBKGND: if (u && u->bg_brush) { RECT rc; GetClientRect(hwnd, &rc); FillRect((HDC)wParam, &rc, u->bg_brush); return 1; } break;
    case WM_CTLCOLORSTATIC: if (u && u->bg_brush) { SetTextColor((HDC)wParam, u->cfg->theme ? RGB(190,196,205) : RGB(83,94,110)); SetBkColor((HDC)wParam, u->chat_bg); return (LRESULT)u->bg_brush; } break;
    case WM_CTLCOLORBTN: if (u && u->bg_brush) { return (LRESULT)u->bg_brush; } break;
    case WM_COMMAND:
        if (u && LOWORD(wParam)==ID_INPUT && HIWORD(wParam)==EN_CHANGE) { layout(u); return 0; }
        if (u && HIWORD(wParam) == BN_CLICKED) { on_command(u, (int)LOWORD(wParam)); return 0; }
        break;
    case WM_APP_AGENT_EVENT: if (u) on_agent_event(u, wParam, lParam); else xfree((void *)lParam); return 0;
    case WM_APP_AGENT_CONFIRM: {
        AgentConfirmReq *req = (AgentConfirmReq *)lParam;
        int approved = 0;
        if (req) {
            if (u && !u->closing && !req->cancelled) {
                wchar_t *wt = u8_to_w(req->title ? req->title : "");
                wchar_t *wx = u8_to_w(req->text ? req->text : "");
                int r = MessageBoxW(hwnd, wx ? wx : L"", wt ? wt : L"Подтверждение",
                                    MB_YESNO | MB_ICONQUESTION | MB_SETFOREGROUND);
                approved = (r == IDYES) ? 1 : 0;
                xfree(wt); xfree(wx);
            }
            agent_confirm_complete(req, approved);
        }
        return 0;
    }
    case WM_APP_UI_TEXT: if (u) ui_add_message(u, (int)wParam, (char *)lParam); xfree((void *)lParam); return 0;
    case WM_APP_UI_STATUS: if (u) set_status(u, (char *)lParam); xfree((void *)lParam); return 0;
    case WM_APP_UI_BUSY: if (u) { set_busy(u, 0); set_status(u, "Готов"); } return 0;
    case WM_APP_UI_APPLY: if (u) ui_apply_look(u); return 0;
    case WM_CLOSE:
        if (u) {
            InterlockedExchange(&u->closing, 1);
            InterlockedExchange(&u->workers_stop, 1);
            agent_set_hwnd(u->agent, NULL);
            agent_stop(u->agent);
            cfg_save(u->cfg);
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    default: break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

UI *ui_create(HINSTANCE inst, Config *cfg, int show_admin_button)
{
    UI *u;
    WNDCLASSEXW wc;
    int i;

    u = (UI *)xcalloc(1, sizeof(UI));
    u->inst = inst;
    u->cfg = cfg;
    /* main старых сборок передавал инвертированный флаг. Решение должно
     * зависеть от реального токена: повышать права нужно только без admin. */
    (void)show_admin_button;
    show_admin_button = !is_admin();
    u->pt_chat = cfg->font_size > 0 ? cfg->font_size : 10;

    u->rich_lib = LoadLibraryW(L"msftedit.dll");
    if (u->rich_lib) wcscpy(u->rich_class, L"RICHEDIT50W");
    else { u->rich_lib = LoadLibraryW(L"riched20.dll"); wcscpy(u->rich_class, L"RichEdit20W"); }

    u->font_ui = make_font((os_major() >= 6) ? L"Segoe UI" : L"Tahoma", u->pt_chat > 11 ? 11 : u->pt_chat, 0);
    u->font_chat = make_font(os_major() >= 6 ? L"Segoe UI" : L"Tahoma", u->pt_chat, 0);
    u->agent = agent_create(NULL, cfg);
    if (u->agent) agent_set_hwnd(u->agent, NULL);   /* навяжем после создания окна */

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = main_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)32);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"Agent7XPMain";
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(NULL, (LPCWSTR)32);
    wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);

    u->hwnd = CreateWindowExW(0, wc.lpszClassName, L"Agent7XP — Помощник Windows",
                              WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                              CW_USEDEFAULT, CW_USEDEFAULT, 980, 700, NULL, NULL, inst, u);
    if (!u->hwnd) { ui_destroy(u); return NULL; }
    if (u->agent) agent_set_hwnd(u->agent, u->hwnd);
    SendMessageW(u->hwnd, WM_SETFONT, (WPARAM)u->font_ui, TRUE);

    for (i = 0; i < btn_count; i++) {
        if (btns[i].id == ID_BTN_ADMIN && !show_admin_button) continue;
        HWND h = CreateWindowExW(0, L"BUTTON", btns[i].text, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_FLAT,
                                 0, 0, btns[i].w, 26, u->hwnd, (HMENU)(INT_PTR)btns[i].id, inst, NULL);
        if (h) SendMessageW(h, WM_SETFONT, (WPARAM)u->font_ui, TRUE);
    }

    u->chat = CreateWindowExW(0, u->rich_class, L"",
                              WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_NOHIDESEL,
                              0, 0, 100, 100, u->hwnd, (HMENU)(INT_PTR)ID_CHAT, inst, NULL);
    if (u->chat) SendMessageW(u->chat, EM_EXLIMITTEXT, 0, (LPARAM)0x7FFFFFFE);

    u->input = CreateWindowExW(WS_EX_CLIENTEDGE, u->rich_class, L"",
                               WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL,
                               0, 0, 100, 60, u->hwnd, (HMENU)(INT_PTR)ID_INPUT, inst, NULL);
    if (u->input) {
        SendMessageW(u->input, EM_EXLIMITTEXT, 0, (LPARAM)32768);
        SendMessageW(u->input, EM_SETEVENTMASK, 0, ENM_CHANGE);
    }
    CreateWindowExW(0,L"BUTTON",L"Стоп",WS_CHILD|BS_PUSHBUTTON,0,0,108,48,u->hwnd,(HMENU)(INT_PTR)ID_BTN_STOP,inst,NULL);
    CreateWindowExW(0,L"STATIC",L"Enter — отправить    Shift+Enter — перенос",WS_CHILD|WS_VISIBLE|SS_RIGHT,
                    0,0,330,22,u->hwnd,(HMENU)(INT_PTR)ID_HINT,inst,NULL);

    u->send_btn = CreateWindowExW(0, L"BUTTON", L"Отправить", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_FLAT,
                                  0, 0, 90, 26, u->hwnd, (HMENU)(INT_PTR)ID_BTN_SEND, inst, NULL);
    if (u->send_btn) SendMessageW(u->send_btn, WM_SETFONT, (WPARAM)u->font_ui, TRUE);

    u->status = CreateWindowExW(0, L"STATIC", L"Готов", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_ENDELLIPSIS,
                                0, 0, 100, 20, u->hwnd, (HMENU)(INT_PTR)ID_STATUS, inst, NULL);
    if (u->status) SendMessageW(u->status, WM_SETFONT, (WPARAM)u->font_ui, TRUE);

    u->progress = CreateWindowExW(0, L"msctls_progress32", L"", WS_CHILD | PBS_SMOOTH,
                                  0, 0, 110, 16, u->hwnd, (HMENU)(INT_PTR)ID_PROGRESS, inst, NULL);
    if (u->progress) { SendMessageW(u->progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100)); ShowWindow(u->progress, SW_HIDE); }

    apply_colors(u);
    EnumChildWindows(u->hwnd, set_child_font, (LPARAM)u->font_ui);
    if (u->chat) SendMessageW(u->chat, WM_SETFONT, (WPARAM)u->font_chat, TRUE);
    if (u->input) SendMessageW(u->input, WM_SETFONT, (WPARAM)u->font_chat, TRUE);
    set_busy(u, 0);
    layout(u);
    g_ui = u;
    return u;
}

void ui_show(UI *u, int cmd_show) { if (u && u->hwnd) { ShowWindow(u->hwnd, cmd_show); UpdateWindow(u->hwnd); if (u->input) SetFocus(u->input); } }

void ui_hwnd_PROXY_REMOVED(UI *u) { (void)u; }

void ui_apply_look(UI *u)
{
    HFONT new_ui, new_chat;
    if (!u) return;
    u->pt_chat = u->cfg->font_size > 0 ? u->cfg->font_size : 10;
    new_ui = make_font((os_major() >= 6) ? L"Segoe UI" : L"Tahoma",
                       u->pt_chat > 11 ? 11 : u->pt_chat, 0);
    new_chat = make_font(os_major() >= 6 ? L"Segoe UI" : L"Tahoma", u->pt_chat, 0);
    if (new_ui) {
        if (u->font_ui) DeleteObject(u->font_ui);
        u->font_ui = new_ui;
    }
    if (new_chat) {
        if (u->font_chat) DeleteObject(u->font_chat);
        u->font_chat = new_chat;
    }
    if (u->hwnd) {
        SendMessageW(u->hwnd, WM_SETFONT, (WPARAM)u->font_ui, TRUE);
        EnumChildWindows(u->hwnd, set_child_font, (LPARAM)u->font_ui);
    }
    if (u->chat) SendMessageW(u->chat, WM_SETFONT, (WPARAM)u->font_chat, TRUE);
    if (u->input) SendMessageW(u->input, WM_SETFONT, (WPARAM)u->font_chat, TRUE);
    apply_colors(u);
    layout(u);
}

int ui_handle_key(UI *u, const MSG *msg)
{
    if (!u || msg->hwnd != u->input || msg->message != WM_KEYDOWN ||
        msg->wParam != VK_RETURN || (GetKeyState(VK_SHIFT) & 0x8000)) return 0;
    if (!(msg->lParam & (1L<<30))) send_from_input(u);
    return 1;
}

void ui_destroy(UI *u)
{
    if (!u) return;
    InterlockedExchange(&u->closing, 1);
    InterlockedExchange(&u->workers_stop, 1);
    if (u->agent) {
        agent_set_hwnd(u->agent, NULL);
        agent_stop(u->agent);
    }
    /* UI остаётся живым, пока workers используют его и Agent confirmations. */
    wait_ui_worker(&u->tool_thread);
    wait_ui_worker(&u->probe_thread);
    if (u->agent) agent_destroy(u->agent);
    str_free(&u->stream_text);
    if (u->hwnd && IsWindow(u->hwnd)) DestroyWindow(u->hwnd);
    if (u->font_ui) DeleteObject(u->font_ui);
    if (u->font_chat) DeleteObject(u->font_chat);
    if (u->bg_brush) DeleteObject(u->bg_brush);
    if (u->rich_lib) FreeLibrary(u->rich_lib);
    xfree(u);
    g_ui = NULL;
}
