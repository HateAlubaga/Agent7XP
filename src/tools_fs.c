/* Agent7XP — модуль действий «Файлы и ввод»:
 * файлы, реестр, консольные команды, снимок экрана, эмуляция ввода.
 * Только API, доступный в Windows XP SP2. Все сообщения — по-русски, UTF-8. */
#include "tools.h"
#include "util.h"
#include "json.h"

#include <windows.h>
#include <shellapi.h>
#include <string.h>
#include <stdlib.h>
#include <stdarg.h>
#include <stdio.h>

/* ================= общие помощники ================= */

static const char *REFUSE_TEXT = "Пользователь отклонил действие.";

static char *refuse(void)
{
    return xstrdup(REFUSE_TEXT);
}

static int ask_confirm(ToolCtx *ctx, const char *title, const char *text)
{
    if (!ctx || !ctx->confirm) return 0;   /* опасные действия запрещены */
    return ctx->confirm(title, text ? text : "", ctx->ud) ? 1 : 0;
}

static int is_stopped(ToolCtx *ctx)
{
    return (ctx && ctx->stop_flag && *ctx->stop_flag) ? 1 : 0;
}

static void prog(ToolCtx *ctx, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    if (!ctx || !ctx->progress) return;
    va_start(ap, fmt);
    _vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
    va_end(ap);
    buf[sizeof(buf) - 1] = 0;
    ctx->progress(buf, ctx->ud);
}

static const char *arg_str(const JVal *args, const char *key)
{
    if (!args) return NULL;
    return json_get_str(args, key, NULL);
}

static double arg_num(const JVal *args, const char *key, double def)
{
    const JVal *v = args ? json_get(args, key) : NULL;
    if (!v) return def;
    if (v->type == J_NUM) return v->u.n;
    if (v->type == J_BOOL) return v->u.b ? 1.0 : 0.0;
    if (v->type == J_STR && v->u.str.s) return atof(v->u.str.s);
    return def;
}

/* Копия строки в буфер с обрезкой. */
static void set_str(char *dst, size_t cap, const char *src)
{
    size_t n;
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = 0; return; }
    n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

/* ================= run ================= */

static char *desc_run(const JVal *args)
{
    const char *cmd = arg_str(args, "command");
    Str s;
    str_init(&s);
    if (cmd && *cmd) str_addf(&s, "Выполняю команду: %s", cmd);
    else str_addz(&s, "Выполняю команду");
    return str_take(&s);
}

static char *t_run(const JVal *args, ToolCtx *ctx)
{
    const char *cmd = arg_str(args, "command");
    double to = arg_num(args, "timeout", 120.0);
    Str q;
    char *out;
    int code = 0;

    if (!cmd || !*cmd) return xstrdup("Не указана команда (параметр command).");
    if (to < 1.0) to = 1.0;
    if (to > 3600.0) to = 3600.0;

    str_init(&q);
    str_addf(&q, "Выполнить команду:\n%s\n\nТайм-аут: %d с", cmd, (int)to);
    if (!ask_confirm(ctx, "Выполнение команды", q.data ? q.data : "")) {
        str_free(&q);
        return refuse();
    }
    str_free(&q);

    prog(ctx, "Выполняю команду...");
    out = tools_run_cmd(cmd, (int)(to * 1000.0), &code, ctx ? ctx->stop_flag : NULL);
    if (!out) return xstrdup("Не удалось выполнить команду.");
    return out;
}

/* ================= open ================= */

static char *desc_open(const JVal *args)
{
    const char *p = arg_str(args, "path");
    Str s;
    str_init(&s);
    if (p && *p) str_addf(&s, "Открываю: %s", p);
    else str_addz(&s, "Открываю файл или программу");
    return str_take(&s);
}

static const char *shell_err_text(int code)
{
    switch (code) {
    case 0:   return "недостаточно памяти";
    case 2:   return "файл не найден";
    case 3:   return "путь не найден";
    case 5:   return "доступ запрещён";
    case 8:   return "недостаточно памяти";
    case 11:  return "неверный формат EXE";
    case 26:  return "ошибка совместного доступа";
    case 27:  return "неполная команда";
    case 28:  return "превышено время ожидания";
    case 29:  return "ошибка DDE";
    case 30:  return "DDE не завершился";
    case 31:  return "нет программы, связанной с этим типом файла";
    case 32:  return "DLL не найдена";
    case 1157: return "не найдена библиотека";
    default:  return "неизвестная ошибка";
    }
}

static char *t_open(const JVal *args, ToolCtx *ctx)
{
    const char *p = arg_str(args, "path");
    wchar_t *wp;
    Str q;
    HINSTANCE r;
    int code;

    if (!p || !*p) return xstrdup("Не указан путь (параметр path).");

    str_init(&q);
    str_addf(&q, "Открыть:\n%s", p);
    if (!ask_confirm(ctx, "Открытие файла", q.data ? q.data : "")) {
        str_free(&q);
        return refuse();
    }
    str_free(&q);

    wp = u8_to_w(p);
    if (!wp) return xstrdup("Не удалось преобразовать путь.");

    r = ShellExecuteW(NULL, L"open", wp, NULL, NULL, SW_SHOWNORMAL);
    xfree(wp);
    code = (int)(INT_PTR)r;

    if (code > 32) {
        Str s;
        str_init(&s);
        str_addf(&s, "Открыто: %s", p);
        return str_take(&s);
    }
    {
        Str s;
        str_init(&s);
        str_addf(&s, "Не удалось открыть «%s»: %s (код %d).", p, shell_err_text(code), code);
        return str_take(&s);
    }
}

/* ================= list ================= */

#define LIST_LIMIT 500

static char *desc_list(const JVal *args)
{
    const char *p = arg_str(args, "path");
    Str s;
    str_init(&s);
    if (p && *p) str_addf(&s, "Список файлов: %s", p);
    else str_addz(&s, "Список файлов в каталоге");
    return str_take(&s);
}

