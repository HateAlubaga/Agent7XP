/* Agent7XP — offline-тест JSON: границы err-буфера, вложенность, обрезка.
 * Проверяет, что ошибки парсинга корректно завершаются нулём даже при
 * крошечном err-буфере, а текст без завершающего нуля разбирается по len. */
#include <stdio.h>
#include <string.h>
#include "../src/json.h"
#include "../src/util.h"

static int passed = 0, failed = 0;

static void check(int cond, const char *name)
{
    if (cond) { passed++; printf("PASS: %s\n", name); }
    else      { failed++; printf("FAIL: %s\n", name); }
}

/* Каждый байт err до errlen-1 не должен остаться неинициализированным мусором:
 * проверяем только наличие завершающего нуля в пределах буфера. */
static int err_terminated(const char *buf, size_t len)
{
    size_t i;
    for (i = 0; i < len; i++) if (buf[i] == 0) return 1;
    return 0;
}

static void expect_error(const char *text, size_t len, size_t errcap, const char *name)
{
    char err[64];
    JVal *v;
    memset(err, 'X', sizeof err);
    v = json_parse(text, len, err, errcap);
    check(v == NULL, name);
    if (v) json_free(v);
    check(errcap == 0 || err_terminated(err, errcap), "err завершён нулём в пределах буфера");
}

int main(void)
{
    char deep[512];
    char *p;
    JVal *v;
    size_t i;
    char err[128];

    log_init(NULL);

    /* 1. errlen = 0 не должен ничего писать */
    v = json_parse("", 0, NULL, 0);
    check(v == NULL, "пустой текст -> NULL");
    v = json_parse("   ", 3, NULL, 0);
    check(v == NULL, "пробелы -> NULL");

    /* 2. крошечные буферы ошибок */
    expect_error("not json", 8, 1, "ошибка при errlen=1");
    expect_error("not json", 8, 2, "ошибка при errlen=2");
    expect_error("{\"a\":}", 6, 4, "ошибка при errlen=4");

    /* 3. текст без завершающего нуля: разбор строго по len */
    {
        char raw[9];
        memcpy(raw, "{\"a\":1}", 7);
        raw[7] = 'Z'; raw[8] = 'Z';       /* мусор сразу после валидного JSON */
        memset(err, 0, sizeof err);
        v = json_parse(raw, 7, err, sizeof err);
        check(v != NULL, "валидный JSON без NUL разобран по len");
        check(v && json_get_int(v, "a", 0) == 1, "значение a == 1");
        if (v) json_free(v);
    }

    /* 4. слишком глубокая вложенность — ошибка, не переполнение стека */
    p = deep;
    for (i = 0; i < 400; i++) *p++ = '[';
    *p = 0;
    expect_error(deep, (size_t)(p - deep), sizeof err, "400 уровней вложенности -> ошибка");

    /* 5. незакрытая строка */
    expect_error("{\"a\":\"oops", 10, sizeof err, "незакрытая строка -> ошибка");
    expect_error("{\"a\":\"\\u12\"}", 12, sizeof err, "неверный \\u -> ошибка");

    /* 6. литералы и числа */
    v = json_parse_str("{\"t\":true,\"f\":false,\"n\":null,\"x\":-12.5e2}", err, sizeof err);
    check(v != NULL, "литералы/числа разобраны");
    if (v) {
        check(json_get_bool(v, "t", 0) == 1, "true");
        check(json_get_bool(v, "f", 1) == 0, "false");
        check(json_get_int(v, "x", 0) == -1250, "-12.5e2 == -1250");
        json_free(v);
    }

    /* 7. валидный JSON с очень маленьким err-буфером не должен падать */
    memset(err, 'X', sizeof err);
    v = json_parse("{", 1, err, 1);
    check(v == NULL && err[0] == 0, "err[0]=0 при errlen=1");

    printf("\nRESULT: passed %d, failed %d\n", passed, failed);
    log_close();
    return failed ? 1 : 0;
}
