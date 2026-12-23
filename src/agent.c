/* Agent7XP — агентский цикл.
 *
 * Модель отвечает одним JSON-объектом вида {"action":"имя","параметры":...}.
 * Агент выполняет действие, возвращает результат и повторяет цикл, пока не
 * получит {"action":"final","text":"..."}.
 *
 * Работает в отдельном потоке; окну шлёт события через PostMessage. */
#include "agent.h"

#include "util.h"
#include "json.h"
#include "net.h"
#include "tools.h"
#include "app.h"

#include <string.h>
#include <stdio.h>

#define MAX_TOOL_RESULT   6000
#define MAX_HISTORY       64
#define API_TIMEOUT_MS    180000
#define MAX_STEPS_LIMIT   40
#define RETRY_DELAY_MS    1200

/* Сообщение для модели. */
typedef struct {
    const char *role;
    char       *content;   /* владеет памятью */
} TurnMsg;

static char *build_body(Config *cfg, const char *model, TurnMsg *msgs, size_t n,
                        int stream);

/* ---------------- состояние ---------------- */

typedef struct {
    char *role;
    char *content;
} HistMsg;

typedef struct {
    char        label[64];
    const char *url;
    const char *key;
    const char *model;
    int         proxy_mode;   /* -1 = общие настройки */
    const char *proxy;
} ApiProfile;

typedef struct {
    Agent *a;
    int    approved;
} ToolConfirmGate;

struct Agent {
    HWND            hwnd;
    Config         *cfg;
    HANDLE          thread;
    volatile LONG   busy;
    volatile LONG   stop;
    CRITICAL_SECTION cs;
    HistMsg        *hist;
    size_t          hist_n;
    size_t          hist_cap;
    char           *pending;
    AgentConfirmReq *confirms;
};

/* ---------------- события в окно ---------------- */

static void post_text(Agent *a, AgentEventType t, const char *utf8)
{
    char *copy;
    if (!a || !a->hwnd) return;
    copy = utf8 ? xstrdup(utf8) : NULL;
    if (!PostMessageW(a->hwnd, WM_APP_AGENT_EVENT, (WPARAM)t, (LPARAM)copy))
        xfree(copy);
}

static void post_fmt(Agent *a, AgentEventType t, const char *fmt, ...)
{
    va_list ap;
    char buf[2048];
    int n;
    va_start(ap, fmt);
    n = _vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(buf)) {
        buf[sizeof(buf) - 1] = 0;
    } else {
        buf[n] = 0;
    }
    post_text(a, t, buf);
}

static void net_progress(const char *stage, void *ud)
{
    post_text((Agent *)ud, AE_STATUS, stage);
}

static void agent_confirm_release(AgentConfirmReq *req)
{
    Agent *a;
    AgentConfirmReq **p;

    if (!req || InterlockedDecrement(&req->refs) != 0) return;
    a = (Agent *)req->owner;
    if (a) {
        EnterCriticalSection(&a->cs);
        p = &a->confirms;
        while (*p && *p != req) p = &(*p)->next;
        if (*p == req) *p = req->next;
        LeaveCriticalSection(&a->cs);
    }
    if (req->event) CloseHandle(req->event);
    xfree(req->title);
    xfree(req->text);
    xfree(req);
}

void agent_confirm_complete(AgentConfirmReq *req, int approved)
{
    if (!req) return;
    if (!req->cancelled) req->result = approved ? 1 : 0;
    if (req->event) SetEvent(req->event);
    agent_confirm_release(req);       /* ссылка окна; после этого req нельзя читать */
}

/* Подтверждение опасного действия: спрашиваем у окна. Запрос имеет отдельные
 * ссылки рабочего потока и окна, поэтому отмена не создаёт UAF в queued message. */
int agent_confirm_request(Agent *a, const char *title, const char *text)
{
    return a ? agent_confirm_local(a, title, text, &a->stop) : 0;
}

int agent_confirm_local(Agent *a, const char *title, const char *text, volatile LONG *stop)
{
    AgentConfirmReq *req;
    HWND hwnd;
    DWORD w;
    int res = 0;

    if (!a || !a->hwnd || !stop || *stop) return 0;
    hwnd = a->hwnd;

    req = (AgentConfirmReq *)xcalloc(1, sizeof(*req));
    req->title = xstrdup(title ? title : "Подтверждение");
    req->text  = xstrdup(text ? text : "");
    req->event = CreateEventW(NULL, TRUE, FALSE, NULL);
    req->result = 0;
    req->refs = 1;                    /* ссылка этого рабочего потока */
    req->owner = a;

    if (!req->event) {
        xfree(req->title);
        xfree(req->text);
        xfree(req);
        return 0;
    }

    EnterCriticalSection(&a->cs);
    req->next = a->confirms;
    a->confirms = req;
    LeaveCriticalSection(&a->cs);

    InterlockedIncrement(&req->refs); /* ссылка queued window message */
    if (*stop || !PostMessageW(hwnd, WM_APP_AGENT_CONFIRM, 0, (LPARAM)req)) {
        InterlockedExchange(&req->cancelled, 1);
        agent_confirm_complete(req, 0);
    }

    w = WaitForSingleObject(req->event, 600000);
    if (w == WAIT_OBJECT_0 && !req->cancelled && !*stop) res = req->result;
    if (w != WAIT_OBJECT_0) InterlockedExchange(&req->cancelled, 1);
    agent_confirm_release(req);       /* ссылка рабочего потока */
    return res;
}

static int agent_confirm_cb(const char *title, const char *text, void *ud)
{
    return agent_confirm_request((Agent *)ud, title, text);
}

/* ---------------- история ---------------- */

static void hist_add(Agent *a, const char *role, const char *content)
{
    if (!a || !role || !content) return;
    EnterCriticalSection(&a->cs);
    if (a->hist_n == a->hist_cap) {
        size_t cap = a->hist_cap ? a->hist_cap * 2 : 16;
        a->hist = (HistMsg *)xrealloc(a->hist, cap * sizeof(HistMsg));
        a->hist_cap = cap;
    }
    a->hist[a->hist_n].role = xstrdup(role);
    a->hist[a->hist_n].content = xstrdup(content);
    a->hist_n++;
    LeaveCriticalSection(&a->cs);
}

void agent_clear_history(Agent *a)
{
    size_t i;
    if (!a) return;
    EnterCriticalSection(&a->cs);
    for (i = 0; i < a->hist_n; i++) {
        xfree(a->hist[i].role);
        xfree(a->hist[i].content);
    }
    a->hist_n = 0;
    LeaveCriticalSection(&a->cs);
}