static void fmt_filetime(const FILETIME *ft, char *out, size_t n)
{
    FILETIME lf;
    SYSTEMTIME st;
    if (!ft || !FileTimeToLocalFileTime(ft, &lf) || !FileTimeToSystemTime(&lf, &st)) {
        set_str(out, n, "-");
        return;
    }
    _snprintf(out, n, "%04d-%02d-%02d %02d:%02d",
              st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    out[n - 1] = 0;
}

static void add_attrs(Str *s, DWORD a)
{
    if (a & FILE_ATTRIBUTE_HIDDEN) str_addz(s, " [скрытый]");
    if (a & FILE_ATTRIBUTE_SYSTEM) str_addz(s, " [системный]");
    if (a & FILE_ATTRIBUTE_READONLY) str_addz(s, " [только чтение]");
    if (a & FILE_ATTRIBUTE_REPARSE_POINT) str_addz(s, " [ссылка]");
}

static char *t_list(const JVal *args, ToolCtx *ctx)
{
    const char *p = arg_str(args, "path");
    wchar_t *wdir = NULL;
    wchar_t *pattern = NULL;
    WIN32_FIND_DATAW fd;
    HANDLE h;
    Str s;
    int count = 0;
    int dirs = 0;
    int files = 0;

    if (!p || !*p) return xstrdup("Не указан каталог (параметр path).");

    wdir = u8_to_w(p);
    if (!wdir) return xstrdup("Не удалось преобразовать путь.");
    if (!dir_exists_w(wdir)) {
        xfree(wdir);
        return xstrdup("Каталог не найден.");
    }
    pattern = path_join_w(wdir, L"*");
    xfree(wdir);
    if (!pattern) return xstrdup("Не удалось построить маску поиска.");

    str_init(&s);
    str_addf(&s, "Содержимое каталога: %s\n", p);
    str_addz(&s, "Имя | Тип | Размер (байт) | Изменён | Атрибуты\n");

    h = FindFirstFileW(pattern, &fd);
    xfree(pattern);
    if (h == INVALID_HANDLE_VALUE) {
        str_free(&s);
        return xstrdup("Не удалось прочитать каталог.");
    }

    do {
        char *name;
        char date[32];

        if (is_stopped(ctx)) { str_addz(&s, "\n(прервано пользователем)"); break; }
        if (count >= LIST_LIMIT) break;

        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

        name = w_to_u8(fd.cFileName);
        fmt_filetime(&fd.ftLastWriteTime, date, sizeof(date));

        str_addz(&s, name ? name : "?");
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            str_addz(&s, " | папка | - | ");
            dirs++;
        } else {
            unsigned long long sz = ((unsigned long long)fd.nFileSizeHigh << 32) |
                                    (unsigned long long)fd.nFileSizeLow;
            str_addf(&s, " | файл | %I64u | ", sz);
            files++;
        }
        str_addz(&s, date);
        add_attrs(&s, fd.dwFileAttributes);
        str_addch(&s, '\n');
        xfree(name);
        count++;

        if ((count % 100) == 0) prog(ctx, "Список: обработано %d записей", count);
    } while (FindNextFileW(h, &fd));

    FindClose(h);

    str_addf(&s, "\nВсего: %d (папок %d, файлов %d)", count, dirs, files);
    if (count >= LIST_LIMIT) str_addf(&s, "\nПоказаны первые %d записей (достигнут лимит).", LIST_LIMIT);
    return str_take(&s);
}

/* ================= find ================= */

#define FIND_MAX_DEPTH 32
#define FIND_DEFAULT_MAX 100

typedef struct {
    Str         out;
    int         found;
    int         max;
    const char *mask;
    ToolCtx    *ctx;
    int         aborted;
    int         dirs_scanned;
} FindCtx;

static char *desc_find(const JVal *args)
{
    const char *p = arg_str(args, "path");
    const char *m = arg_str(args, "mask");
    Str s;
    str_init(&s);
    str_addf(&s, "Ищу файлы по маске %s в %s", (m && *m) ? m : "*",
             (p && *p) ? p : "текущем каталоге");
    return str_take(&s);
}

/* Сравнение с маской: '*' и '?', без учёта регистра (ASCII). */
static int wild_match(const char *pat, const char *str)
{
    while (*pat) {
        if (*pat == '*') {
            pat++;
            if (!*pat) return 1;
            while (*str) {
                if (wild_match(pat, str)) return 1;
                str++;
            }
            return wild_match(pat, str);
        }
        if (!*str) return 0;
        if (*pat != '?') {
            char a = *pat, b = *str;
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            if (a != b) return 0;
        }
        pat++;
        str++;
    }
    return *str == 0;
}

/* Приводим маску к виду, понятному wild_match. */
static char *normalize_mask(const char *mask)
{
    Str s;
    str_init(&s);
    if (!mask || !*mask) { str_addz(&s, "*"); return str_take(&s); }
    if (strchr(mask, '*') || strchr(mask, '?')) { str_addz(&s, mask); return str_take(&s); }
    if (mask[0] == '.') {          /* ".inf" -> "*.inf" */
        str_addch(&s, '*');
        str_addz(&s, mask);
        return str_take(&s);
    }
    if (strchr(mask, '.')) {       /* "name.inf" -> "name.inf" */
        str_addz(&s, mask);
        return str_take(&s);
    }
    str_addch(&s, '*');            /* "inf" -> "*inf*" */
    str_addz(&s, mask);
    str_addch(&s, '*');
    return str_take(&s);
}

static void find_recurse(FindCtx *f, const wchar_t *dir, int depth)
{
    wchar_t *pattern;
    WIN32_FIND_DATAW fd;
    HANDLE h;

    if (f->aborted) return;
    if (depth > FIND_MAX_DEPTH) return;

    pattern = path_join_w(dir, L"*");
    if (!pattern) return;

    h = FindFirstFileW(pattern, &fd);
    xfree(pattern);
    if (h == INVALID_HANDLE_VALUE) return;

    f->dirs_scanned++;
    if ((f->dirs_scanned % 25) == 0)
        prog(f->ctx, "Поиск: просмотрено каталогов %d, найдено %d",
             f->dirs_scanned, f->found);

    do {
        char *name;
        wchar_t *full;
        char *full8;

        if (f->aborted) break;
        if (is_stopped(f->ctx)) { f->aborted = 1; break; }
        if (f->found >= f->max) { f->aborted = 1; break; }

        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

        name = w_to_u8(fd.cFileName);
        if (!name) continue;

        full = path_join_w(dir, fd.cFileName);
        full8 = full ? w_to_u8(full) : NULL;
        xfree(full);

        if (wild_match(f->mask, name)) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
                str_addf(&f->out, "%s\\  (папка)\n", full8 ? full8 : name);
            else
                str_addf(&f->out, "%s\\  (%I64u байт)\n", full8 ? full8 : name,
                         ((unsigned long long)fd.nFileSizeHigh << 32) |
                         (unsigned long long)fd.nFileSizeLow);
            f->found++;
        }
        xfree(name);

        /* Рекурсия в подкаталоги; точки повторного разбора пропускаем. */
        if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
            !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
            depth + 1 <= FIND_MAX_DEPTH && full8) {
            wchar_t *sub = path_join_w(dir, fd.cFileName);
            if (sub) {
                find_recurse(f, sub, depth + 1);
                xfree(sub);
            }
        }
        xfree(full8);
    } while (FindNextFileW(h, &fd));

    FindClose(h);
}

