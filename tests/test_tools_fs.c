/* Agent7XP — тест модуля действий «Файлы и ввод».
 * Реальный ввод (click/type/key) НЕ выполняется: confirm возвращает 0. */
#include "../src/tools.h"
#include "../src/util.h"
#include "../src/json.h"

#include <stdio.h>
#include <string.h>
#include <windows.h>

static int g_fail = 0;
static int g_pass = 0;
static int g_confirm_calls = 0;
static int g_allow = 1;          /* что возвращает confirm */

static void check(int cond, const char *what)
{
    if (cond) { g_pass++; printf("  [ok]   %s\n", what); }
    else      { g_fail++; printf("  [FAIL] %s\n", what); }
}

static int test_confirm(const char *title, const char *text, void *ud)
{
    (void)title; (void)text; (void)ud;
    g_confirm_calls++;
    return g_allow;
}

static void test_progress(const char *msg, void *ud)
{
    (void)msg; (void)ud;
}

/* Сборка аргументов: 1 или 2 строковых параметра. */
static JVal *args1(const char *k1, const char *v1)
{
    Str s;
    JVal *j;
    char *t;
    str_init(&s);
    str_addch(&s, '{');
    json_write_key(&s, k1);
    json_write_str(&s, v1);
    str_addch(&s, '}');
    t = str_take(&s);
    j = json_parse_str(t, NULL, 0);
    xfree(t);
    return j;
}

static JVal *args2(const char *k1, const char *v1, const char *k2, const char *v2)
{
    Str s;
    JVal *j;
    char *t;
    str_init(&s);
    str_addch(&s, '{');
    json_write_key(&s, k1);
    json_write_str(&s, v1);
    str_addch(&s, ',');
    json_write_key(&s, k2);
    json_write_str(&s, v2);
    str_addch(&s, '}');
    t = str_take(&s);
    j = json_parse_str(t, NULL, 0);
    xfree(t);
    return j;
}

static char *call(const char *action, JVal *args, ToolCtx *ctx)
{
    size_t i;
    for (i = 0; i < g_tools_fs_count; i++) {
        if (strcmp(g_tools_fs[i].name, action) == 0) {
            char *r = g_tools_fs[i].run(args, ctx);
            return r ? r : xstrdup("(пустой результат)");
        }
    }
    return xstrdup("(действие не найдено)");
}

static char *call_free(const char *action, JVal *args, ToolCtx *ctx)
{
    char *r = call(action, args, ctx);
    return r;
}

static wchar_t *g_tmpdir = NULL;

static char *tmp_path_u8(const wchar_t *name)
{
    wchar_t *p = path_join_w(g_tmpdir, name);
    char *u8 = p ? w_to_u8(p) : NULL;
    xfree(p);
    return u8;
}

