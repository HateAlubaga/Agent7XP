/* Консольный тест сетевого модуля: TLS, HTTP, диагностика, публичные прокси. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "../src/net.h"
#include "../src/util.h"

static void on_progress(const char *stage, void *ud)
{
    (void)ud;
    printf("    [этап] %s\n", stage);
}

static void on_stream(const char *data, size_t len, void *ud)
{
    size_t *total = (size_t *)ud;
    if (total) *total += len;
    (void)data;
}

static void show_body(const NetResponse *r, size_t limit)
{
    size_t n;
    if (!r->body || r->body_len == 0) {
        printf("    (тело пустое)\n");
        return;
    }
    n = r->body_len < limit ? r->body_len : limit;
    printf("    тело (%lu байт), первые %lu:\n    ", (unsigned long)r->body_len,
           (unsigned long)n);
    fwrite(r->body, 1, n, stdout);
    printf("\n");
}

static void test_request(const char *url, int public_fallback)
{
    NetRequest r;
    NetResponse resp;
    size_t streamed = 0;

    printf("\n--- net_request GET %s (public_proxy_fallback=%d) ---\n", url, public_fallback);
    memset(&r, 0, sizeof r);
    memset(&resp, 0, sizeof resp);
    r.url = url;
    r.method = "GET";
    r.timeout_ms = 30000;
    r.proxy_mode = 0;
    r.follow_redirects = 3;
    r.stream = 1;
    r.stream_cb = on_stream;
    r.ud = &streamed;
    r.progress = on_progress;
    r.public_proxy_fallback = public_fallback;

    if (net_request(&r, &resp)) {
        printf("    OK: статус=%d TLS=%d.%d способ=[%s] время=%d мс, поток=%lu байт\n",
               resp.status, resp.tls_version / 10, resp.tls_version % 10,
               resp.used, resp.elapsed_ms, (unsigned long)streamed);
        show_body(&resp, 300);
    } else {
        printf("    ОШИБКА: %s (способ=[%s])\n", resp.error, resp.used);
    }
    net_response_free(&resp);
}

int main(void)
{
    Str rep;
    int ok = 0;
    long skew = 0;
    char err[256];
    char ips[4][64];
    char proxy[128];
    static char cands[32][128];
    int n, i;

    net_global_init();

    test_request("https://api.github.com/zen", 0);
    test_request("http://example.com", 0);

    printf("\n--- net_probe(\"https://api.github.com/zen\") ---\n");
    str_init(&rep);
    net_probe("https://api.github.com/zen", &rep, &ok);
    printf("%s\n", rep.data ? rep.data : "(пусто)");
    printf("    ok = %d\n", ok);
    str_free(&rep);

    printf("\n--- net_check_clock_skew(\"api.github.com\") ---\n");
    if (net_check_clock_skew("api.github.com", &skew))
        printf("    расхождение (сервер - локальное): %ld сек\n", skew);
    else
        printf("    определить не удалось\n");

    printf("\n--- net_tcp_probe(\"api.github.com\", 443, 5000) ---\n");
    err[0] = 0;
    if (net_tcp_probe("api.github.com", 443, 5000, err, sizeof err))
        printf("    порт открыт\n");
    else
        printf("    порт закрыт/недоступен: %s\n", err);

    printf("\n--- net_dns_query(\"github.com\", \"8.8.8.8\") ---\n");
    err[0] = 0;
    n = net_dns_query("github.com", "8.8.8.8", ips, 4, err, sizeof err);
    printf("    найдено адресов: %d %s\n", n, n == 0 ? err : "");
    for (i = 0; i < n; i++) printf("    %s\n", ips[i]);

    printf("\n--- net_public_proxies_fetch ---\n");
    err[0] = 0;
    n = net_public_proxies_fetch(cands, 32, err, sizeof err);
    printf("    кандидатов: %d %s\n", n, n == 0 ? err : "");
    for (i = 0; i < n && i < 5; i++) printf("    %s\n", cands[i]);

    printf("\n--- net_public_proxy_pick(\"api.github.com\", 443) ---\n");
    proxy[0] = 0;
    if (net_public_proxy_pick("api.github.com", 443, proxy, sizeof proxy, 6000,
                              on_progress, NULL) == 1)
        printf("    найден прокси: %s\n", proxy);
    else
        printf("    не найден\n");

    printf("\n--- net_request с public_proxy_fallback = 1 ---\n");
    test_request("https://api.github.com/zen", 1);

    net_global_free();
    printf("\nГотово.\n");
    return 0;
}