static char *t_find(const JVal *args, ToolCtx *ctx)
{
    const char *p = arg_str(args, "path");
    const char *m = arg_str(args, "mask");
    double mx = arg_num(args, "max", FIND_DEFAULT_MAX);
    wchar_t *wdir;
    FindCtx f;
    char *mask;
    int aborted;

    if (!p || !*p) return xstrdup("Не указан каталог (параметр path).");
    if (mx < 1.0) mx = 1.0;
    if (mx > 10000.0) mx = 10000.0;

    wdir = u8_to_w(p);
    if (!wdir) return xstrdup("Не удалось преобразовать путь.");
    if (!dir_exists_w(wdir)) {
        xfree(wdir);
        return xstrdup("Каталог не найден.");
    }

    mask = normalize_mask(m);

    memset(&f, 0, sizeof(f));
    str_init(&f.out);
    f.max = (int)mx;
    f.mask = mask;
    f.ctx = ctx;

    str_addf(&f.out, "Поиск в %s по маске %s:\n", p, mask);
    find_recurse(&f, wdir, 0);
    xfree(wdir);
    xfree(mask);

    aborted = f.aborted;
    str_addf(&f.out, "\nНайдено: %d (просмотрено каталогов: %d)", f.found, f.dirs_scanned);
    if (is_stopped(ctx)) str_addz(&f.out, "\nПоиск остановлен пользователем.");
    else if (aborted && f.found >= f.max)
        str_addf(&f.out, "\nДостигнут лимит результатов (%d).", f.max);
    return str_take(&f.out);
}

/* ================= read ================= */

static char *desc_read(const JVal *args)
{
    const char *p = arg_str(args, "path");
    Str s;
    str_init(&s);
    if (p && *p) str_addf(&s, "Читаю файл: %s", p);
    else str_addz(&s, "Читаю текстовый файл");
    return str_take(&s);
}

#define READ_LIMIT 8000
/* Предел чтения с диска: не тянем в память гигабайтные логи. */
#define READ_BYTES_LIMIT (512u * 1024u)

/* Обрезать по границе символа UTF-8. */
static size_t u8_cut(const char *s, size_t max)
{
    size_t n = strlen(s);
    if (n <= max) return n;
    n = max;
    while (n > 0 && ((unsigned char)s[n] & 0xC0) == 0x80) n--;
    return n;
}

/* Прочитать не более cap байт файла (одно чтение, без двойного чтения всего
 * файла). Возвращает UTF-8 (malloc) либо NULL. */
static char *read_text_capped(const wchar_t *path, size_t cap, size_t *out_len,
                              unsigned __int64 *file_size, int *binary)
{
    HANDLE h;
    DWORD size_lo, size_hi = 0, want, got = 0;
    char *raw;
    char *res;

    if (out_len) *out_len = 0;
    if (binary) *binary = 0;
    if (file_size) *file_size = 0;
    h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    size_lo = GetFileSize(h, &size_hi);
    if (size_lo == INVALID_FILE_SIZE && GetLastError() != NO_ERROR) {
        CloseHandle(h);
        return NULL;
    }
    if (file_size) *file_size = ((unsigned __int64)size_hi << 32) | size_lo;

    want = size_lo;
    if ((unsigned __int64)want > cap) want = (DWORD)cap;
    raw = (char *)xmalloc((size_t)want + 1);
    if (want > 0) {
        if (!ReadFile(h, raw, want, &got, NULL)) {
            CloseHandle(h);
            xfree(raw);
            return NULL;
        }
    }
    CloseHandle(h);
    raw[got] = 0;

    if (binary) {
        size_t i, lim = got < 8192 ? got : 8192;
        for (i = 0; i < lim; i++) {
            if (raw[i] == 0) { *binary = 1; break; }
        }
    }
    /* BOM UTF-8 */
    if (got >= 3 && (unsigned char)raw[0] == 0xEF && (unsigned char)raw[1] == 0xBB &&
        (unsigned char)raw[2] == 0xBF) {
        memmove(raw, raw + 3, got - 3);
        got -= 3;
        raw[got] = 0;
    }
    if (u8_is_valid(raw, got)) {
        res = raw;
    } else {
        res = cp_to_u8(raw, got, CP_ACP);
        xfree(raw);
    }
    if (res && out_len) *out_len = strlen(res);
    return res;
}

static char *t_read(const JVal *args, ToolCtx *ctx)
{
    const char *p = arg_str(args, "path");
    wchar_t *wp;
    char *text;
    size_t n = 0;
    size_t total;
    size_t cut;
    int binary = 0;
    unsigned __int64 fsize = 0;
    Str s;

    if (!p || !*p) return xstrdup("Не указан путь (параметр path).");
    wp = u8_to_w(p);
    if (!wp) return xstrdup("Не удалось преобразовать путь.");
    if (!file_exists_w(wp)) {
        xfree(wp);
        return xstrdup("Файл не найден.");
    }

    text = read_text_capped(wp, READ_BYTES_LIMIT, &n, &fsize, &binary);
    xfree(wp);
    if (!text) return xstrdup("Не удалось прочитать файл.");

    str_init(&s);
    str_addf(&s, "Файл: %s\n", p);
    if (binary) str_addz(&s, "ВНИМАНИЕ: файл похож на бинарный, содержимое может быть искажено.\n");
    str_addz(&s, "---- начало ----\n");

    total = n;
    cut = u8_cut(text, READ_LIMIT);
    str_add(&s, text, cut);
    if (cut < total || fsize > n)
        str_addf(&s, "\n---- обрезано: показано %lu символов, размер файла %llu байт ----",
                 (unsigned long)cut, (unsigned long long)fsize);
    else
        str_addz(&s, "\n---- конец ----");

    xfree(text);
    return str_take(&s);
}

/* ================= write / append ================= */

static char *desc_write(const JVal *args)
{
    const char *p = arg_str(args, "path");
    Str s;
    str_init(&s);
    if (p && *p) str_addf(&s, "Записываю файл: %s", p);
    else str_addz(&s, "Записываю файл");
    return str_take(&s);
}

static char *desc_append(const JVal *args)
{
    const char *p = arg_str(args, "path");
    Str s;
    str_init(&s);
    if (p && *p) str_addf(&s, "Дописываю в файл: %s", p);
    else str_addz(&s, "Дописываю в файл");
    return str_take(&s);
}

/* Родительский каталог пути (malloc) либо NULL. */
static wchar_t *parent_dir_w(const wchar_t *path)
{
    const wchar_t *p;
    wchar_t *r;
    size_t n;

    if (!path) return NULL;
    p = wcsrchr(path, L'\\');
    if (!p) p = wcsrchr(path, L'/');
    if (!p) return NULL;
    n = (size_t)(p - path);
    if (n == 0) n = 1;                 /* корень диска */
    r = (wchar_t *)xmalloc((n + 1) * sizeof(wchar_t));
    memcpy(r, path, n * sizeof(wchar_t));
    r[n] = 0;
    return r;
}