static size_t hist_snapshot(Agent *a, HistMsg **out, size_t max)
{
    size_t i, n, start;
    HistMsg *copy;
    EnterCriticalSection(&a->cs);
    n = a->hist_n;
    start = (n > max) ? (n - max) : 0;
    copy = (HistMsg *)xcalloc(n - start + 1, sizeof(HistMsg));
    for (i = start; i < n; i++) {
        copy[i - start].role = xstrdup(a->hist[i].role);
        copy[i - start].content = xstrdup(a->hist[i].content);
    }
    n = n - start;
    LeaveCriticalSection(&a->cs);
    *out = copy;
    return n;
}

static void hist_free_copy(HistMsg *m, size_t n)
{
    size_t i;
    if (!m) return;
    for (i = 0; i < n; i++) {
        xfree(m[i].role);
        xfree(m[i].content);
    }
    xfree(m);
}

/* ---------------- системный промпт ---------------- */

static void append_pc_context(Str *out)
{
    /* Короткая справка о ПК: версия ОС, архитектура, права. */
    OSVERSIONINFOEXW osvi;
    typedef LONG (WINAPI *RtlGetVersionFn)(PRTL_OSVERSIONINFOW);
    HMODULE ntdll;
    RtlGetVersionFn fn = NULL;
    wchar_t comp[MAX_COMPUTERNAME_LENGTH + 1];
    DWORD clen = MAX_COMPUTERNAME_LENGTH + 1;

    ZeroMemory(&osvi, sizeof(osvi));
    osvi.dwOSVersionInfoSize = sizeof(osvi);

    ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll) fn = (RtlGetVersionFn)(void *)GetProcAddress(ntdll, "RtlGetVersion");
    if (fn) {
        fn((PRTL_OSVERSIONINFOW)&osvi);
    } else {
        OSVERSIONINFOW v;
        ZeroMemory(&v, sizeof(v));
        v.dwOSVersionInfoSize = sizeof(v);
        GetVersionExW(&v);
        osvi.dwMajorVersion = v.dwMajorVersion;
        osvi.dwMinorVersion = v.dwMinorVersion;
        osvi.dwBuildNumber = v.dwBuildNumber;
        osvi.wServicePackMajor = 0;
    }

    str_addline(out, "- Windows %lu.%lu (сборка %lu), пакет обновлений %u",
                (unsigned long)osvi.dwMajorVersion,
                (unsigned long)osvi.dwMinorVersion,
                (unsigned long)osvi.dwBuildNumber,
                (unsigned)osvi.wServicePackMajor);
    str_addline(out, "- Архитектура: %s",
                (sizeof(void *) == 4) ? "32-разрядная" : "64-разрядная");
    str_addline(out, "- Права администратора: %s", is_admin() ? "есть" : "нет");
    if (GetComputerNameW(comp, &clen)) {
        char *u8 = w_to_u8(comp);
        if (u8) {
            str_addline(out, "- Имя компьютера: %s", u8);
            xfree(u8);
        }
    }
    {
        char stamp[32];
        now_stamp(stamp, sizeof(stamp));
        str_addline(out, "- Текущее время: %s", stamp);
    }
}

static char *build_system_prompt(void)
{
    Str s;
    str_init(&s);

    str_addline(&s,
        "Ты — Agent7XP, системный ИИ-агент для диагностики и лечения компьютеров "
        "на Windows. Твоя задача — находить причины проблем, проверять драйверы, "
        "службы, диск и сеть, помогать с установкой драйверов на старых ПК "
        "(Windows XP, 7, 10, 11).");
    str_addline(&s, "");
    str_addline(&s, "ПРАВИЛА РАБОТЫ:");
    str_addline(&s, "1. Отвечай ТОЛЬКО одним JSON-объектом, без markdown и без "
                    "пояснений до или после него.");
    str_addline(&s, "2. Одно действие за один ответ. Сначала собери факты, "
                    "потом делай выводы и только затем лечи.");
    str_addline(&s, "3. Чтобы ответить пользователю, верни "
                    "{\"action\":\"final\",\"text\":\"текст ответа\"}. "
                    "В text — обычный текст, можно с переносами строк.");
    str_addline(&s, "4. Чтобы показать план, верни "
                    "{\"action\":\"think\",\"text\":\"краткий план\"}.");
    str_addline(&s, "5. Если действие вернуло ошибку — попробуй другой способ, "
                    "не повторяй то же самое.");
    str_addline(&s, "6. Перед лечением (установка драйвера, сброс сети, чистка) "
                    "создай точку восстановления (restore_point), если она "
                    "поддерживается системой.");
    str_addline(&s, "7. Никогда не выполняй format, del /s, shutdown, "
                    "переустановку системы и подобное без прямой просьбы "
                    "пользователя.");
    str_addline(&s, "8. Учитывай версию Windows: на XP нет pnputil, wevtutil, "
                    "dism и современного netsh — выбирай команды, доступные "
                    "на этой ОС.");
    str_addline(&s, "9. Пути в JSON экранируй двойными обратными слешами: "
                    "\"C:\\\\Drivers\\\\setup.inf\".");
    str_addline(&s, "10. Если пользователь просто общается или задаёт вопрос, "
                    "не требующий инструментов, — отвечай через final и не "
                    "вызывай действия.");
    str_addline(&s, "11. Не выдумывай результаты: если данных нет — собери их "
                    "действием.");
    str_addline(&s, "12. Объясняй пользователю простыми словами, что нашёл и "
                    "что делаешь. Опасные действия выполняй только когда это "
                    "действительно нужно.");
    str_addline(&s, "13. Если для действия нужны права администратора, а их нет — "
                    "скажи пользователю, что программу нужно запустить от имени "
                    "администратора.");
    str_addline(&s, "");
    str_addline(&s, "СВЕДЕНИЯ ОБ ЭТОМ ПК:");
    append_pc_context(&s);

    tools_prompt_section(&s);

    return str_take(&s);
}

/* ---------------- разбор потока SSE ---------------- */

typedef struct {
    Str    raw;        /* всё тело ответа */
    Str    content;    /* накопленный текст ответа модели */
    size_t pos;        /* начало необработанной строки в raw */
    int    is_sse;
    int    done;
    int    have_data;
} StreamState;

static void stream_init(StreamState *st)
{
    memset(st, 0, sizeof(*st));
    str_init(&st->raw);
    str_init(&st->content);
    st->pos = 0;
    st->is_sse = -1;   /* ещё не определено */
}

