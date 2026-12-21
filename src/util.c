/* Agent7XP — реализация общих утилит. */
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <shlobj.h>
#include <shellapi.h>

/* ================= память ================= */

static void oom(void)
{
    /* Аварийная ситуация: писать в лог уже нечем. */
    OutputDebugStringA("Agent7XP: out of memory\n");
    ExitProcess(100);
}

void *xmalloc(size_t n)
{
    void *p;
    if (n == 0) n = 1;
    p = malloc(n);
    if (!p) oom();
    return p;
}

void *xcalloc(size_t n, size_t sz)
{
    void *p;
    if (n == 0) n = 1;
    if (sz == 0) sz = 1;
    p = calloc(n, sz);
    if (!p) oom();
    return p;
}

void *xrealloc(void *p, size_t n)
{
    void *q;
    if (n == 0) n = 1;
    q = p ? realloc(p, n) : malloc(n);
    if (!q) oom();
    return q;
}

char *xstrdup(const char *s)
{
    size_t n;
    char *p;
    if (!s) return NULL;
    n = strlen(s) + 1;
    p = (char *)xmalloc(n);
    memcpy(p, s, n);
    return p;
}

char *xstrndup(const char *s, size_t n)
{
    char *p;
    size_t i;
    if (!s) return NULL;
    p = (char *)xmalloc(n + 1);
    for (i = 0; i < n && s[i]; i++) p[i] = s[i];
    p[i] = 0;
    return p;
}

void xfree(void *p)
{
    if (p) free(p);
}

/* ================= динамическая строка ================= */

void str_init(Str *s)
{
    s->data = NULL;
    s->len = 0;
    s->cap = 0;
}

void str_free(Str *s)
{
    if (s->data) free(s->data);
    str_init(s);
}

void str_clear(Str *s)
{
    s->len = 0;
    if (s->data) s->data[0] = 0;
}

void str_reserve(Str *s, size_t extra)
{
    size_t need = s->len + extra + 1;
    size_t cap;
    if (need <= s->cap) return;
    cap = s->cap ? s->cap : 64;
    while (cap < need) {
        if (cap > (size_t)1 << 30) { cap = need; break; }
        cap *= 2;
    }
    s->data = (char *)xrealloc(s->data, cap);
    s->cap = cap;
}

void str_add(Str *s, const char *p, size_t n)
{
    if (!p || n == 0) {
        if (s->data == NULL) str_reserve(s, 1), s->data[0] = 0;
        return;
    }
    str_reserve(s, n);
    memcpy(s->data + s->len, p, n);
    s->len += n;
    s->data[s->len] = 0;
}

void str_addz(Str *s, const char *z)
{
    if (z) str_add(s, z, strlen(z));
}

void str_addch(Str *s, char c)
{
    str_reserve(s, 1);
    s->data[s->len++] = c;
    s->data[s->len] = 0;
}

/* Форматирование через _vsnprintf (есть в msvcrt.dll на XP).
 * Старый CRT возвращает -1 при усечении, поэтому буфер удваиваем. */
void str_addf(Str *s, const char *fmt, ...)
{
    va_list ap;
    char small[512];
    int n;
    size_t cap;
    char *buf;

    va_start(ap, fmt);
    n = _vsnprintf(small, sizeof(small), fmt, ap);
    va_end(ap);
    if (n >= 0 && (size_t)n < sizeof(small)) {
        str_add(s, small, (size_t)n);
        return;
    }

    cap = 4096;
    for (;;) {
        buf = (char *)xmalloc(cap);
        va_start(ap, fmt);
        n = _vsnprintf(buf, cap, fmt, ap);
        va_end(ap);
        if (n >= 0 && (size_t)n < cap) {
            str_add(s, buf, (size_t)n);
            free(buf);
            return;
        }
        free(buf);
        if (cap >= (size_t)8 << 20) {   /* 8 МБ — дальше не разумно */
            str_addz(s, "[слишком длинный текст]");
            return;
        }
        cap *= 2;
    }
}