static char *write_common(const JVal *args, ToolCtx *ctx, int append)
{
    const char *p = arg_str(args, "path");
    const char *content = arg_str(args, "content");
    wchar_t *wp = NULL;
    wchar_t *parent = NULL;
    char *parent8 = NULL;
    Str q;
    Str s;

    if (!p || !*p) return xstrdup("Не указан путь (параметр path).");
    if (!content) content = "";

    wp = u8_to_w(p);
    if (!wp) return xstrdup("Не удалось преобразовать путь.");

    /* Родительские каталоги не создаём. */
    parent = parent_dir_w(wp);
    if (parent && !dir_exists_w(parent)) {
        parent8 = w_to_u8(parent);
        xfree(parent);
        xfree(wp);
        {
            Str e;
            str_init(&e);
            str_addf(&e, "Родительский каталог не существует: %s. Файл не создан.",
                     parent8 ? parent8 : "?");
            xfree(parent8);
            return str_take(&e);
        }
    }
    xfree(parent);
    xfree(parent8);

    str_init(&q);
    str_addf(&q, "%s файл:\n%s\n\nРазмер данных: %lu байт",
             append ? "Дописать в" : "Записать", p, (unsigned long)strlen(content));
    if (!ask_confirm(ctx, append ? "Дописание в файл" : "Запись файла",
                     q.data ? q.data : "")) {
        str_free(&q);
        xfree(wp);
        return refuse();
    }
    str_free(&q);

    if (!file_write_w(wp, content, strlen(content), append)) {
        xfree(wp);
        return xstrdup("Не удалось записать файл (нет прав или файл занят).");
    }
    xfree(wp);

    str_init(&s);
    str_addf(&s, "%s: %s (%lu байт)", append ? "Дописано в файл" : "Записан файл",
             p, (unsigned long)strlen(content));
    return str_take(&s);
}

static char *t_write(const JVal *args, ToolCtx *ctx)
{
    return write_common(args, ctx, 0);
}

static char *t_append(const JVal *args, ToolCtx *ctx)
{
    return write_common(args, ctx, 1);
}

/* ================= реестр ================= */

static int w_ieq_n(const wchar_t *a, const wchar_t *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        wchar_t x = a[i], y = b[i];
        if (x >= L'A' && x <= L'Z') x = (wchar_t)(x + 32);
        if (y >= L'A' && y <= L'Z') y = (wchar_t)(y + 32);
        if (x != y) return 0;
        if (!x) return 1;
    }
    return 1;
}

/* Разбирает "HKLM\SOFTWARE\..." -> корневой ключ и подключ. */
static int parse_reg_key(const wchar_t *key, HKEY *root, const wchar_t **sub)
{
    static const struct { const wchar_t *name; HKEY key; } roots[] = {
        { L"HKEY_LOCAL_MACHINE", HKEY_LOCAL_MACHINE },
        { L"HKEY_CURRENT_USER",  HKEY_CURRENT_USER },
        { L"HKEY_CLASSES_ROOT",  HKEY_CLASSES_ROOT },
        { L"HKEY_USERS",         HKEY_USERS },
        { L"HKEY_CURRENT_CONFIG", HKEY_CURRENT_CONFIG },
        { L"HKLM", HKEY_LOCAL_MACHINE },
        { L"HKCU", HKEY_CURRENT_USER },
        { L"HKCR", HKEY_CLASSES_ROOT },
        { L"HKU",  HKEY_USERS },
        { L"HKCC", HKEY_CURRENT_CONFIG }
    };
    size_t i;

    if (!key || !*key) return 0;
    for (i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) {
        size_t n = wcslen(roots[i].name);
        if (w_ieq_n(key, roots[i].name, n) && (key[n] == L'\\' || key[n] == 0)) {
            *root = roots[i].key;
            *sub = (key[n] == L'\\') ? key + n + 1 : key + n;
            return 1;
        }
    }
    return 0;
}

static const char *reg_type_name(DWORD t)
{
    switch (t) {
    case REG_NONE:        return "REG_NONE";
    case REG_SZ:          return "REG_SZ";
    case REG_EXPAND_SZ:   return "REG_EXPAND_SZ";
    case REG_BINARY:      return "REG_BINARY";
    case REG_DWORD:       return "REG_DWORD";
    case REG_MULTI_SZ:    return "REG_MULTI_SZ";
    case REG_QWORD:       return "REG_QWORD";
    default:              return "REG_UNKNOWN";
    }
}

static void add_hex(Str *s, const unsigned char *data, size_t n)
{
    size_t i;
    size_t lim = (n > 512) ? 512 : n;
    for (i = 0; i < lim; i++) {
        str_addf(s, "%02X", data[i]);
        if (i + 1 < lim) str_addch(s, ' ');
    }
    if (n > lim) str_addf(s, " ... (ещё %lu байт)", (unsigned long)(n - lim));
}

static char *desc_registry_get(const JVal *args)
{
    const char *k = arg_str(args, "key");
    const char *v = arg_str(args, "value");
    Str s;
    str_init(&s);
    str_addf(&s, "Читаю из реестра: %s / %s", k ? k : "?",
             (v && *v) ? v : "(Default)");
    return str_take(&s);
}

