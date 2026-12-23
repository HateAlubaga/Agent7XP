/* Agent7XP — offline-тест криптографического ГСЧ.
 * Собирается с -DA7_CRYPTO_RAND_TEST (см. build/run_tests.ps1).
 * Проверяет: отказ обоих backend не даёт предсказуемых данных, буфер
 * затирается, а успешный путь возвращает разные криптослучайные значения. */
#define A7_CRYPTO_RAND_TEST 1
#include <stdio.h>
#include <string.h>
#include "../src/crypto_rand.h"
#include "../src/util.h"

static int passed = 0, failed = 0;

static void check(int cond, const char *name)
{
    if (cond) { passed++; printf("PASS: %s\n", name); }
    else      { failed++; printf("FAIL: %s\n", name); }
}

static int all_zero(const unsigned char *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) if (p[i] != 0) return 0;
    return 1;
}

int main(void)
{
    unsigned char a[32], b[32];
    char hex[33];
    int i, nonzero = 0;

    log_init(NULL);

    a7_random_test_set_failure(1);
    memset(a, 0xAA, sizeof a);
    check(a7_random(a, sizeof a) == -1, "отказ ГСЧ: a7_random возвращает -1");
    check(all_zero(a, sizeof a), "отказ ГСЧ: буфер затёрт нулями (нет частичных данных)");
    memset(hex, 'X', sizeof hex);
    check(a7_random_hex(hex, sizeof hex) == -1, "отказ ГСЧ: a7_random_hex возвращает -1");
    check(hex[0] == 0, "отказ ГСЧ: a7_random_hex не оставляет hex-строку");
    a7_random_test_set_failure(0);

    check(a7_random(NULL, 4) == -1, "a7_random(NULL, 4) = ошибка");
    check(a7_random(a, 0) == 0, "a7_random(buf, 0) = успех без записи");

    memset(a, 0, sizeof a);
    memset(b, 0, sizeof b);
    check(a7_random(a, sizeof a) == 0, "успешный вызов a7_random");
    check(a7_random(b, sizeof b) == 0, "второй успешный вызов a7_random");
    for (i = 0; i < (int)sizeof a; i++) if (a[i]) nonzero++;
    check(nonzero > 0, "буфер заполнен ненулевыми байтами");
    check(memcmp(a, b, sizeof a) != 0, "два вызова дают разные значения");

    check(a7_random_hex(hex, sizeof hex) == 0, "a7_random_hex(33) = успех");
    check(strlen(hex) == 32, "a7_random_hex пишет ровно 32 hex-символа");
    for (i = 0; i < 32; i++) {
        char c = hex[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) break;
    }
    check(i == 32, "a7_random_hex содержит только [0-9a-f]");

    printf("\nRESULT: passed %d, failed %d\n", passed, failed);
    log_close();
    return failed ? 1 : 0;
}