void str_addline(Str *s, const char *fmt, ...)
{
    va_list ap;
    char small[512];
    int n;

    va_start(ap, fmt);
    n = _vsnprintf(small, sizeof(small), fmt, ap);
    va_end(ap);
    if (n >= 0 && (size_t)n < sizeof(small)) {
        str_add(s, small, (size_t)n);
    } else {
        /* длинная строка — через общий путь */
        Str tmp;
        str_init(&tmp);
        {
            va_list ap2;
            size_t cap = 4096;
            for (;;) {
                char *buf = (char *)xmalloc(cap);
                int m;
                va_start(ap2, fmt);
                m = _vsnprintf(buf, cap, fmt, ap2);
                va_end(ap2);
                if (m >= 0 && (size_t)m < cap) { str_add(&tmp, buf, (size_t)m); free(buf); break; }
                free(buf);
                if (cap >= (size_t)8 << 20) break;
                cap *= 2;
            }
        }
        str_add(s, tmp.data ? tmp.data : "", tmp.len);
        str_free(&tmp);
    }
    str_addch(s, '\n');
}

void str_trim(Str *s)
{
    size_t a = 0, b = s->len;
    if (!s->data) return;
    while (a < b && (unsigned char)s->data[a] <= ' ') a++;
    while (b > a && (unsigned char)s->data[b - 1] <= ' ') b--;
    if (a > 0) memmove(s->data, s->data + a, b - a);
    s->len = b - a;
    s->data[s->len] = 0;
}

char *str_take(Str *s)
{
    char *p = s->data;
    if (!p) {
        p = (char *)xmalloc(1);
        p[0] = 0;
    }
    str_init(s);
    return p;
}

/* ================= UTF-8 <-> UTF-16 ================= */