static void stream_free(StreamState *st)
{
    str_free(&st->raw);
    str_free(&st->content);
}

/* Достаёт текст из одного SSE-пакета. */
static void sse_take_delta(const char *payload, StreamState *st)
{
    JVal *root;
    const JVal *choices, *c0, *delta;
    const char *content;
    char err[128];

    root = json_parse_str(payload, err, sizeof(err));
    if (!root) return;

    choices = json_get(root, "choices");
    c0 = json_at(choices, 0);
    if (c0) {
        delta = json_get(c0, "delta");
        content = json_get_str(delta, "content", NULL);
        if (!content) {
            const JVal *msg = json_get(c0, "message");
            content = json_get_str(msg, "content", NULL);
        }
        if (!content) {
            const JVal *txt = json_get(c0, "text");
            content = json_str(txt, NULL);
        }
        if (content) {
            str_addz(&st->content, content);
            st->have_data = 1;
        }
    }
    json_free(root);
}

static void sse_process_line(StreamState *st, const char *line, size_t len)
{
    const char *p = line;
    size_t n = len;

    while (n > 0 && (*p == ' ' || *p == '\t')) { p++; n--; }
    while (n > 0 && (p[n - 1] == '\r' || p[n - 1] == ' ' || p[n - 1] == '\t')) n--;
    if (n == 0) return;

    if (n < 5 || strncmp(p, "data:", 5) != 0) return;   /* event:, id:, комментарии */
    p += 5;
    n -= 5;
    while (n > 0 && (*p == ' ' || *p == '\t')) { p++; n--; }
    if (n == 0) return;

    if (n >= 6 && strncmp(p, "[DONE]", 6) == 0) { st->done = 1; return; }

    {
        char *tmp = xstrndup(p, n);
        sse_take_delta(tmp, st);
        xfree(tmp);
    }
}

static void stream_feed(StreamState *st, const char *data, size_t len)
{
    size_t i;

    if (!data || len == 0) return;
    str_add(&st->raw, data, len);

    if (st->is_sse < 0) {
        /* определяем формат по первым байтам */
        const char *p = st->raw.data ? st->raw.data : "";
        while (*p == ' ' || *p == '\r' || *p == '\n' || *p == '\t') p++;
        st->is_sse = (*p == '{') ? 0 : 1;
    }
    if (st->is_sse == 0) return;   /* обычный JSON — разберём целиком в конце */

    for (i = st->pos; i < st->raw.len; i++) {
        if (st->raw.data[i] == '\n') {
            sse_process_line(st, st->raw.data + st->pos, i - st->pos);
            st->pos = i + 1;
            if (st->done) break;
        }
    }
}

static void stream_finish(StreamState *st)
{
    if (st->is_sse == 1 && st->pos < st->raw.len && !st->done) {
        sse_process_line(st, st->raw.data + st->pos, st->raw.len - st->pos);
        st->pos = st->raw.len;
    }
}

/* ---------------- извлечение текста final для потокового вывода ---------------- */

/* Декодирует JSON-строку, начиная с позиции p (сразу после открывающей кавычки).
 * Останавливается на закрывающей кавычке или на конце буфера. */
static void json_string_prefix(const char *p, const char *end, Str *out)
{
    while (p < end) {
        char c = *p++;
        if (c == '"') return;
        if (c != '\\') { str_addch(out, c); continue; }
        if (p >= end) return;                    /* неполная escape-последовательность */
        c = *p++;
        switch (c) {
        case 'n': str_addch(out, '\n'); break;
        case 't': str_addch(out, '\t'); break;
        case 'r': str_addch(out, '\r'); break;
        case 'b': str_addch(out, '\b'); break;
        case 'f': str_addch(out, '\f'); break;
        case '"': str_addch(out, '"'); break;
        case '\\': str_addch(out, '\\'); break;
        case '/': str_addch(out, '/'); break;
        case 'u': {
            unsigned cp = 0;
            int i;
            if (end - p < 4) return;              /* неполный \uXXXX */
            for (i = 0; i < 4; i++) {
                char h = p[i];
                cp <<= 4;
                if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
                else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
                else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
                else return;
            }
            p += 4;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                unsigned lo = 0;
                if (end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                    int k;
                    for (k = 0; k < 4; k++) {
                        char h = p[2 + k];
                        lo <<= 4;
                        if (h >= '0' && h <= '9') lo |= (unsigned)(h - '0');
                        else if (h >= 'a' && h <= 'f') lo |= (unsigned)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') lo |= (unsigned)(h - 'A' + 10);
                        else { lo = 0xDC00; break; }
                    }
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        p += 6;
                    } else {
                        cp = 0xFFFD;
                    }
                } else {
                    cp = 0xFFFD;
                }
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                cp = 0xFFFD;
            }
            /* UTF-8 */
            if (cp < 0x80) {
                str_addch(out, (char)cp);
            } else if (cp < 0x800) {
                str_addch(out, (char)(0xC0 | (cp >> 6)));
                str_addch(out, (char)(0x80 | (cp & 0x3F)));
            } else if (cp < 0x10000) {
                str_addch(out, (char)(0xE0 | (cp >> 12)));
                str_addch(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
                str_addch(out, (char)(0x80 | (cp & 0x3F)));
            } else {
                str_addch(out, (char)(0xF0 | (cp >> 18)));
                str_addch(out, (char)(0x80 | ((cp >> 12) & 0x3F)));
                str_addch(out, (char)(0x80 | ((cp >> 6) & 0x3F)));
                str_addch(out, (char)(0x80 | (cp & 0x3F)));
            }
            break;
        }
        default:
            str_addch(out, c);
            break;
        }
    }
}

/* Проверяет, что в буфере уже есть действие final, и декодирует префикс поля
 * text. Возвращает 1, если текст найден (и он непустой либо уже закрыт). */
