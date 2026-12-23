/* Agent7XP — криптостойкие случайные числа, совместимые с Windows XP.
 *
 * mbedTLS 3.6 по умолчанию использует BCryptGenRandom (только Vista+), поэтому
 * платформенный источник энтропии отключён (MBEDTLS_NO_PLATFORM_ENTROPY), а мы
 * подключаем свой: CryptGenRandom (advapi32, есть ещё в Windows 95).
 * При отказе обоих системных источников генерация завершается ошибкой:
 * предсказуемый fallback для TLS, nonce и salt не используется. */
#ifndef A7_CRYPTO_RAND_H
#define A7_CRYPTO_RAND_H

#include <stddef.h>
#include "mbedtls/entropy.h"

/* Заполнить буфер случайными байтами. 0 = успех, -1 = не удалось. */
int a7_random(void *buf, size_t len);

/* Случайная hex-строка (без завершающего нуля не нужна — пишет 0 в конец).
 * outlen — размер буфера вместе с нулём. Возвращает 0 = успех. */
int a7_random_hex(char *out, size_t outlen);

/* Подключить наш источник энтропии к контексту mbedTLS (после mbedtls_entropy_init).
 * 0 = успех. */
int a7_entropy_setup(mbedtls_entropy_context *ctx);

/* Реализация mbedtls_platform_entropy_poll (см. library/entropy_poll.h).
 * Штатная реализация mbedTLS 3.6 использует BCryptGenRandom (Vista+), поэтому
 * файл library/entropy_poll.c исключён из сборки, а символ даём мы. */
int mbedtls_platform_entropy_poll(void *data, unsigned char *output, size_t len,
                                  size_t *olen);

#ifdef A7_CRYPTO_RAND_TEST
/* Только offline unit-тест: принудительно смоделировать отказ обоих backend. */
void a7_random_test_set_failure(int enabled);
#endif

#endif /* A7_CRYPTO_RAND_H */