int main(void)
{
    ToolCtx ctx;
    char *r;
    JVal *a;
    wchar_t *sub;
    char *p_note, *p_other, *p_shot;

    printf("Agent7XP — тест tools_fs\n");
    printf("действий в таблице: %lu\n", (unsigned long)g_tools_fs_count);
    check(g_tools_fs_count == 14, "в таблице 14 действий");

    memset(&ctx, 0, sizeof(ctx));
    ctx.confirm = test_confirm;
    ctx.progress = test_progress;
    ctx.ud = NULL;
    ctx.stop_flag = NULL;

    /* ---- временный каталог (рядом с EXE: %TEMP% в этой среде недоступен
     *      для 32-битного процесса — CreateFile даёт ERROR_ACCESS_DENIED) ---- */
    {
        wchar_t *exedir = exe_dir_w();
        sub = exedir ? path_join_w(exedir, L"a7_test_fs") : NULL;
        xfree(exedir);
    }
    if (!sub) { printf("не удалось построить путь временного каталога\n"); return 1; }
    if (!dir_exists_w(sub) && !mkdirs_w(sub)) {
        printf("не удалось создать временный каталог\n");
        return 1;
    }
    g_tmpdir = sub;

    p_note = tmp_path_u8(L"note.txt");
    p_other = tmp_path_u8(L"other.txt");
    p_shot = tmp_path_u8(L"shot.bmp");

    /* ---- write ---- */
    printf("\n== write / read / append / read ==\n");
    g_allow = 1;
    a = args2("path", p_note, "content", "Привет, мир!\nСтрока 2\n");
    r = call_free("write", a, &ctx);
    json_free(a);
    printf("  write: %s\n", r);
    check(strstr(r, "Записан файл") != NULL, "write вернул подтверждение");
    xfree(r);

    a = args1("path", p_note);
    r = call_free("read", a, &ctx);
    json_free(a);
    check(strstr(r, "Привет, мир!") != NULL, "read вернул содержимое");
    check(strstr(r, "Строка 2") != NULL, "read вернул вторую строку");
    xfree(r);

    a = args2("path", p_note, "content", "Дописано.\n");
    r = call_free("append", a, &ctx);
    json_free(a);
    check(strstr(r, "Дописано в файл") != NULL, "append вернул подтверждение");
    xfree(r);

    a = args1("path", p_note);
    r = call_free("read", a, &ctx);
    json_free(a);
    check(strstr(r, "Привет, мир!") != NULL, "исходный текст на месте");
    check(strstr(r, "Дописано.") != NULL, "дописанный текст на месте");
    xfree(r);

    /* запись в несуществующий каталог — понятная ошибка, файл не создаётся */
    {
        char bad[512];
        _snprintf(bad, sizeof(bad) - 1, "%s\\no_such_dir\\x.txt", p_note);
        bad[sizeof(bad) - 1] = 0;
        a = args2("path", bad, "content", "x");
        r = call_free("write", a, &ctx);
        json_free(a);
        check(strstr(r, "Родительский каталог не существует") != NULL,
              "write в несуществующий каталог -> понятная ошибка");
        xfree(r);
    }

    /* ---- list ---- */
    printf("\n== list ==\n");
    {
        char *dir8 = w_to_u8(g_tmpdir);
        a = args1("path", dir8 ? dir8 : ".");
        r = call_free("list", a, &ctx);
        json_free(a);
        printf("%s\n", r);
        check(strstr(r, "note.txt") != NULL, "list содержит note.txt");
        check(strstr(r, "файл") != NULL, "list помечает тип «файл»");
        xfree(r);
        xfree(dir8);
    }

    /* ---- find ---- */
    printf("\n== find ==\n");
    {
        char *dir8 = w_to_u8(g_tmpdir);
        a = args2("path", dir8 ? dir8 : ".", "mask", "*.txt");
        r = call_free("find", a, &ctx);
        json_free(a);
        printf("%s\n", r);
        check(strstr(r, "note.txt") != NULL, "find по *.txt нашёл note.txt");
        check(strstr(r, "Найдено:") != NULL, "find выводит итог");
        xfree(r);

        /* расширение без звёздочки */
        a = args2("path", dir8 ? dir8 : ".", "mask", ".txt");
        r = call_free("find", a, &ctx);
        json_free(a);
        check(strstr(r, "note.txt") != NULL, "find по .txt тоже работает");
        xfree(r);

        a = args2("path", dir8 ? dir8 : ".", "mask", "*.bmp");
        r = call_free("find", a, &ctx);
        json_free(a);
        check(strstr(r, "Найдено: 0") != NULL, "find по *.bmp ничего не нашёл");
        xfree(r);
        xfree(dir8);
    }

    /* ---- registry_get ---- */
    printf("\n== registry_get ==\n");
    a = args2("key", "HKLM\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion",
              "value", "ProgramFilesDir");
    r = call_free("registry_get", a, &ctx);
    json_free(a);
    printf("  %s\n", r);
    check(strstr(r, "REG_SZ") != NULL, "registry_get вернул тип REG_SZ");
    check(strstr(r, "Program Files") != NULL, "registry_get вернул путь Program Files");
    xfree(r);

    a = args2("key", "HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion",
              "value", "ProgramFilesDir");
    r = call_free("registry_get", a, &ctx);
    json_free(a);
    check(strstr(r, "REG_SZ") != NULL, "полное имя HKEY_LOCAL_MACHINE работает");
    xfree(r);

    a = args2("key", "HKLM\\SOFTWARE\\NoSuchKeyAgent7XP", "value", "X");
    r = call_free("registry_get", a, &ctx);
    json_free(a);
    check(strstr(r, "Не удалось открыть ключ") != NULL, "несуществующий ключ -> понятная ошибка");
    xfree(r);

    a = args1("key", "HKXX\\SOFTWARE");
    r = call_free("registry_get", a, &ctx);
    json_free(a);
    check(strstr(r, "Неизвестный корневой ключ") != NULL, "неизвестный корень -> понятная ошибка");
    xfree(r);

    /* ---- run ---- */
    printf("\n== run ==\n");
    a = args2("command", "cmd /c echo hello", "timeout", "30");
    r = call_free("run", a, &ctx);
    json_free(a);
    printf("%s\n", r);
    check(strstr(r, "hello") != NULL, "вывод команды содержит hello");
    check(strstr(r, "Код возврата: 0") != NULL, "код возврата 0");
    xfree(r);

    /* ---- screenshot ---- */
    printf("\n== screenshot ==\n");
    a = args1("path", p_shot);
    r = call_free("screenshot", a, &ctx);
    json_free(a);
    printf("  %s\n", r);
    check(strstr(r, "Снимок экрана сохранён") != NULL, "screenshot вернул путь");
    xfree(r);
    {
        wchar_t *ws = u8_to_w(p_shot);
        char *raw;
        size_t n = 0;
        check(ws && file_exists_w(ws), "файл снимка создан");
        raw = ws ? file_read_raw(ws, &n) : NULL;
        check(raw != NULL && n > 54, "файл снимка непустой");
        check(raw && raw[0] == 'B' && raw[1] == 'M', "файл начинается с \"BM\"");
        if (raw) printf("  размер BMP: %lu байт\n", (unsigned long)n);
        xfree(raw);
        xfree(ws);
    }

    /* ---- опасные действия: отказ ---- */
    printf("\n== отказ пользователя (реальный ввод не выполняется) ==\n");
    g_allow = 0;
    g_confirm_calls = 0;

    a = args2("x", "100", "y", "100");
    r = call_free("click", a, &ctx);
    json_free(a);
    check(strcmp(r, "Пользователь отклонил действие.") == 0, "click при отказе -> отказ");
    xfree(r);

    a = args1("text", "Привет");
    r = call_free("type", a, &ctx);
    json_free(a);
    check(strcmp(r, "Пользователь отклонил действие.") == 0, "type при отказе -> отказ");
    xfree(r);

    a = args1("combo", "ctrl+shift+esc");
    r = call_free("key", a, &ctx);
    json_free(a);
    check(strcmp(r, "Пользователь отклонил действие.") == 0, "key при отказе -> отказ");
    xfree(r);

    a = args1("combo", "несуществующая-клавиша");
    r = call_free("key", a, &ctx);
    json_free(a);
    check(strcmp(r, "Пользователь отклонил действие.") == 0,
          "key с неизвестной клавишей при отказе -> отказ (ввод не выполняется)");
    xfree(r);

    a = args2("command", "cmd /c echo nope", "timeout", "10");
    r = call_free("run", a, &ctx);
    json_free(a);
    check(strcmp(r, "Пользователь отклонил действие.") == 0, "run при отказе -> отказ");
    xfree(r);

    a = args2("key", "HKCU\\Software\\Agent7XP", "data", "1");
    r = call_free("registry_set", a, &ctx);
    json_free(a);
    check(strcmp(r, "Пользователь отклонил действие.") == 0, "registry_set при отказе -> отказ");
    xfree(r);

    check(g_confirm_calls == 6, "confirm вызван для каждого опасного действия");

    /* ctx->confirm == NULL — тоже отказ */
    {
        ToolCtx nctx;
        memset(&nctx, 0, sizeof(nctx));
        a = args2("x", "10", "y", "10");
        r = call_free("click", a, &nctx);
        json_free(a);
        check(strcmp(r, "Пользователь отклонил действие.") == 0,
              "click при ctx->confirm == NULL -> отказ");
        xfree(r);
    }

    /* ---- wait ---- */
    printf("\n== wait ==\n");
    g_allow = 1;
    {
        double t0 = now_ms();
        a = args1("seconds", "0.5");
        r = call_free("wait", a, &ctx);
        json_free(a);
        check(strstr(r, "Ожидание завершено") != NULL, "wait завершился");
        check(now_ms() - t0 >= 400.0, "wait действительно ждал");
        xfree(r);
    }

    /* ---- очистка ---- */
    {
        wchar_t *w1 = u8_to_w(p_note);
        wchar_t *w2 = u8_to_w(p_other);
        wchar_t *w3 = u8_to_w(p_shot);
        if (w1) { file_delete_w(w1); xfree(w1); }
        if (w2) { file_delete_w(w2); xfree(w2); }
        if (w3) { file_delete_w(w3); xfree(w3); }
        RemoveDirectoryW(g_tmpdir);
    }
    xfree(p_note);
    xfree(p_other);
    xfree(p_shot);
    xfree(g_tmpdir);

    printf("\nИТОГО: успешно %d, ошибок %d\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