static int final_text_prefix(const char *buf, Str *out)
{
    const char *act, *q, *end;
    size_t len;

    if (!buf) return 0;
    len = strlen(buf);
    end = buf + len;

    act = strstr(buf, "\"action\"");
    if (!act) return 0;
    q = act + 8;
    while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
    if (q >= end || *q != ':') return 0;
    q++;
    while (q < end && (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')) q++;
    if (q >= end || *q != '"') return 0;
    q++;
    if ((size_t)(end - q) < 5) return 0;                 /* ещё не дописано */
    if (strncmp(q, "final", 5) != 0) return 0;

    /* ищем поле text */
    {
        const char *t = strstr(buf, "\"text\"");
        if (!t) return 0;
        t += 6;
        while (t < end && (*t == ' ' || *t == '\t' || *t == '\r' || *t == '\n')) t++;
        if (t >= end || *t != ':') return 0;
        t++;
        while (t < end && (*t == ' ' || *t == '\t' || *t == '\r' || *t == '\n')) t++;
        if (t >= end || *t != '"') return 0;
        t++;
        json_string_prefix(t, end, out);
    }
    return 1;
}

/* Похоже ли содержимое на обычный текст, а не на JSON. */
static int looks_like_prose(const char *buf)
{
    size_t len;
    if (!buf) return 0;
    len = strlen(buf);
    if (len < 24) return 0;
    if (strchr(buf, '{')) return 0;
    if (strstr(buf, "\"action\"")) return 0;
    return 1;
}

/* ---------------- обращение к модели ---------------- */

typedef struct {
    Agent       *a;
    StreamState  st;
    int          emit;        /* 1 = уже начали выдавать ответ в чат */
    int          prose;       /* 1 = выдаём как обычный текст */
    size_t       emitted;     /* сколько байт уже отправлено */
} CallCtx;

static void call_stream_cb(const char *data, size_t len, void *ud)
{
    CallCtx *cc = (CallCtx *)ud;
    Str tmp;
    const char *text = NULL;
    size_t tlen = 0;

    stream_feed(&cc->st, data, len);

    if (!cc->emit) {
        str_init(&tmp);
        if (final_text_prefix(cc->st.content.data, &tmp)) {
            cc->emit = 1;
            cc->prose = 0;
            post_text(cc->a, AE_ANSWER_BEGIN, NULL);
        } else if (looks_like_prose(cc->st.content.data)) {
            cc->emit = 1;
            cc->prose = 1;
            post_text(cc->a, AE_ANSWER_BEGIN, NULL);
        }
        str_free(&tmp);
    }

    if (!cc->emit) return;

    if (cc->prose) {
        text = cc->st.content.data ? cc->st.content.data : "";
        tlen = cc->st.content.len;
    } else {
        str_init(&tmp);
        if (final_text_prefix(cc->st.content.data, &tmp)) {
            text = tmp.data ? tmp.data : "";
            tlen = tmp.len;
        }
    }

    if (text && tlen > cc->emitted) {
        char *piece = xstrndup(text + cc->emitted, tlen - cc->emitted);
        post_text(cc->a, AE_ANSWER_DELTA, piece);
        xfree(piece);
        cc->emitted = tlen;
    }
    if (!cc->prose) str_free(&tmp);
}

/* Добавляет профиль из записи хранилища. */
static void add_profile_from_key(ApiProfile *out, int *n, int max,
                                 const KeyEntry *k, Config *cfg)
{
    if (*n >= max) return;
    _snprintf(out[*n].label, sizeof(out[*n].label), "%s", k->label);
    out[*n].url = (k->url[0]) ? k->url : cfg->api_url;
    out[*n].key = k->secret;
    out[*n].model = profile_model(cfg, k, cfg->active_tier);
    /* KeyEntry.proxy_mode == 0 означает наследование, а не авто-подключение. */
    out[*n].proxy_mode = (k->proxy_mode == 1 || k->proxy_mode == 2)
                             ? k->proxy_mode : -1;
    out[*n].proxy = (k->proxy[0]) ? k->proxy : NULL;
    (*n)++;
}

/* Собирает список попыток подключения для выбранного режима маршрутизации:
 * сначала основной профиль режима (столько раз, сколько задано retries),
 * затем встроенный ключ и остальные профили как запасные. */
static int build_profiles(Config *cfg, int tier_idx, ApiProfile *out, int max)
{
    int n = 0;
    int i, j, cnt;
    int tier_retries;
    const Tier *t = NULL;
    const char *tier_model = NULL;
    const char *bk = builtin_key();

    if (tier_idx >= 0 && tier_idx < TIER_COUNT) t = &cfg->tiers[tier_idx];
    if (t && t->enabled && t->model[0]) tier_model = t->model;
    tier_retries = (t && t->enabled) ? t->retries : 1;
    if (tier_retries < 1) tier_retries = 1;
    if (tier_retries > 5) tier_retries = 5;

    cnt = keys_count();

    /* 1) основной профиль режима */
    if (t && t->enabled && t->profile >= 0 && t->profile < cnt) {
        const KeyEntry *k = keys_at(t->profile);
        if (k && k->secret && *k->secret) {
            for (j = 0; j < (!_stricmp(k->provider, "agent7xp") ? 1 : tier_retries); j++)
                add_profile_from_key(out, &n, max, k, cfg);
        }
    }

    /* 2) встроенный ключ. В auto-режиме retries применяются к первому
     * автоматически выбранному кандидату, а не игнорируются. */
    if (bk && *bk && n < max) {
        int r = (t && t->enabled && n == 0) ? tier_retries : 1;
        for (j = 0; j < r && n < max; j++) {
            _snprintf(out[n].label, sizeof(out[n].label), "%s", "встроенный ключ");
            out[n].url = (builtin_key_url() && *builtin_key_url())
                             ? builtin_key_url() : cfg->api_url;
            out[n].key = bk;
            out[n].model = tier_model ? tier_model : cfg->model;
            out[n].proxy_mode = -1;
            out[n].proxy = NULL;
            n++;
        }
    }

    /* 3) остальные профили — по одному разу */
    for (i = 0; i < cnt && n < max; i++) {
        const KeyEntry *k = keys_at(i);
        int r, j;
        if (!k || !k->secret || !*k->secret) continue;
        if (t && t->enabled && t->profile == i) continue;   /* уже добавлен выше */
        r = (t && t->enabled && n == 0) ? tier_retries : 1;
        if (!_stricmp(k->provider, "agent7xp")) r = 1;
        for (j = 0; j < r && n < max; j++)
            add_profile_from_key(out, &n, max, k, cfg);
    }
    return n;
}

static int effective_proxy_mode(int profile_mode, const Config *cfg)
{
    if (profile_mode == 1 || profile_mode == 2) return profile_mode;
    return cfg ? cfg->proxy_mode : 0;
}

static const char *effective_proxy(int profile_mode, const char *profile_proxy,
                                   const Config *cfg)
{
    if (profile_mode == 2 && profile_proxy && *profile_proxy) return profile_proxy;
    return (cfg && cfg->proxy[0]) ? cfg->proxy : NULL;
}

static char *build_headers(const char *key)
{
    Str h;
    str_init(&h);
    str_addz(&h, "Content-Type: application/json\r\n");
    str_addz(&h, "Accept: application/json\r\n");
    str_addf(&h, "Authorization: Bearer %s\r\n", key ? key : "");
    return str_take(&h);
}

static void free_headers(char *headers)
{
    if (!headers) return;
    secure_zero(headers, strlen(headers));
    xfree(headers);
}

/* Извлекает текст ответа из обычного (не потокового) JSON-ответа. */
static char *extract_content_from_json(const char *body)
{
    JVal *root;
    const JVal *choices, *c0, *msg;
    const char *content = NULL;
    char *res = NULL;
    char err[128];

    root = json_parse_str(body, err, sizeof(err));
    if (!root) return NULL;

    choices = json_get(root, "choices");
    c0 = json_at(choices, 0);
    if (c0) {
        msg = json_get(c0, "message");
        content = json_get_str(msg, "content", NULL);
        if (!content) content = json_get_str(c0, "text", NULL);
    }
    if (content) res = xstrdup(content);
    json_free(root);
    return res;
}

/* Пытается достать сообщение об ошибке из тела ответа. */
static char *extract_error_message(const char *body)
{
    JVal *root;
    const JVal *err;
    const char *msg = NULL;
    char *res = NULL;
    char e[128];

    if (!body || !*body) return NULL;
    root = json_parse_str(body, e, sizeof(e));
    if (!root) {
        /* тело не JSON — вернём начало как есть */
        return xstrndup(body, strlen(body) > 400 ? 400 : strlen(body));
    }
    err = json_get(root, "error");
    if (err) {
        msg = json_get_str(err, "message", NULL);
        if (!msg) msg = json_str(err, NULL);
    }
    if (!msg) msg = json_get_str(root, "message", NULL);
    if (!msg) msg = json_get_str(root, "detail", NULL);
    if (msg) res = xstrdup(msg);
    json_free(root);
    return res;
}

/* Один запрос к модели. Возвращает malloc-строку с текстом ответа модели
 * либо NULL (тогда в err — описание ошибки по-русски). */
static char *api_call_once(Agent *a, const ApiProfile *pf, const char *body,
                           CallCtx *cc, char *err, size_t errlen)
{
    NetRequest req;
    NetResponse resp;
    char *headers;
    char *content = NULL;

    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));

    headers = build_headers(pf->key);

    req.url = pf->url;
    req.method = "POST";
    req.headers = headers;
    req.body = body;
    req.body_len = strlen(body);
    req.timeout_ms = API_TIMEOUT_MS;
    req.proxy_mode = effective_proxy_mode(pf->proxy_mode, a->cfg);
    req.proxy = effective_proxy(pf->proxy_mode, pf->proxy, a->cfg);
    req.allow_bad_cert = a->cfg->allow_bad_cert;
    req.stream = a->cfg->stream ? 1 : 0;
    req.stream_cb = call_stream_cb;
    req.progress = net_progress;
    req.ud = cc;
    req.stop_flag = &a->stop;
    req.public_proxy_fallback = a->cfg->proxy_public_fallback;

    if (!net_request(&req, &resp)) {
        _snprintf(err, errlen, "%s", resp.error[0] ? resp.error : "сеть недоступна");
        free_headers(headers);
        net_response_free(&resp);
        return NULL;
    }

    if (resp.status != 200) {
        char *emsg = extract_error_message(resp.body);
        _snprintf(err, errlen, "HTTP %d: %s", resp.status,
                  emsg ? emsg : "сервер вернул ошибку");
        xfree(emsg);
        free_headers(headers);
        net_response_free(&resp);
        return NULL;
    }

    if (cc->st.is_sse == 0) {
        content = extract_content_from_json(resp.body);
        if (!content) {
            _snprintf(err, errlen, "не удалось разобрать ответ сервера");
        }
    } else {
        stream_finish(&cc->st);
        if (cc->st.content.len > 0) {
            content = xstrndup(cc->st.content.data, cc->st.content.len);
        } else {
            /* возможно, сервер ответил обычным JSON, хотя мы просили поток */
            content = extract_content_from_json(resp.body);
            if (!content) {
                char *emsg = extract_error_message(resp.body);
                _snprintf(err, errlen, "пустой ответ модели%s%s",
                          emsg ? ": " : "", emsg ? emsg : "");
                xfree(emsg);
            }
        }
    }

    if (content && resp.used[0] && strstr(resp.used, "прокси")) {
        post_fmt(a, AE_STATUS, "Соединение: %s", resp.used);
    }

    free_headers(headers);
    net_response_free(&resp);
    return content;
}

