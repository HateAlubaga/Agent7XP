/* Agent7XP — сеть: собственный TLS (mbedTLS), HTTP-клиент, «лестница» подключений.
 * Работает на Windows XP SP2+: не зависит от Schannel и системного TLS. */
#ifndef A7_NET_H
#define A7_NET_H

#include "util.h"

typedef void (*NetProgressFn)(const char *stage, void *ud);   /* stage — по-русски */
typedef void (*NetStreamFn)(const char *data, size_t len, void *ud);

typedef struct {
    const char   *url;          /* полный URL (http:// или https://) */
    const char   *method;       /* "GET" / "POST"; NULL = GET */
    const char   *headers;      /* доп. заголовки: "Name: value\r\n", NULL = нет */
    const char   *body;         /* тело запроса, NULL = нет */
    size_t        body_len;
    int           timeout_ms;   /* общий таймаут; 0 = 60000 */
    int           proxy_mode;   /* 0 = авто, 1 = прямое, 2 = вручную */
    const char   *proxy;        /* host:port: в авто резерв HTTPS, в ручном обязателен */
    int           allow_bad_cert; /* 1 = не проверять сертификат (только диагностика) */
    int           stream;       /* 1 = вызывать stream_cb для каждого куска тела ответа */
    NetStreamFn   stream_cb;
    NetProgressFn progress;
    void         *ud;
    volatile LONG *stop_flag;   /* != NULL: прервать запрос при *stop_flag != 0 */
    int           follow_redirects; /* 0 = не следовать; иначе макс. число переходов */
    int           public_proxy_fallback; /* 1 = если прямое не работает, пробовать
                                          * публичные бесплатные прокси (см. ниже) */
} NetRequest;

typedef struct {
    int    status;        /* HTTP-код ответа; 0 = сетевая ошибка */
    char  *body;          /* тело ответа (как есть), NULL при ошибке; освобождать net_response_free */
    size_t body_len;
    char   error[512];    /* описание ошибки по-русски */
    char   used[256];     /* какой способ сработал: "прямое 1.2.3.4:443", "через прокси host:port" */
    int    tls_version;   /* 12 = TLS 1.2, 13 = TLS 1.3, 0 = нет TLS */
    int    elapsed_ms;
} NetResponse;

void net_global_init(void);      /* WSAStartup + инициализация mbedTLS; вызвать один раз при старте */
void net_global_free(void);
void net_response_free(NetResponse *r);

/* Выполнить HTTP-запрос. Возвращает 1, если получен HTTP-ответ (любой код),
 * 0 — если сеть недоступна; подробности в out->error. */
int net_request(const NetRequest *req, NetResponse *out);

/* «Лестница» подключений: перебирает способы (системный DNS -> публичные DNS,
 * IPv4/IPv6, прямое -> системный прокси -> ...) и пишет подробный отчёт по-русски.
 * ok = 1, если удалось получить HTTP-ответ от узла из url. */
void net_probe(const char *url, Str *report, int *ok);

/* Проверка системных часов: сравнивает локальное время с HTTP-заголовком Date
 * сервера (соединение без проверки сертификата — только для диагностики).
 * Возвращает 1 и расхождение в секундах (сервер - локальное), если удалось. */
int net_check_clock_skew(const char *host, long *skew_seconds);

/* Проверка доступности TCP-порта (для диагностики). 1 = открыт. */
int net_tcp_probe(const char *host, int port, int timeout_ms, char *err, size_t errlen);

/* Прямой DNS-запрос по UDP к указанному серверу (обходит системный резолвер).
 * Возвращает число найденных IPv4-адресов (0 = не найдено/ошибка). */
int net_dns_query(const char *host, const char *server, char ips[][64], int max_ips,
                  char *err, size_t errlen);

/* ---------------- публичные бесплатные прокси ----------------
 * Нужны там, где API заблокирован (Китай, Иран, РФ и т.п.). Список не
 * зашивается в EXE (он протухает за часы), а берётся из открытых источников
 * и проверяется на практике.
 *
 * Безопасность: прокси видит только CONNECT host:port; сам трафик шифруется
 * нашим TLS-стеком с полной проверкой сертификата по вшитым корням, поэтому
 * ключ не утекает, а подмена сертификата (MITM) обнаруживается.
 * Никогда не включать allow_bad_cert при работе через публичный прокси. */

/* Скачать список кандидатов (host:port) из открытых источников.
 * Возвращает число найденных (0..max). */
int net_public_proxies_fetch(char proxies[][128], int max, char *err, size_t errlen);

/* Выбрать рабочий публичный прокси для узла host:port: перебирает кандидатов,
 * проверяет CONNECT + TLS-рукопожатие, возвращает первый рабочий.
 * 1 = найден (в out_proxy), 0 = не найден. */
int net_public_proxy_pick(const char *host, int port, char *out_proxy, size_t outlen,
                          int timeout_ms, NetProgressFn progress, void *ud);

#endif /* A7_NET_H */
