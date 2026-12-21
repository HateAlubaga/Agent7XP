/* Agent7XP — криптостойкие случайные числа (CryptGenRandom, Windows XP+). */
#include "crypto_rand.h"
#include "util.h"

#include <windows.h>
#include <wincrypt.h>
#include <string.h>

/* Прототип RtlGenRandom (SystemFunction036) — на случай отказа CryptGenRandom. */
typedef BOOLEAN (WINAPI *RtlGenRandomFn)(PVOID, ULONG);

static int g_rand_mode = 0;   /* 0 = не инициализировано, 1 = CryptGenRandom,
                                 2 = RtlGenRandom, 3 = слабый запасной вариант */

static int rand_init(void)
{
    HCRYPTPROV prov = 0;
    HMODULE adv;
    RtlGenRandomFn fn;

    if (g_rand_mode) return g_rand_mode;

    if (CryptAcquireContextW(&prov, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
        CryptReleaseContext(prov, 0);
        g_rand_mode = 1;
        return g_rand_mode;
    }
    adv = GetModuleHandleW(L"advapi32.dll");
    if (!adv) adv = LoadLibraryW(L"advapi32.dll");
    if (adv) {
        fn = (RtlGenRandomFn)(void *)GetProcAddress(adv, "SystemFunction036");
        if (fn) {
            unsigned char probe[4];
            if (fn(probe, sizeof(probe))) {
                g_rand_mode = 2;
                return g_rand_mode;
            }
        }
    }
    log_msg("ВНИМАНИЕ: нет криптостойкого ГСЧ (CryptGenRandom недоступен)");
    g_rand_mode = 3;
    return g_rand_mode;
}

int a7_random(void *buf, size_t len)
{
    unsigned char *p = (unsigned char *)buf;
    size_t done = 0;
    int mode = rand_init();

    if (!buf || len == 0) return 0;

    if (mode == 1) {
        HCRYPTPROV prov = 0;
        if (CryptAcquireContextW(&prov, NULL, NULL, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT)) {
            BOOL ok = TRUE;
            while (done < len) {
                DWORD chunk = (len - done > 0x10000) ? 0x10000 : (DWORD)(len - done);
                if (!CryptGenRandom(prov, chunk, p + done)) { ok = FALSE; break; }
                done += chunk;
            }
            CryptReleaseContext(prov, 0);
            if (ok && done == len) return 0;
            done = 0;
        }
    } else if (mode == 2) {
        HMODULE adv = GetModuleHandleW(L"advapi32.dll");
        RtlGenRandomFn fn = adv ? (RtlGenRandomFn)(void *)GetProcAddress(adv, "SystemFunction036") : NULL;
        if (fn) {
            while (done < len) {
                ULONG chunk = (len - done > 0x10000) ? 0x10000 : (ULONG)(len - done);
                if (!fn(p + done, chunk)) break;
                done += chunk;
            }
            if (done == len) return 0;
            done = 0;
        }
    }

    /* Слабый запасной вариант: смесь счётчиков. Только чтобы не падать. */
    {
        LARGE_INTEGER qpc;
        DWORD tick = GetTickCount();
        DWORD pid = GetCurrentProcessId();
        DWORD tid = GetCurrentThreadId();
        QueryPerformanceCounter(&qpc);
        while (done < len) {
            DWORD seed = tick ^ (pid << 16) ^ tid ^ (DWORD)qpc.QuadPart ^ (DWORD)(done * 2654435761u);
            size_t i;
            for (i = 0; i < sizeof(seed) && done < len; i++, done++)
                p[done] = (unsigned char)((seed >> (i * 8)) & 0xFF);
            tick = tick * 1103515245u + 12345u;
            qpc.QuadPart += 0x9E3779B97F4A7C15ull;
        }
    }
    return 0;
}

int a7_random_hex(char *out, size_t outlen)
{
    static const char hex[] = "0123456789abcdef";
    unsigned char buf[128];
    size_t need, i;

    if (!out || outlen < 2) return -1;
    need = (outlen - 1) / 2;
    if (need > sizeof(buf)) need = sizeof(buf);
    if (a7_random(buf, need) != 0) return -1;
    for (i = 0; i < need; i++) {
        out[i * 2]     = hex[(buf[i] >> 4) & 0x0F];
        out[i * 2 + 1] = hex[buf[i] & 0x0F];
    }
    out[need * 2] = 0;
    return 0;
}

/* Источник энтропии для mbedTLS. */
static int a7_entropy_poll(void *data, unsigned char *output, size_t len, size_t *olen)
{
    (void)data;
    *olen = 0;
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
    *olen = 0;
    if (!output || len == 0) return 0;
    if (a7_random(output, len) != 0) return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    *olen = len;
    return 0;
}