/* Вызов модели с перебором профилей выбранного режима маршрутизации.
 * *out_emitted = 1, если ответ уже начал выдаваться в чат потоком.
 * В *out_used возвращается сработавший профиль. */
static char *api_call(Agent *a, TurnMsg *msgs, size_t n, char *err, size_t errlen,
                      int *out_emitted, ApiProfile *out_used)
{
    ApiProfile profiles[KEYSTORE_MAX + 2];
    int n_profiles, i;
    char *content = NULL;
    Str attempts;

    if (out_emitted) *out_emitted = 0;

    n_profiles = build_profiles(a->cfg, a->cfg->active_tier, profiles,
                                (int)(sizeof(profiles) / sizeof(profiles[0])));
    if (n_profiles == 0) {
        _snprintf(err, errlen,
                  "Не задан API-ключ. Откройте «Настройки» → «Ключи» и добавьте ключ.");
        return NULL;
    }

    str_init(&attempts);

    for (i = 0; i < n_profiles; i++) {
        CallCtx cc;
        char one_err[512];
        char *body;

        memset(&cc, 0, sizeof(cc));
        cc.a = a;
        stream_init(&cc.st);

        one_err[0] = 0;
        body = build_body(a->cfg, profiles[i].model, msgs, n,
                          a->cfg->stream ? 1 : 0);
        content = api_call_once(a, &profiles[i], body, &cc, one_err, sizeof(one_err));
        xfree(body);

        if (content) {
            if (i > 0) {
                post_fmt(a, AE_STATUS, "Сработал профиль «%s».", profiles[i].label);
            }
            if (out_emitted) *out_emitted = cc.emit;
            if (out_used) *out_used = profiles[i];
            stream_free(&cc.st);
            str_free(&attempts);
            return content;
        }

        if (a->stop) {
            stream_free(&cc.st);
            str_free(&attempts);
            _snprintf(err, errlen, "Остановлено пользователем.");
            return NULL;
        }

        log_msg("профиль «%s» не сработал: %s", profiles[i].label, one_err);
        str_addline(&attempts, "  • %s: %s", profiles[i].label, one_err);

        /* поток мог быть начат — гасим его */
        if (cc.emit) post_text(a, AE_ANSWER_END, "");
        stream_free(&cc.st);

        if (i + 1 < n_profiles) {
            post_fmt(a, AE_STATUS, "Профиль «%s» не сработал, пробую следующий…",
                     profiles[i].label);
            {
                int waited = 0;
                while (waited < RETRY_DELAY_MS && !a->stop) {
                    Sleep(100);
                    waited += 100;
                }
            }
        }
    }

    _snprintf(err, errlen, "Не удалось получить ответ модели. Попытки:%s",
              attempts.data ? attempts.data : " (нет данных)");
    str_free(&attempts);
    return NULL;
}