static char *t_registry_get(const JVal *args, ToolCtx *ctx)
{
    const char *k = arg_str(args, "key");
    const char *v = arg_str(args, "value");
    double wow = arg_num(args, "wow64", 0.0);
    wchar_t *wk = NULL;
    wchar_t *wv = NULL;
    HKEY root = NULL;
    const wchar_t *sub = NULL;
    HKEY h = NULL;
    DWORD type = 0, cb = 0;
    unsigned char *buf = NULL;
    DWORD rc;
    REGSAM sam = KEY_READ;
    Str s;
    LONG q;

    if (!k || !*k) return xstrdup("Не указан ключ реестра (параметр key).");

    wk = u8_to_w(k);
    if (!wk) return xstrdup("Не удалось преобразовать имя ключа.");
    if (!parse_reg_key(wk, &root, &sub)) {
        xfree(wk);
        return xstrdup("Неизвестный корневой ключ реестра. Поддерживаются "
                       "HKLM, HKCU, HKCR, HKU, HKCC (и полные имена HKEY_*).");
    }
    if (sub && !*sub) sub = NULL;      /* открыть сам корневой ключ */

    if (v && *v && strcmp(v, "(Default)") != 0) wv = u8_to_w(v);
    if (wow != 0.0) sam |= KEY_WOW64_32KEY;

    rc = RegOpenKeyExW(root, sub, 0, sam, &h);
    xfree(wk);
    if (rc != ERROR_SUCCESS) {
        xfree(wv);
        str_init(&s);
        str_addf(&s, "Не удалось открыть ключ реестра «%s» (код ошибки %ld).",
                 k, (long)rc);
        return str_take(&s);
    }

    q = RegQueryValueExW(h, wv, NULL, &type, NULL, &cb);
    if (q != ERROR_SUCCESS) {
        RegCloseKey(h);
        str_init(&s);
        str_addf(&s, "Значение «%s» не найдено в ключе «%s» (код %ld).",
                 (v && *v) ? v : "(Default)", k, (long)q);
        xfree(wv);
        return str_take(&s);
    }

    /* Запас под выравнивание и завершающий нуль. */
    buf = (unsigned char *)xcalloc((size_t)cb + 8, 1);
    q = RegQueryValueExW(h, wv, NULL, &type, buf, &cb);
    RegCloseKey(h);
    xfree(wv);

    if (q != ERROR_SUCCESS) {
        xfree(buf);
        str_init(&s);
        str_addf(&s, "Не удалось прочитать значение реестра (код %ld).", (long)q);
        return str_take(&s);
    }

    str_init(&s);
    str_addf(&s, "Ключ: %s\nЗначение: %s\nТип: %s\nДанные: ",
             k, (v && *v) ? v : "(Default)", reg_type_name(type));

    switch (type) {
    case REG_SZ:
    case REG_EXPAND_SZ: {
        wchar_t *w = (wchar_t *)buf;
        size_t maxw = (size_t)cb / sizeof(wchar_t);
        char *u8;
        if (maxw > 0) w[maxw] = 0;
        w[maxw + 1] = 0;
        u8 = w_to_u8(w);
        str_addz(&s, u8 ? u8 : "");
        xfree(u8);
        break;
    }
    case REG_MULTI_SZ: {
        wchar_t *w = (wchar_t *)buf;
        size_t maxw = (size_t)cb / sizeof(wchar_t);
        size_t i = 0;
        if (maxw > 0) w[maxw] = 0;
        while (i < maxw && w[i]) {
            char *u8 = w_to_u8(w + i);
            str_addz(&s, u8 ? u8 : "");
            str_addch(&s, '\n');
            xfree(u8);
            while (i < maxw && w[i]) i++;
            i++;
        }
        break;
    }
    case REG_DWORD:
        if (cb >= 4) {
            DWORD d;
            memcpy(&d, buf, sizeof(d));
            str_addf(&s, "%lu (0x%08lX)", (unsigned long)d, (unsigned long)d);
        } else {
            str_addz(&s, "(повреждено)");
        }
        break;
    case REG_QWORD:
        if (cb >= 8) {
            unsigned long long q64;
            memcpy(&q64, buf, sizeof(q64));
            str_addf(&s, "%I64u (0x%016I64X)", q64, q64);
        } else {
            str_addz(&s, "(повреждено)");
        }
        break;
    default:
        add_hex(&s, buf, (size_t)cb);
        break;
    }

    xfree(buf);
    return str_take(&s);
}

static char *desc_registry_set(const JVal *args)
{
    const char *k = arg_str(args, "key");
    const char *v = arg_str(args, "value");
    const char *d = arg_str(args, "data");
    Str s;
    str_init(&s);
    str_addf(&s, "Записываю в реестр: %s / %s = %s", k ? k : "?",
             (v && *v) ? v : "(Default)", d ? d : "");
    return str_take(&s);
}

static char *t_registry_set(const JVal *args, ToolCtx *ctx)
{
    const char *k = arg_str(args, "key");
    const char *v = arg_str(args, "value");
    const char *d = arg_str(args, "data");
    const char *t = arg_str(args, "type");
    wchar_t *wk = NULL;
    wchar_t *wv = NULL;
    wchar_t *wd = NULL;
    HKEY root = NULL;
    const wchar_t *sub = NULL;
    HKEY h = NULL;
    DWORD rc;
    Str q;
    Str s;
    DWORD type = REG_SZ;
    DWORD created = 0;

    if (!k || !*k) return xstrdup("Не указан ключ реестра (параметр key).");
    if (!d) return xstrdup("Не указаны данные (параметр data).");
    if (!t || !*t) t = "REG_SZ";

    if (str_ieq(t, "REG_SZ")) type = REG_SZ;
    else if (str_ieq(t, "REG_EXPAND_SZ")) type = REG_EXPAND_SZ;
    else if (str_ieq(t, "REG_DWORD")) type = REG_DWORD;
    else return xstrdup("Неизвестный тип значения. Поддерживаются REG_SZ, "
                        "REG_EXPAND_SZ, REG_DWORD.");

    str_init(&q);
    str_addf(&q, "Записать в реестр:\n%s\nЗначение: %s\nТип: %s\nДанные: %s",
             k, (v && *v) ? v : "(Default)", t, d);
    if (!ask_confirm(ctx, "Изменение реестра", q.data ? q.data : "")) {
        str_free(&q);
        return refuse();
    }
    str_free(&q);

    wk = u8_to_w(k);
    if (!wk) return xstrdup("Не удалось преобразовать имя ключа.");
    if (!parse_reg_key(wk, &root, &sub)) {
        xfree(wk);
        return xstrdup("Неизвестный корневой ключ реестра. Поддерживаются "
                       "HKLM, HKCU, HKCR, HKU, HKCC.");
    }

    if (v && *v && strcmp(v, "(Default)") != 0) wv = u8_to_w(v);

    rc = RegCreateKeyExW(root, (sub && *sub) ? sub : NULL, 0, NULL, REG_OPTION_NON_VOLATILE,
                         KEY_SET_VALUE, NULL, &h, &created);
    xfree(wk);
    if (rc != ERROR_SUCCESS) {
        xfree(wv);
        str_init(&s);
        str_addf(&s, "Не удалось открыть/создать ключ реестра «%s» (код %ld).",
                 k, (long)rc);
        return str_take(&s);
    }

    if (type == REG_DWORD) {
        DWORD dw = 0;
        char *endp = NULL;
        unsigned long parsed = strtoul(d, &endp, 0);
        if (endp == d || (endp && *endp)) {
            RegCloseKey(h);
            xfree(wv);
            return xstrdup("Не удалось разобрать число для REG_DWORD "
                           "(допустимо 123 или 0x1F).");
        }
        dw = (DWORD)parsed;
        rc = RegSetValueExW(h, wv, 0, REG_DWORD, (const BYTE *)&dw, sizeof(dw));
    } else {
        wd = u8_to_w(d);
        if (!wd) {
            RegCloseKey(h);
            xfree(wv);
            return xstrdup("Не удалось преобразовать данные.");
        }
        rc = RegSetValueExW(h, wv, 0, type, (const BYTE *)wd,
                            (DWORD)((wcslen(wd) + 1) * sizeof(wchar_t)));
        xfree(wd);
    }

    RegCloseKey(h);
    xfree(wv);

    str_init(&s);
    if (rc != ERROR_SUCCESS) {
        str_addf(&s, "Не удалось записать значение в реестр (код %ld).", (long)rc);
    } else {
        str_addf(&s, "Записано: %s\\%s = %s (тип %s)%s", k,
                 (v && *v) ? v : "(Default)", d, t,
                 created ? "\nКлюч был создан." : "");
    }
    return str_take(&s);
}

/* ================= screenshot ================= */

