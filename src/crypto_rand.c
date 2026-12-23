/* Agent7XP — криптостойкие случайные числа (CryptGenRandom, Windows XP+). */
#include "crypto_rand.h"
#include "util.h"

#include <windows.h>
#include <wincrypt.h>
#include <string.h>

/* Прототип RtlGenRandom (SystemFunction036) — второй криптостойкий backend XP. */
typedef BOOLEAN (WINAPI *RtlGenRandomFn)(PVOID, ULONG);

#ifdef A7_CRYPTO_RAND_TEST
static volatile LONG g_test_force_failure = 0;
void a7_random_test_set_failure(int enabled)
{
    InterlockedExchange(&g_test_force_failure, enabled ? 1 : 0);
}
#endif

static RtlGenRandomFn rtl_gen_random_get(void)
{
    HMODULE adv;

    adv = GetModuleHandleW(L"advapi32.dll");
    if (!adv) adv = LoadLibraryW(L"advapi32.dll");
    return adv ? (RtlGenRandomFn)(void *)GetProcAddress(adv, "SystemFunction036") : NULL;
}

static int random_crypt_gen(unsigned char *p, size_t len)
{
    HCRYPTPROV prov = 0;
    size_t done = 0;
    int ok = 0;

    if (!CryptAcquireContextW(&prov, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT))
        return -1;
    while (done < len) {
        DWORD chunk = (len - done > 0x10000) ? 0x10000 : (DWORD)(len - done);
        if (!CryptGenRandom(prov, chunk, p + done)) goto done;
        done += chunk;
    }
    ok = 1;

done:
    CryptReleaseContext(prov, 0);
    if (!ok) secure_zero(p, len);
    return ok ? 0 : -1;
}

static int random_rtl_gen(unsigned char *p, size_t len)
{
    RtlGenRandomFn fn = rtl_gen_random_get();
    size_t done = 0;

    if (!fn) return -1;
    while (done < len) {
        ULONG chunk = (len - done > 0x10000) ? 0x10000 : (ULONG)(len - done);
        if (!fn(p + done, chunk)) {
            secure_zero(p, len);
            return -1;
        }
        done += chunk;
    }
    return 0;
}

int a7_random(void *buf, size_t len)
{
    unsigned char *p = (unsigned char *)buf;

    if (len == 0) return 0;
    if (!buf) return -1;
#ifdef A7_CRYPTO_RAND_TEST
    if (g_test_force_failure) {
        secure_zero(p, len);
        return -1;
    }
#endif
    if (random_crypt_gen(p, len) == 0) return 0;
    if (random_rtl_gen(p, len) == 0) return 0;

    secure_zero(p, len);
    log_msg("Ошибка: криптостойкий ГСЧ недоступен (CryptGenRandom и RtlGenRandom)");
    return -1;
}

int a7_random_hex(char *out, size_t outlen)
{
    static const char hex[] = "0123456789abcdef";
    unsigned char buf[128];
    size_t need, i;

    if (!out || outlen < 2) return -1;
    out[0] = 0;
    need = (outlen - 1) / 2;
    if (need > sizeof(buf)) need = sizeof(buf);
    if (a7_random(buf, need) != 0) {
        secure_zero(buf, sizeof buf);
        return -1;
    }
    for (i = 0; i < need; i++) {
        out[i * 2]     = hex[(buf[i] >> 4) & 0x0F];
        out[i * 2 + 1] = hex[buf[i] & 0x0F];
    }
    out[need * 2] = 0;
    secure_zero(buf, sizeof buf);
    return 0;
}

/* Источник энтропии для mbedTLS. */
static int a7_entropy_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    if (!olen) return -1;
    *olen = 0;
    if (len == 0) return 0;
    if (!output) return -1;
    if (a7_random(output, len) != 0) return -1;
    *olen = len;
    return 0;
}

int a7_entropy_setup(mbedtls_entropy_context *ctx)
{
    if (!ctx) return -1;
    return mbedtls_entropy_add_source(ctx, a7_entropy_poll, NULL, 32,
                                      MBEDTLS_ENTROPY_SOURCE_STRONG);
}

/* Штатный платформенный источник mbedTLS (замена vendor-реализации на BCrypt). */
int mbedtls_platform_entropy_poll(void *data, unsigned char *output, size_t len,
                                  size_t *olen)
{
    (void)data;
    if (!olen) return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    *olen = 0;
    if (len == 0) return 0;
    if (!output) return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    if (a7_random(output, len) != 0) return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    *olen = len;
    return 0;
}