/* ---------------- тело запроса ---------------- */

static void turn_add(TurnMsg **arr, size_t *n, size_t *cap,
                     const char *role, const char *content)
{
    if (*n == *cap) {
        *cap = *cap ? *cap * 2 : 16;
        *arr = (TurnMsg *)xrealloc(*arr, (*cap) * sizeof(TurnMsg));
    }
    (*arr)[*n].role = role;
    (*arr)[*n].content = xstrdup(content ? content : "");
    (*n)++;
}

static void turn_free(TurnMsg *arr, size_t n)
{
    size_t i;
    if (!arr) return;
    for (i = 0; i < n; i++) xfree(arr[i].content);
    xfree(arr);
}

static char *build_body(Config *cfg, const char *model, TurnMsg *msgs, size_t n,
                        int stream)
{
    Str b;
    size_t i;

    str_init(&b);
    str_addz(&b, "{\"model\":");
    json_write_str(&b, model);
    str_addz(&b, ",\"messages\":[");
    for (i = 0; i < n; i++) {
        if (i) str_addch(&b, ',');
        str_addz(&b, "{\"role\":");
        json_write_str(&b, msgs[i].role);
        str_addz(&b, ",\"content\":");
        json_write_str(&b, msgs[i].content);
        str_addch(&b, '}');
    }
    str_addf(&b, "],\"temperature\":%g,\"stream\":%s}",
             cfg->temperature, stream ? "true" : "false");
    return str_take(&b);
}

/* ---------------- разбор ответа модели ---------------- */

typedef struct {
    char *action;
    JVal *args;      /* весь объект (владеет памятью) */
} ParsedAction;

static int parse_action(const char *reply, ParsedAction *out, char *err, size_t errlen)
{
    JVal *obj;
    const char *name;

    memset(out, 0, sizeof(*out));
    obj = json_extract_object(reply, err, errlen);
    if (!obj) return 0;

    name = json_get_str(obj, "action", NULL);
    if (!name || !*name) {
        json_free(obj);
        _snprintf(err, errlen, "в объекте нет поля \"action\"");
        return 0;
    }
    out->action = xstrdup(name);
    out->args = obj;
    return 1;
}

static int configured_max_steps(const Config *cfg)
{
    int max_steps = cfg->max_steps;
    if (cfg->active_tier >= 0 && cfg->active_tier < TIER_COUNT) {
        const Tier *t = &cfg->tiers[cfg->active_tier];
        if (t->enabled && t->max_steps > 0) max_steps = t->max_steps;
    }
    if (max_steps < 1) max_steps = 1;
    if (max_steps > MAX_STEPS_LIMIT) max_steps = MAX_STEPS_LIMIT;
    return max_steps;
}

static int tool_confirm_gate_cb(const char *title, const char *text, void *ud)
{
    ToolConfirmGate *gate = (ToolConfirmGate *)ud;
    (void)title;
    (void)text;
    /* Центральное решение уже принято в execute_tool_action(). Внутренний
     * обработчик получает только это решение и не открывает второй диалог. */
    return gate && gate->approved;
}

static void tool_gate_progress(const char *msg, void *ud)
{
    ToolConfirmGate *gate = (ToolConfirmGate *)ud;
    if (gate) post_text(gate->a, AE_STATUS, msg);
}

static char *execute_tool_action(Agent *a, const char *action, JVal *args,
                                 const char *desc)
{
    ToolConfirmGate gate;
    ToolCtx ctx;
    int dangerous = tool_is_dangerous(action);

    if (dangerous && a->cfg->confirm) {
        Str q;
        int approved;
        str_init(&q);
        str_addf(&q, "Агент хочет выполнить действие:\n\n%s\n\nРазрешить?",
                 desc ? desc : action);
        approved = agent_confirm_cb("Подтверждение действия",
                                    q.data ? q.data : "", a);
        str_free(&q);
        if (!approved) return xstrdup("Пользователь отклонил действие.");
    }

    memset(&gate, 0, sizeof(gate));
    gate.a = a;
    gate.approved = dangerous ? 1 : 0;
    memset(&ctx, 0, sizeof(ctx));
    ctx.confirm = tool_confirm_gate_cb;
    ctx.progress = tool_gate_progress;
    ctx.ud = &gate;
    ctx.stop_flag = &a->stop;
    return tool_execute(action, args, &ctx);
}

/* ---------------- цикл решения задачи ---------------- */