/* Возвращает длину последовательности (1..4) и кодовую точку, либо 0 при ошибке. */
static int u8_next(const unsigned char *p, size_t n, unsigned *cp)
{
    unsigned c = p[0];
    unsigned need, min, v;
    if (c < 0x80) { *cp = c; return 1; }
    if ((c & 0xE0) == 0xC0) { need = 1; min = 0x80;   v = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { need = 2; min = 0x800;  v = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { need = 3; min = 0x10000; v = c & 0x07; }
    else return 0;
    if (n < (size_t)need + 1) return 0;
    {
        unsigned i;
        for (i = 1; i <= need; i++) {
            if ((p[i] & 0xC0) != 0x80) return 0;
            v = (v << 6) | (p[i] & 0x3F);
        }
    }
    if (v < min) return 0;                 /* overlong */
    if (v > 0x10FFFF) return 0;
    if (v >= 0xD800 && v <= 0xDFFF) return 0;  /* суррогат в UTF-8 запрещён */
    *cp = v;
    return (int)need + 1;
}

int u8_is_valid(const char *s, size_t n)
{
    size_t i = 0;
    if (!s) return 0;
    while (i < n) {
        unsigned cp;
        int l = u8_next((const unsigned char *)s + i, n - i, &cp);
        if (l <= 0) return 0;
        i += (size_t)l;
    }
    return 1;
}

char *u8_sanitize(const char *s, size_t n)
{
    Str out;
    size_t i = 0;
    str_init(&out);
    if (!s) { str_reserve(&out, 1); out.data[0] = 0; return str_take(&out); }
    while (i < n) {
        unsigned cp;
        int l = u8_next((const unsigned char *)s + i, n - i, &cp);
        if (l <= 0) {
            /* заменяем на U+FFFD */
            str_add(&out, "\xEF\xBF\xBD", 3);
            i++;
        } else {
            str_add(&out, s + i, (size_t)l);
            i += (size_t)l;
        }
    }
    if (!out.data) str_reserve(&out, 1), out.data[0] = 0;
    return str_take(&out);
}

static void w_add_cp(Str *out, unsigned cp)
{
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
}

wchar_t *u8_to_w(const char *u8)
{
    Str out;      /* временно копим UTF-8 уже очищенный, затем конвертируем */
    size_t i, n, wlen = 0;
    wchar_t *w;
    const unsigned char *p;

    if (!u8) return NULL;
    n = strlen(u8);
    /* считаем количество wchar */
    p = (const unsigned char *)u8;
    i = 0;
    while (i < n) {
        unsigned cp;
        int l = u8_next(p + i, n - i, &cp);
        if (l <= 0) { cp = 0xFFFD; l = 1; }
        wlen += (cp >= 0x10000) ? 2 : 1;
        i += (size_t)l;
    }
    w = (wchar_t *)xmalloc((wlen + 1) * sizeof(wchar_t));
    {
        size_t k = 0;
        i = 0;
        while (i < n) {
            unsigned cp;
            int l = u8_next(p + i, n - i, &cp);
            if (l <= 0) { cp = 0xFFFD; l = 1; }
            if (cp >= 0x10000) {
                cp -= 0x10000;
                w[k++] = (wchar_t)(0xD800 + (cp >> 10));
                w[k++] = (wchar_t)(0xDC00 + (cp & 0x3FF));
            } else {
                w[k++] = (wchar_t)cp;
            }
            i += (size_t)l;
        }
        w[k] = 0;
    }
    (void)out;
    return w;
}

char *w_to_u8(const wchar_t *w)
{
    Str out;
    size_t i = 0;
    if (!w) return NULL;
    str_init(&out);
    while (w[i]) {
        unsigned cp = (unsigned)(unsigned short)w[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && w[i + 1] >= 0xDC00 && w[i + 1] <= 0xDFFF) {
            unsigned lo = (unsigned)(unsigned short)w[i + 1];
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            i += 2;
        } else {
            if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD; /* одинокий суррогат */
            i += 1;
        }
        w_add_cp(&out, cp);
    }
    if (!out.data) { str_reserve(&out, 1); out.data[0] = 0; }
    return str_take(&out);
}

char *cp_to_u8(const char *bytes, size_t n, unsigned cp)
{
    wchar_t *w;
    char *u8;
    int wn;
    if (!bytes) return NULL;
    if (n == 0) return xstrdup("");
    wn = MultiByteToWideChar(cp, 0, bytes, (int)n, NULL, 0);
    if (wn <= 0) {
        /* кодировка не поддерживается — отдаём как есть, с очисткой */
        return u8_sanitize(bytes, n);
    }
    w = (wchar_t *)xmalloc(((size_t)wn + 1) * sizeof(wchar_t));
    MultiByteToWideChar(cp, 0, bytes, (int)n, w, wn);
    w[wn] = 0;
    u8 = w_to_u8(w);
    free(w);
    return u8;
}

char *cp_to_u8_auto(const char *bytes, size_t n)
{
    if (!bytes) return NULL;
    if (u8_is_valid(bytes, n)) return xstrndup(bytes, n);
    {
        char *r = cp_to_u8(bytes, n, CP_OEMCP);
        return r;
    }
}

/* ================= файлы и пути ================= */

int file_exists_w(const wchar_t *path)
{
    DWORD a;
    if (!path) return 0;
    a = GetFileAttributesW(path);
    return (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
}

int dir_exists_w(const wchar_t *path)
{
    DWORD a;
    if (!path) return 0;
    a = GetFileAttributesW(path);
    return (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) ? 1 : 0;
}

int mkdirs_w(const wchar_t *path)
{
    wchar_t *tmp;
    size_t i, n;
    int ok = 1;
    if (!path) return 0;
    n = wcslen(path);
    tmp = (wchar_t *)xmalloc((n + 2) * sizeof(wchar_t));
    wcscpy(tmp, path);
    for (i = 0; i < n; i++) {
        if (tmp[i] == L'\\' || tmp[i] == L'/') {
            wchar_t save = tmp[i];
            if (i == 0) continue;              /* корень диска */
            tmp[i] = 0;
            if (tmp[0] && !dir_exists_w(tmp)) {
                if (!CreateDirectoryW(tmp, NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
                    ok = 0;
            }
            tmp[i] = save;
        }
    }
    if (!dir_exists_w(tmp)) {
        if (!CreateDirectoryW(tmp, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) ok = 0;
    }
    free(tmp);
    return ok && dir_exists_w(path);
}

char *file_read_raw(const wchar_t *path, size_t *out_len)
{
    HANDLE h;
    DWORD size, got;
    char *buf;
    if (out_len) *out_len = 0;
    if (!path) return NULL;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    size = GetFileSize(h, NULL);
    if (size == INVALID_FILE_SIZE) { CloseHandle(h); return NULL; }
    buf = (char *)xmalloc((size_t)size + 1);
    got = 0;
    if (size > 0) {
        if (!ReadFile(h, buf, size, &got, NULL)) { CloseHandle(h); free(buf); return NULL; }
    }
    buf[got] = 0;
    CloseHandle(h);
    if (out_len) *out_len = got;
    return buf;
}

char *file_read_u8(const wchar_t *path, size_t *out_len)
{
    size_t n = 0;
    char *raw = file_read_raw(path, &n);
    char *res;
    if (!raw) return NULL;
    /* BOM UTF-8 */
    if (n >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB &&
        (unsigned char)raw[2] == 0xBF) {
        memmove(raw, raw + 3, n - 3);
        n -= 3;
        raw[n] = 0;
    }
    if (u8_is_valid(raw, n)) {
        res = raw;
    } else {
        res = cp_to_u8(raw, n, CP_ACP);
        free(raw);
    }
    if (out_len) *out_len = strlen(res);
    return res;
}

int file_write_w(const wchar_t *path, const void *data, size_t len, int append)
{
    HANDLE h;
    DWORD written = 0;
    if (!path) return 0;
    h = CreateFileW(path, append ? FILE_APPEND_DATA : GENERIC_WRITE,
                    FILE_SHARE_READ, NULL,
                    append ? OPEN_ALWAYS : CREATE_ALWAYS,
                    FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return 0;
    if (len > 0 && data) {
        if (!WriteFile(h, data, (DWORD)len, &written, NULL) || written != (DWORD)len) {
            CloseHandle(h);
            return 0;
        }
    }
    CloseHandle(h);
    return 1;
}

int file_delete_w(const wchar_t *path)
{
    if (!path) return 0;
    if (DeleteFileW(path)) return 1;
    if (GetLastError() == ERROR_ACCESS_DENIED) {
        SetFileAttributesW(path, FILE_ATTRIBUTE_NORMAL);
        return DeleteFileW(path) ? 1 : 0;
    }
    return 0;
}

wchar_t *path_join_w(const wchar_t *a, const wchar_t *b)
{
    size_t la, lb;
    wchar_t *r;
    int need_sep = 0;
    if (!a) return b ? _wcsdup(b) : NULL;
    if (!b) return _wcsdup(a);
    la = wcslen(a);
    lb = wcslen(b);
    if (la > 0 && a[la - 1] != L'\\' && a[la - 1] != L'/') need_sep = 1;
    r = (wchar_t *)xmalloc((la + lb + 2) * sizeof(wchar_t));
    wcscpy(r, a);
    if (need_sep) { r[la] = L'\\'; r[la + 1] = 0; }
    wcscat(r, b);
    return r;
}

wchar_t *exe_dir_w(void)
{
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW(NULL, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    wchar_t *p;
    if (n == 0) return _wcsdup(L".");
    p = wcsrchr(buf, L'\\');
    if (p) *p = 0;
    return _wcsdup(buf);
}

/* ================= время ================= */

void now_stamp(char *buf, size_t n)
{
    SYSTEMTIME st;
    GetLocalTime(&st);
    _snprintf(buf, n, "%04d-%02d-%02d %02d:%02d:%02d",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    buf[n ? n - 1 : 0] = 0;
}

double now_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER cnt;
    if (freq.QuadPart == 0) {
        if (!QueryPerformanceFrequency(&freq) || freq.QuadPart == 0)
            return (double)GetTickCount();
    }
    QueryPerformanceCounter(&cnt);
    return (double)cnt.QuadPart * 1000.0 / (double)freq.QuadPart;
}

/* ================= лог ================= */

static CRITICAL_SECTION g_log_cs;
static int              g_log_ready = 0;
static HANDLE           g_log_file = INVALID_HANDLE_VALUE;
static wchar_t          g_log_path[MAX_PATH * 2];

void log_init(const wchar_t *dir_or_null)
{
    wchar_t *dir, *file;
    char stamp[32];

    if (!g_log_ready) {
        InitializeCriticalSection(&g_log_cs);
        g_log_ready = 1;
    }
    EnterCriticalSection(&g_log_cs);
    if (g_log_file != INVALID_HANDLE_VALUE) { CloseHandle(g_log_file); g_log_file = INVALID_HANDLE_VALUE; }

    if (dir_or_null) {
        dir = _wcsdup(dir_or_null);
    } else {
        wchar_t *exedir = exe_dir_w();
        dir = path_join_w(exedir, L"logs");
        free(exedir);
    }
    mkdirs_w(dir);
    {
        char name[64];
        SYSTEMTIME st;
        GetLocalTime(&st);
        _snprintf(name, sizeof(name), "agent7xp_%04d%02d%02d.log",
                  st.wYear, st.wMonth, st.wDay);
        {
            wchar_t wname[64];
            MultiByteToWideChar(CP_ACP, 0, name, -1, wname, 64);
            file = path_join_w(dir, wname);
        }
    }
    wcsncpy(g_log_path, file, (sizeof(g_log_path) / sizeof(g_log_path[0])) - 1);
    g_log_path[(sizeof(g_log_path) / sizeof(g_log_path[0])) - 1] = 0;
    g_log_file = CreateFileW(file, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                             NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    free(dir);
    free(file);
    now_stamp(stamp, sizeof(stamp));
    log_msg("==== Agent7XP старт %s ====", stamp);
    LeaveCriticalSection(&g_log_cs);
}

void log_msg(const char *fmt, ...)
{
    va_list ap;
    char small[1024];
    char *buf = small;
    int n;
    Str line;

    if (!g_log_ready) return;

    va_start(ap, fmt);
    n = _vsnprintf(small, sizeof(small), fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= sizeof(small)) {
        size_t cap = 8192;
        for (;;) {
            char *b = (char *)xmalloc(cap);
            int m;
            va_start(ap, fmt);
            m = _vsnprintf(b, cap, fmt, ap);
            va_end(ap);
            if (m >= 0 && (size_t)m < cap) { buf = b; break; }
            free(b);
            if (cap >= (size_t)4 << 20) { buf = small; small[0] = 0; break; }
            cap *= 2;
        }
    }

    str_init(&line);
    {
        char stamp[32];
        now_stamp(stamp, sizeof(stamp));
        str_addf(&line, "[%s] %s\r\n", stamp, buf);
    }

    EnterCriticalSection(&g_log_cs);
    if (g_log_file != INVALID_HANDLE_VALUE) {
        DWORD written = 0;
        WriteFile(g_log_file, line.data ? line.data : "", (DWORD)line.len, &written, NULL);
    }
    LeaveCriticalSection(&g_log_cs);

    OutputDebugStringA(line.data ? line.data : "");
    str_free(&line);
    if (buf != small) free(buf);
}

void log_close(void)
{
    if (!g_log_ready) return;
    EnterCriticalSection(&g_log_cs);
    if (g_log_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_log_file);
        g_log_file = INVALID_HANDLE_VALUE;
    }
    LeaveCriticalSection(&g_log_cs);
}

/* ================= строковые помощники ================= */

static int lower_ascii(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + 32 : c;
}

int str_ieq(const char *a, const char *b)
{
    if (!a || !b) return a == b;
    while (*a && *b) {
        if (lower_ascii((unsigned char)*a) != lower_ascii((unsigned char)*b)) return 0;
        a++; b++;
    }
    return *a == *b;
}

int str_ineq_n(const char *a, const char *b, size_t n)
{
    size_t i;
    if (!a || !b) return a == b;
    for (i = 0; i < n; i++) {
        int ca = lower_ascii((unsigned char)a[i]);
        int cb = lower_ascii((unsigned char)b[i]);
        if (ca != cb) return 0;
        if (!ca) return 1;
    }
    return 1;
}

const char *str_ifind(const char *hay, const char *needle)
{
    size_t nl;
    if (!hay || !needle) return NULL;
    nl = strlen(needle);
    if (nl == 0) return hay;
    for (; *hay; hay++) {
        if (lower_ascii((unsigned char)hay[0]) == lower_ascii((unsigned char)needle[0]) &&
            str_ineq_n(hay, needle, nl))
            return hay;
    }
    return NULL;
}

int str_starts_with(const char *s, const char *prefix)
{
    size_t n;
    if (!s || !prefix) return 0;
    n = strlen(prefix);
    return strncmp(s, prefix, n) == 0;
}

int str_ends_with_i(const char *s, const char *suffix)
{
    size_t ls, lf;
    if (!s || !suffix) return 0;
    ls = strlen(s);
    lf = strlen(suffix);
    if (lf > ls) return 0;
    return str_ineq_n(s + ls - lf, suffix, lf);
}

char *str_replace_all(const char *s, const char *from, const char *to)
{
    Str out;
    size_t fl, tl;
    const char *p;
    if (!s) return NULL;
    if (!from || !*from) return xstrdup(s);
    fl = strlen(from);
    tl = to ? strlen(to) : 0;
    str_init(&out);
    p = s;
    for (;;) {
        const char *q = strstr(p, from);
        if (!q) { str_addz(&out, p); break; }
        str_add(&out, p, (size_t)(q - p));
        str_add(&out, to, tl);
        p = q + fl;
    }
    return str_take(&out);
}

void secure_zero(void *p, size_t n)
{
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

/* ================= привилегии ================= */

int is_admin(void)
{
    /* Проверка через SID администраторов — работает на XP без манифеста. */
    SID_IDENTIFIER_AUTHORITY nt = { SECURITY_NT_AUTHORITY };
    PSID sid = NULL;
    BOOL member = FALSE;
    if (!AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID,
                                   DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &sid))
        return 0;
    if (!CheckTokenMembership(NULL, sid, &member)) member = FALSE;
    FreeSid(sid);
    return member ? 1 : 0;
}

int relaunch_as_admin(void)
{
    wchar_t path[MAX_PATH * 2];
    wchar_t *args;
    SHELLEXECUTEINFOW sei;
    DWORD n = GetModuleFileNameW(NULL, path, (DWORD)(sizeof(path) / sizeof(path[0])));
    if (n == 0) return 0;
    args = GetCommandLineW();
    if (!args) return 0;
    ZeroMemory(&sei, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = path;
    /* пропускаем сам путь к EXE в командной строке */
    {
        const wchar_t *p = args;
        if (*p == L'"') {
            p++;
            while (*p && *p != L'"') p++;
            if (*p == L'"') p++;
        } else {
            while (*p && *p != L' ') p++;
        }
        while (*p == L' ') p++;
        sei.lpParameters = (*p) ? p : NULL;
    }
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) ? 1 : 0;
}