static char *desc_screenshot(const JVal *args)
{
    const char *p = arg_str(args, "path");
    Str s;
    str_init(&s);
    if (p && *p) str_addf(&s, "Снимок экрана в файл: %s", p);
    else str_addz(&s, "Снимок экрана");
    return str_take(&s);
}

static char *t_screenshot(const JVal *args, ToolCtx *ctx)
{
    const char *p = arg_str(args, "path");
    wchar_t *wp = NULL;
    int w, h;
    HDC sdc = NULL, mdc = NULL;
    HBITMAP bmp = NULL;
    HGDIOBJ old = NULL;
    BITMAPINFO bi;
    size_t row, img_size, total;
    unsigned char *pixels = NULL;
    unsigned char *filebuf = NULL;
    HANDLE fh = INVALID_HANDLE_VALUE;
    DWORD written = 0;
    Str q;
    Str s;

    if (p && *p) {
        wp = u8_to_w(p);
    } else {
        wchar_t *exedir = exe_dir_w();
        wp = path_join_w(exedir, L"screenshot.bmp");
        xfree(exedir);
    }
    if (!wp) return xstrdup("Не удалось определить путь для снимка экрана.");

    {
        char *wp8 = w_to_u8(wp);
        str_init(&q);
        str_addf(&q, "Сделать снимок экрана и сохранить его в файл:\n%s",
                 wp8 ? wp8 : "?");
        xfree(wp8);
    }
    if (!ask_confirm(ctx, "Снимок экрана", q.data ? q.data : "")) {
        str_free(&q);
        xfree(wp);
        return refuse();
    }
    str_free(&q);

    prog(ctx, "Снимаю экран...");

    w = GetSystemMetrics(SM_CXSCREEN);
    h = GetSystemMetrics(SM_CYSCREEN);
    if (w <= 0 || h <= 0) {
        xfree(wp);
        return xstrdup("Не удалось определить размер экрана.");
    }

    sdc = GetDC(NULL);
    if (!sdc) { xfree(wp); return xstrdup("Не удалось получить контекст экрана."); }
    mdc = CreateCompatibleDC(sdc);
    bmp = CreateCompatibleBitmap(sdc, w, h);
    if (!mdc || !bmp) {
        if (mdc) DeleteDC(mdc);
        ReleaseDC(NULL, sdc);
        xfree(wp);
        return xstrdup("Не удалось создать буфер изображения.");
    }
    old = SelectObject(mdc, bmp);
    BitBlt(mdc, 0, 0, w, h, sdc, 0, 0, SRCCOPY);

    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = h;          /* снизу вверх, как в BMP */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;

    row = (((size_t)w * 3) + 3) & ~(size_t)3;
    img_size = row * (size_t)h;
    pixels = (unsigned char *)xmalloc(img_size);

    if (GetDIBits(mdc, bmp, 0, (UINT)h, pixels, &bi, DIB_RGB_COLORS) == 0) {
        xfree(pixels);
        SelectObject(mdc, old);
        DeleteObject(bmp);
        DeleteDC(mdc);
        ReleaseDC(NULL, sdc);
        xfree(wp);
        return xstrdup("Не удалось получить пиксели изображения.");
    }

    SelectObject(mdc, old);
    DeleteObject(bmp);
    DeleteDC(mdc);
    ReleaseDC(NULL, sdc);

    total = 14 + sizeof(BITMAPINFOHEADER) + img_size;
    filebuf = (unsigned char *)xmalloc(total);
    memset(filebuf, 0, 14 + sizeof(BITMAPINFOHEADER));

    /* BITMAPFILEHEADER */
    filebuf[0] = 'B';
    filebuf[1] = 'M';
    filebuf[2] = (unsigned char)(total & 0xFF);
    filebuf[3] = (unsigned char)((total >> 8) & 0xFF);
    filebuf[4] = (unsigned char)((total >> 16) & 0xFF);
    filebuf[5] = (unsigned char)((total >> 24) & 0xFF);
    filebuf[10] = (unsigned char)((14 + sizeof(BITMAPINFOHEADER)) & 0xFF);
    filebuf[11] = (unsigned char)(((14 + sizeof(BITMAPINFOHEADER)) >> 8) & 0xFF);

    memcpy(filebuf + 14, &bi.bmiHeader, sizeof(BITMAPINFOHEADER));
    {
        BITMAPINFOHEADER *hdr = (BITMAPINFOHEADER *)(filebuf + 14);
        hdr->biSizeImage = (DWORD)img_size;
    }
    memcpy(filebuf + 14 + sizeof(BITMAPINFOHEADER), pixels, img_size);
    xfree(pixels);

    fh = CreateFileW(wp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                     FILE_ATTRIBUTE_NORMAL, NULL);
    if (fh == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        xfree(filebuf);
        xfree(wp);
        str_init(&s);
        str_addf(&s, "Не удалось создать файл снимка экрана (код ошибки %lu).",
                 (unsigned long)err);
        return str_take(&s);
    }
    {
        BOOL ok = WriteFile(fh, filebuf, (DWORD)total, &written, NULL);
        CloseHandle(fh);
        if (!ok || written != (DWORD)total) {
            xfree(filebuf);
            xfree(wp);
            return xstrdup("Не удалось записать файл снимка экрана.");
        }
    }
    xfree(filebuf);

    {
        char *wp8 = w_to_u8(wp);
        str_init(&s);
        str_addf(&s, "Снимок экрана сохранён: %s\nРазмер: %d x %d, файл %lu байт",
                 wp8 ? wp8 : "?", w, h, (unsigned long)total);
        xfree(wp8);
        xfree(wp);
    }
    return str_take(&s);
}

/* ================= ввод: click / type / key ================= */

static char *desc_click(const JVal *args)
{
    Str s;
    str_init(&s);
    str_addf(&s, "Клик мышью в точке (%d, %d)",
             (int)arg_num(args, "x", 0.0), (int)arg_num(args, "y", 0.0));
    return str_take(&s);
}

static char *t_click(const JVal *args, ToolCtx *ctx)
{
    double x = arg_num(args, "x", -1.0);
    double y = arg_num(args, "y", -1.0);
    Str q;
    Str s;

    if (x < 0.0 || y < 0.0) return xstrdup("Не указаны координаты (параметры x и y).");

    str_init(&q);
    str_addf(&q, "Кликнуть левой кнопкой мыши в точке (%d, %d).", (int)x, (int)y);
    if (!ask_confirm(ctx, "Клик мышью", q.data ? q.data : "")) {
        str_free(&q);
        return refuse();
    }
    str_free(&q);

    if (!SetCursorPos((int)x, (int)y)) {
        DWORD err = GetLastError();
        str_init(&s);
        str_addf(&s, "Не удалось переместить курсор (код ошибки %lu).", (unsigned long)err);
        return str_take(&s);
    }
    Sleep(30);
    mouse_event(MOUSEEVENTF_LEFTDOWN, 0, 0, 0, 0);
    mouse_event(MOUSEEVENTF_LEFTUP, 0, 0, 0, 0);

    str_init(&s);
    str_addf(&s, "Клик выполнен в точке (%d, %d).", (int)x, (int)y);
    return str_take(&s);
}