static void run_turn(Agent *a, const char *user_text, char *status, size_t capacity)
{
    TurnMsg *msgs = NULL;
    size_t n = 0, cap = 0;
    char *sys_prompt = NULL;
    HistMsg *hist = NULL;
    size_t hist_n = 0;
    int max_steps;
    int step;
    int finished = 0;
    char err[1024];

    err[0] = 0;
    max_steps = configured_max_steps(a->cfg);

    sys_prompt = build_system_prompt();
    turn_add(&msgs, &n, &cap, "system", sys_prompt);

    hist_n = hist_snapshot(a, &hist,
                           (size_t)(a->cfg->keep_history > 0 ? a->cfg->keep_history : 24));
    {
        size_t i;
        for (i = 0; i < hist_n; i++)
            turn_add(&msgs, &n, &cap, hist[i].role, hist[i].content);
    }
    hist_free_copy(hist, hist_n);

    turn_add(&msgs, &n, &cap, "user", user_text);

    for (step = 0; step < max_steps && !finished; step++) {
        char *reply;
        ParsedAction pa;
        char perr[256];
        int emitted = 0;
        ApiProfile used;

        if (a->stop) {
            post_text(a, AE_INFO, "Остановлено пользователем.");
            break;
        }

        post_fmt(a, AE_STATUS, "Шаг %d из %d…", step + 1, max_steps);

        memset(&used, 0, sizeof(used));
        reply = api_call(a, msgs, n, err, sizeof(err), &emitted, &used);

        if (!reply) {
            post_fmt(a, AE_ERROR, "%s", err[0] ? err : "Не удалось получить ответ модели.");
            break;
        }

        {
            const Tier *t = (a->cfg->active_tier >= 0 && a->cfg->active_tier < TIER_COUNT)
                                ? &a->cfg->tiers[a->cfg->active_tier] : NULL;
            _snprintf(status, capacity, "%s · %s · %s",
                     (t && t->name[0]) ? t->name : "авто",
                     used.label, used.model ? used.model : a->cfg->model);
            status[capacity-1] = 0;
        }

        perr[0] = 0;
        if (!parse_action(reply, &pa, perr, sizeof(perr))) {
            /* Модель ответила обычным текстом — считаем это ответом пользователю. */
            if (!strchr(reply, '{')) {
                if (!emitted) post_text(a, AE_ANSWER_BEGIN, NULL);
                post_text(a, AE_ANSWER_END, reply);
                hist_add(a, "user", user_text);
                hist_add(a, "assistant", reply);
                xfree(reply);
                finished = 1;
                break;
            }
            /* JSON есть, но разобрать не удалось — просим исправиться */
            if (emitted) post_text(a, AE_ANSWER_END, "");
            post_fmt(a, AE_STATUS, "Модель вернула некорректный JSON, прошу исправить…");
            turn_add(&msgs, &n, &cap, "assistant", reply);
            {
                Str fix;
                str_init(&fix);
                str_addf(&fix, "Ошибка разбора ответа: %s. Верни ровно один "
                               "корректный JSON-объект с полем \"action\".", perr);
                turn_add(&msgs, &n, &cap, "user", fix.data ? fix.data : "");
                str_free(&fix);
            }
            xfree(reply);
            continue;
        }

        if (strcmp(pa.action, "final") == 0) {
            const char *text = json_get_str(pa.args, "text", NULL);
            char *answer = xstrdup(text ? text : "Готово.");

            if (!emitted) post_text(a, AE_ANSWER_BEGIN, NULL);
            post_text(a, AE_ANSWER_END, answer);

            hist_add(a, "user", user_text);
            hist_add(a, "assistant", answer);
            xfree(answer);
            xfree(pa.action);
            json_free(pa.args);
            xfree(reply);
            finished = 1;
            break;
        }

        if (strcmp(pa.action, "think") == 0) {
            const char *text = json_get_str(pa.args, "text", "");
            if (emitted) post_text(a, AE_ANSWER_END, "");
            post_fmt(a, AE_PLAN, "%s", text ? text : "");
            turn_add(&msgs, &n, &cap, "assistant", reply);
            turn_add(&msgs, &n, &cap, "user",
                     "План принят. Выполняй следующий шаг.");
            xfree(pa.action);
            json_free(pa.args);
            xfree(reply);
            continue;
        }

        /* --- обычное действие --- */
        {
            char *desc = tool_describe(pa.action, pa.args);
            char *result = NULL;

            if (emitted) post_text(a, AE_ANSWER_END, "");
            post_fmt(a, AE_TOOL, "%s", desc ? desc : pa.action);
            post_text(a, AE_STATUS, desc ? desc : "Выполняю…");
            result = execute_tool_action(a, pa.action, pa.args, desc);

            if (result) {
                /* в чат — сокращённо, в контекст модели — тоже с ограничением */
                char *shown = xstrndup(result, strlen(result) > 1800 ? 1800 : strlen(result));
                post_fmt(a, AE_TOOL_RESULT, "%s", shown);
                xfree(shown);

                turn_add(&msgs, &n, &cap, "assistant", reply);
                {
                    Str tr;
                    str_init(&tr);
                    str_addf(&tr, "Результат действия \"%s\":\n", pa.action);
                    {
                        size_t rl = strlen(result);
                        str_add(&tr, result, rl > MAX_TOOL_RESULT ? MAX_TOOL_RESULT : rl);
                        if (rl > MAX_TOOL_RESULT)
                            str_addz(&tr, "\n…(результат обрезан)");
                    }
                    turn_add(&msgs, &n, &cap, "user", tr.data ? tr.data : "");
                    str_free(&tr);
                }
                xfree(result);
            } else {
                turn_add(&msgs, &n, &cap, "assistant", reply);
                turn_add(&msgs, &n, &cap, "user", "Действие не вернуло результата.");
            }

            xfree(desc);
            xfree(pa.action);
            json_free(pa.args);
            xfree(reply);
        }
    }

    if (!finished && !a->stop && step >= max_steps) {
        post_text(a, AE_ERROR,
                  "Достигнут лимит шагов. Задача могла быть не выполнена. "
                  "Попробуйте уточнить запрос или увеличить лимит в настройках.");
    }

    turn_free(msgs, n);
    if (!finished) status[0] = 0;
    xfree(sys_prompt);
}

/* ---------------- поток агента ---------------- */

static DWORD WINAPI agent_thread(LPVOID param)
{
    Agent *a = (Agent *)param;
    char *task;
    char status[512] = "";

    EnterCriticalSection(&a->cs);
    task = a->pending;
    a->pending = NULL;
    LeaveCriticalSection(&a->cs);

    if (task) {
        run_turn(a, task, status, sizeof(status));
        xfree(task);
    }

    InterlockedExchange(&a->busy, 0);
    post_text(a, AE_DONE, status[0] ? status : NULL);
    return 0;
}

/* ---------------- публичный интерфейс ---------------- */

Agent *agent_create(HWND hwnd_notify, Config *cfg)
{
    Agent *a = (Agent *)xcalloc(1, sizeof(Agent));
    a->hwnd = hwnd_notify;
    a->cfg = cfg;
    InitializeCriticalSection(&a->cs);
    a->busy = 0;
    a->stop = 0;
    return a;
}

void agent_set_hwnd(Agent *a, HWND hwnd)
{
    if (a) a->hwnd = hwnd;
}

void agent_destroy(Agent *a)
{
    if (!a) return;
    a->hwnd = NULL;
    agent_stop(a);
    if (a->thread) {
        /* Принудительное завершение оставляет CS/TLS/сокеты в неизвестном
         * состоянии. stop_flag отменяет сетевые операции и подтверждения;
         * дожидаемся естественного выхода перед освобождением Agent. */
        WaitForSingleObject(a->thread, INFINITE);
        CloseHandle(a->thread);
        a->thread = NULL;
    }
    /* После завершения worker'ов здесь могут остаться только ссылки окна на
     * отменённые queued confirmations. Главный message loop уже завершён. */
    while (a->confirms) {
        InterlockedExchange(&a->confirms->cancelled, 1);
        agent_confirm_release(a->confirms);
    }
    agent_clear_history(a);
    xfree(a->hist);
    xfree(a->pending);
    DeleteCriticalSection(&a->cs);
    xfree(a);
}

int agent_busy(Agent *a)
{
    if (!a) return 0;
    return InterlockedCompareExchange(&a->busy, 0, 0) != 0;
}

int agent_submit(Agent *a, const char *user_text_utf8)
{
    DWORD tid;
    HANDLE h;

    if (!a || !user_text_utf8 || !*user_text_utf8) return 0;
    if (agent_busy(a)) return 0;

    /* busy снимается непосредственно перед выходом старого потока. Дожидаемся
     * его полностью, чтобы handle всегда описывал единственный живой worker. */
    if (a->thread) {
        WaitForSingleObject(a->thread, INFINITE);
        CloseHandle(a->thread);
        a->thread = NULL;
    }

    EnterCriticalSection(&a->cs);
    xfree(a->pending);
    a->pending = xstrdup(user_text_utf8);
    LeaveCriticalSection(&a->cs);

    InterlockedExchange(&a->stop, 0);
    InterlockedExchange(&a->busy, 1);

    h = CreateThread(NULL, 0, agent_thread, a, 0, &tid);
    if (!h) {
        InterlockedExchange(&a->busy, 0);
        EnterCriticalSection(&a->cs);
        xfree(a->pending);
        a->pending = NULL;
        LeaveCriticalSection(&a->cs);
        return 0;
    }
    a->thread = h;
    return 1;
}

void agent_stop(Agent *a)
{
    AgentConfirmReq *req;
    if (!a) return;
    InterlockedExchange(&a->stop, 1);
    EnterCriticalSection(&a->cs);
    for (req = a->confirms; req; req = req->next) {
        InterlockedExchange(&req->cancelled, 1);
        if (req->event) SetEvent(req->event);
    }
    LeaveCriticalSection(&a->cs);
}

/* ---------------- проверки для окна настроек ---------------- */

int agent_test_connection(const char *url, const char *key, const char *model,
                          char *err, size_t errlen)
{
    return agent_test_connection_ex(url, key, model, NULL, 0, NULL, NULL,
                                    err, errlen);
}

int agent_test_connection_ex(const char *url, const char *key, const char *model,
                             const Config *cfg, int profile_proxy_mode,
                             const char *profile_proxy, volatile LONG *stop_flag,
                             char *err, size_t errlen)
{
    NetRequest req;
    NetResponse resp;
    Str body;
    char *headers;
    int ok = 0;

    if (err && errlen) err[0] = 0;
    if (!url || !*url) {
        if (err && errlen) _snprintf(err, errlen, "Не задан URL.");
        return 0;
    }

    str_init(&body);
    str_addz(&body, "{\"model\":");
    json_write_str(&body, (model && *model) ? model : DEFAULT_MODEL);
    str_addz(&body, ",\"messages\":[{\"role\":\"user\",\"content\":\"ping\"}],"
                    "\"max_tokens\":1,\"stream\":false}");

    headers = build_headers(key);

    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.url = url;
    req.method = "POST";
    req.headers = headers;
    req.body = body.data;
    req.body_len = body.len;
    req.timeout_ms = 30000;
    req.proxy_mode = effective_proxy_mode(profile_proxy_mode, cfg);
    req.proxy = effective_proxy(profile_proxy_mode, profile_proxy, cfg);
    req.allow_bad_cert = cfg ? cfg->allow_bad_cert : 0;
    req.public_proxy_fallback = cfg ? cfg->proxy_public_fallback : 0;
    req.stop_flag = stop_flag;

    if (!net_request(&req, &resp)) {
        if (err && errlen) _snprintf(err, errlen, "%s", resp.error[0] ? resp.error : "сеть недоступна");
    } else if (resp.status != 200) {
        char *emsg = extract_error_message(resp.body);
        if (err && errlen)
            _snprintf(err, errlen, "HTTP %d: %s", resp.status, emsg ? emsg : "ошибка");
        xfree(emsg);
    } else {
        ok = 1;
        if (err && errlen)
            _snprintf(err, errlen, "ОК (%s, %d мс)", resp.used[0] ? resp.used : "прямое",
                      resp.elapsed_ms);
    }

    free_headers(headers);
    str_free(&body);
    net_response_free(&resp);
    return ok;
}

char *agent_list_models(const char *models_url, const char *key,
                        char *err, size_t errlen)
{
    NetRequest req;
    NetResponse resp;
    char *headers;
    Str out;
    JVal *root;
    const JVal *data;
    size_t i, cnt;

    if (err && errlen) err[0] = 0;
    str_init(&out);

    if (!models_url || !*models_url) {
        if (err && errlen) _snprintf(err, errlen, "Не задан URL списка моделей.");
        return NULL;
    }

    headers = build_headers(key);

    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.url = models_url;
    req.method = "GET";
    req.headers = headers;
    req.timeout_ms = 30000;
    req.proxy_mode = 0;

    if (!net_request(&req, &resp)) {
        if (err && errlen) _snprintf(err, errlen, "%s", resp.error[0] ? resp.error : "сеть недоступна");
        free_headers(headers);
        net_response_free(&resp);
        str_free(&out);
        return NULL;
    }
    if (resp.status != 200) {
        char *emsg = extract_error_message(resp.body);
        if (err && errlen) _snprintf(err, errlen, "HTTP %d: %s", resp.status, emsg ? emsg : "ошибка");
        xfree(emsg);
        free_headers(headers);
        net_response_free(&resp);
        str_free(&out);
        return NULL;
    }

    root = json_parse_str(resp.body ? resp.body : "", err, errlen);
    if (!root) {
        free_headers(headers);
        net_response_free(&resp);
        str_free(&out);
        return NULL;
    }

    data = json_get(root, "data");
    cnt = json_count(data);
    for (i = 0; i < cnt; i++) {
        const JVal *item = json_at(data, i);
        const char *id = json_get_str(item, "id", NULL);
        if (id && *id) {
            str_addz(&out, id);
            str_addch(&out, '\n');
        }
    }
    json_free(root);
    free_headers(headers);
    net_response_free(&resp);

    if (out.len == 0) {
        if (err && errlen) _snprintf(err, errlen, "Список моделей пуст.");
        str_free(&out);
        return NULL;
    }
    return str_take(&out);
}