static char *desc_type(const JVal *args)
{
    const char *t = arg_str(args, "text");
    Str s;
    str_init(&s);
    if (t) str_addf(&s, "Печатаю текст (%lu символов)", (unsigned long)strlen(t));
    else str_addz(&s, "Печатаю текст");
    return str_take(&s);
}

static char *t_type(const JVal *args, ToolCtx *ctx)
{
    const char *t = arg_str(args, "text");
    wchar_t *wt;
    size_t n, i;
    Str q;
    Str s;
    int sent = 0;

    if (!t || !*t) return xstrdup("Не указан текст (параметр text).");

    str_init(&q);
    /* Показываем сам текст: подтверждение по одному количеству символов
     * не информирует пользователя о том, что реально будет введено. */
    {
        size_t tlen = strlen(t);
        size_t show = u8_cut(t, 500);
        char *head = (char *)xmalloc(show + 1);
        memcpy(head, t, show);
        head[show] = 0;
        str_addf(&q, "Напечатать текст (%lu символов):\n«%s»", (unsigned long)tlen, head);
        xfree(head);
        if (show < tlen) str_addz(&q, "\n…(показана только первая часть текста)");
    }
    if (!ask_confirm(ctx, "Ввод текста", q.data ? q.data : "")) {
        str_free(&q);
        return refuse();
    }
    str_free(&q);

    wt = u8_to_w(t);
    if (!wt) return xstrdup("Не удалось преобразовать текст.");
    n = wcslen(wt);

    /* Отправляем пачками, чтобы не забивать очередь ввода. */
    for (i = 0; i < n; ) {
        INPUT in[64];
        size_t chunk = n - i;
        size_t k;
        UINT sent_now;
        if (chunk > 32) chunk = 32;
        for (k = 0; k < chunk; k++) {
            memset(&in[k * 2], 0, sizeof(INPUT));
            in[k * 2].type = INPUT_KEYBOARD;
            in[k * 2].ki.wVk = 0;
            in[k * 2].ki.wScan = wt[i + k];
            in[k * 2].ki.dwFlags = KEYEVENTF_UNICODE;

            memset(&in[k * 2 + 1], 0, sizeof(INPUT));
            in[k * 2 + 1].type = INPUT_KEYBOARD;
            in[k * 2 + 1].ki.wVk = 0;
            in[k * 2 + 1].ki.wScan = wt[i + k];
            in[k * 2 + 1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        }
        sent_now = SendInput((UINT)(chunk * 2), in, sizeof(INPUT));
        if (sent_now != (UINT)(chunk * 2)) {
            DWORD e = GetLastError();
            xfree(wt);
            str_init(&s);
            str_addf(&s, "Не удалось отправить ввод: Windows приняла %u из %u событий "
                         "(код %lu). Возможно, ввод заблокирован UIPI или другим процессом.",
                     (unsigned)sent_now, (unsigned)(chunk * 2), (unsigned long)e);
            return str_take(&s);
        }
        sent += (int)sent_now;
        i += chunk;
        if (is_stopped(ctx)) break;
        Sleep(5);
    }
    xfree(wt);

    str_init(&s);
    if ((size_t)(sent / 2) < n)
        str_addf(&s, "Отправлено символов: %lu из %lu (ввод прерван).",
                 (unsigned long)(sent / 2), (unsigned long)n);
    else
        str_addf(&s, "Напечатано символов: %lu.", (unsigned long)n);
    return str_take(&s);
}

static char *desc_key(const JVal *args)
{
    const char *c = arg_str(args, "combo");
    Str s;
    str_init(&s);
    str_addf(&s, "Нажимаю комбинацию клавиш: %s", (c && *c) ? c : "?");
    return str_take(&s);
}

typedef struct { const char *name; WORD vk; } VkName;

static const VkName g_vk_mods[] = {
    { "ctrl", VK_CONTROL }, { "control", VK_CONTROL },
    { "alt", VK_MENU },     { "shift", VK_SHIFT },
    { "win", VK_LWIN },     { "windows", VK_LWIN }
};

static const VkName g_vk_keys[] = {
    { "enter", VK_RETURN }, { "return", VK_RETURN },
    { "esc", VK_ESCAPE },   { "escape", VK_ESCAPE },
    { "tab", VK_TAB },      { "space", VK_SPACE },
    { "backspace", VK_BACK }, { "back", VK_BACK },
    { "delete", VK_DELETE }, { "del", VK_DELETE },
    { "insert", VK_INSERT }, { "ins", VK_INSERT },
    { "home", VK_HOME },    { "end", VK_END },
    { "pageup", VK_PRIOR }, { "pgup", VK_PRIOR },
    { "pagedown", VK_NEXT },{ "pgdn", VK_NEXT },
    { "up", VK_UP },        { "down", VK_DOWN },
    { "left", VK_LEFT },    { "right", VK_RIGHT },
    { "printscreen", VK_SNAPSHOT }, { "pause", VK_PAUSE },
    { "f1", VK_F1 }, { "f2", VK_F2 }, { "f3", VK_F3 }, { "f4", VK_F4 },
    { "f5", VK_F5 }, { "f6", VK_F6 }, { "f7", VK_F7 }, { "f8", VK_F8 },
    { "f9", VK_F9 }, { "f10", VK_F10 }, { "f11", VK_F11 }, { "f12", VK_F12 }
};

static int vk_lookup(const VkName *tab, size_t n, const char *name, WORD *vk)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (str_ieq(tab[i].name, name)) { *vk = tab[i].vk; return 1; }
    }
    return 0;
}

/* Одиночный символ: буквы и цифры. */
static int vk_single_char(const char *name, WORD *vk)
{
    char c;
    if (!name || strlen(name) != 1) return 0;
    c = name[0];
    if (c >= 'a' && c <= 'z') { *vk = (WORD)(c - 'a' + 'A'); return 1; }
    if (c >= 'A' && c <= 'Z') { *vk = (WORD)c; return 1; }
    if (c >= '0' && c <= '9') { *vk = (WORD)c; return 1; }
    return 0;
}

static char *t_key(const JVal *args, ToolCtx *ctx)
{
    const char *c = arg_str(args, "combo");
    char buf[128];
    char *tok;
    WORD mods[8];
    int nmods = 0;
    WORD key = 0;
    int have_key = 0;
    Str q;
    Str s;
    INPUT in[20];
    int ni = 0;
    int i;

    if (!c || !*c) return xstrdup("Не указана комбинация (параметр combo).");
    set_str(buf, sizeof(buf), c);

    str_init(&q);
    str_addf(&q, "Нажать комбинацию клавиш: %s", c);
    if (!ask_confirm(ctx, "Нажатие клавиш", q.data ? q.data : "")) {
        str_free(&q);
        return refuse();
    }
    str_free(&q);

    /* Разбор: разделители '+' и пробелы. */
    tok = buf;
    while (tok && *tok) {
        char *next;
        char *name;
        while (*tok == ' ' || *tok == '\t') tok++;
        next = tok;
        while (*next && *next != '+' && *next != ' ' && *next != '\t') next++;
        if (*next) { *next = 0; next++; } else next = NULL;
        name = tok;
        tok = next;
        if (!*name) continue;

        {
            WORD vk = 0;
            if (vk_lookup(g_vk_mods, sizeof(g_vk_mods) / sizeof(g_vk_mods[0]), name, &vk)) {
                if (nmods < (int)(sizeof(mods) / sizeof(mods[0]))) mods[nmods++] = vk;
                continue;
            }
            if (have_key) {
                str_init(&s);
                str_addf(&s, "В комбинации указано больше одной клавиши: «%s».", c);
                return str_take(&s);
            }
            if (vk_lookup(g_vk_keys, sizeof(g_vk_keys) / sizeof(g_vk_keys[0]), name, &vk) ||
                vk_single_char(name, &vk)) {
                key = vk;
                have_key = 1;
                continue;
            }
            str_init(&s);
            str_addf(&s, "Неизвестная клавиша: «%s». Допустимы ctrl, alt, shift, win, "
                         "enter, esc, tab, space, backspace, delete, стрелки, home, end, "
                         "F1..F12, буквы и цифры.", name);
            return str_take(&s);
        }
    }
    if (!have_key) {
        /* Только модификаторы — нажимаем их сами. */
        if (nmods == 0) return xstrdup("Не удалось разобрать комбинацию клавиш.");
    }

    memset(in, 0, sizeof(in));
    for (i = 0; i < nmods && ni < (int)(sizeof(in) / sizeof(INPUT)); i++) {
        in[ni].type = INPUT_KEYBOARD;
        in[ni].ki.wVk = mods[i];
        ni++;
    }
    if (have_key && ni + 2 <= (int)(sizeof(in) / sizeof(INPUT))) {
        in[ni].type = INPUT_KEYBOARD;
        in[ni].ki.wVk = key;
        ni++;
        in[ni].type = INPUT_KEYBOARD;
        in[ni].ki.wVk = key;
        in[ni].ki.dwFlags = KEYEVENTF_KEYUP;
        ni++;
    }
    for (i = nmods - 1; i >= 0 && ni < (int)(sizeof(in) / sizeof(INPUT)); i--) {
        in[ni].type = INPUT_KEYBOARD;
        in[ni].ki.wVk = mods[i];
        in[ni].ki.dwFlags = KEYEVENTF_KEYUP;
        ni++;
    }

    {
        UINT sent = SendInput((UINT)ni, in, sizeof(INPUT));
        str_init(&s);
        if (sent != (UINT)ni) {
            str_addf(&s, "Не удалось нажать комбинацию «%s»: Windows приняла %u из %d "
                         "событий (код %lu).",
                     c, (unsigned)sent, ni, (unsigned long)GetLastError());
        } else {
            str_addf(&s, "Комбинация нажата: %s", c);
        }
    }
    return str_take(&s);
}

/* ================= wait ================= */

static char *desc_wait(const JVal *args)
{
    Str s;
    str_init(&s);
    str_addf(&s, "Ожидание %d с", (int)arg_num(args, "seconds", 1.0));
    return str_take(&s);
}

static char *t_wait(const JVal *args, ToolCtx *ctx)
{
    double sec = arg_num(args, "seconds", 1.0);
    double t0;
    Str s;

    if (sec < 0.0) sec = 0.0;
    if (sec > 300.0) sec = 300.0;

    t0 = now_ms();
    while (now_ms() - t0 < sec * 1000.0) {
        if (is_stopped(ctx)) {
            str_init(&s);
            str_addf(&s, "Ожидание прервано пользователем (прошло %.1f с из %.1f).",
                     (now_ms() - t0) / 1000.0, sec);
            return str_take(&s);
        }
        Sleep(100);
    }

    str_init(&s);
    str_addf(&s, "Ожидание завершено: %.1f с.", sec);
    return str_take(&s);
}

/* ================= таблица действий ================= */

const ToolDef g_tools_fs[] = {
    { "run", "danger",
      "{\"action\":\"run\",\"command\":\"cmd /c dir C:\\\\\",\"timeout\":120}",
      desc_run, t_run },
    { "open", "confirm",
      "{\"action\":\"open\",\"path\":\"C:\\\\Windows\\\\notepad.exe\"}",
      desc_open, t_open },
    { "list", "safe",
      "{\"action\":\"list\",\"path\":\"C:\\\\Windows\"}",
      desc_list, t_list },
    { "find", "safe",
      "{\"action\":\"find\",\"path\":\"C:\\\\Windows\\\\inf\",\"mask\":\"*.inf\",\"max\":100}",
      desc_find, t_find },
    { "read", "safe",
      "{\"action\":\"read\",\"path\":\"C:\\\\boot.ini\"}",
      desc_read, t_read },
    { "write", "confirm",
      "{\"action\":\"write\",\"path\":\"C:\\\\temp\\\\note.txt\",\"content\":\"текст\"}",
      desc_write, t_write },
    { "append", "confirm",
      "{\"action\":\"append\",\"path\":\"C:\\\\temp\\\\note.txt\",\"content\":\"ещё строка\"}",
      desc_append, t_append },
    { "registry_get", "safe",
      "{\"action\":\"registry_get\",\"key\":\"HKLM\\\\SOFTWARE\\\\Microsoft\\\\Windows\\\\CurrentVersion\",\"value\":\"ProgramFilesDir\"}",
      desc_registry_get, t_registry_get },
    { "registry_set", "danger",
      "{\"action\":\"registry_set\",\"key\":\"HKCU\\\\Software\\\\Agent7XP\",\"value\":\"Test\",\"data\":\"1\",\"type\":\"REG_SZ\"}",
      desc_registry_set, t_registry_set },
    { "screenshot", "confirm",
      "{\"action\":\"screenshot\",\"path\":\"C:\\\\temp\\\\screen.bmp\"}",
      desc_screenshot, t_screenshot },
    { "click", "danger",
      "{\"action\":\"click\",\"x\":100,\"y\":100}",
      desc_click, t_click },
    { "type", "danger",
      "{\"action\":\"type\",\"text\":\"Привет\"}",
      desc_type, t_type },
    { "key", "danger",
      "{\"action\":\"key\",\"combo\":\"ctrl+shift+esc\"}",
      desc_key, t_key },
    { "wait", "safe",
      "{\"action\":\"wait\",\"seconds\":5}",
      desc_wait, t_wait }
};

const size_t g_tools_fs_count = sizeof(g_tools_fs) / sizeof(g_tools_fs[0]);
