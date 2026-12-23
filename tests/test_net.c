/* Agent7XP — ЛОКАЛЬНЫЙ smoke-тест сетевого модуля (без выхода в интернет).
 *
 * Перед запуском: python tools/mock_server.py 8123
 * Проверяет только 127.0.0.1: GET/POST, SSE-поток, ошибку 404, net_probe.
 *
 * Ручные проверки внешнего TLS/прокси (test_tls_smoke.c, отдельные команды)
 * НЕ входят в этот прогон и не должны считаться доказательством XP-совместимости.
 */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "../src/net.h"
#include "../src/util.h"
#include "../src/routes.h"

static int passed = 0, failed = 0;

static void check(int cond, const char *name, const char *detail)
{
    if (cond) { passed++; printf("PASS: %s\n", name); }
    else      { failed++; printf("FAIL: %s (%s)\n", name, detail ? detail : "нет деталей"); }
}

static void on_stream(const char *data, size_t len, void *ud)
{
    Str *s = (Str *)ud;
    if (s && data && len) str_add(s, data, len);
}

static int http_do(const char *url, const char *method, const char *body,
                   int stream, Str *streamed, NetResponse *resp, int *ok)
{
    NetRequest r;
    memset(&r, 0, sizeof r);
    memset(resp, 0, sizeof *resp);
    r.url = url;
    r.method = method;
    r.timeout_ms = 15000;
    r.proxy_mode = 1;                 /* direct, без системного прокси */
    r.follow_redirects = 3;
    r.headers = "Content-Type: application/json\r\n";
    r.body = body;
    r.body_len = body ? strlen(body) : 0;
    r.stream = stream;
    r.stream_cb = on_stream;
    r.ud = streamed;
    *ok = net_request(&r, resp);
    return *ok;
}

int main(void)
{
    const char *base = "http://127.0.0.1:8123";
    char url[256];
    char err[256];
    NetResponse resp;
    Str streamed;
    Str probe;
    int ok = 0, probe_ok = 0;

    net_global_init();
    {
        char items[3][128] = {{0}};
        int n = proxy_list_add(items, 0, 3, "http://192.0.2.1:8080\r");
        n = proxy_list_add(items, n, 3, "192.0.2.1:8080");
        n = proxy_list_add(items, n, 3, "192.0.2.1:3128");
        check(n == 2 && !strcmp(items[0], "192.0.2.1:8080") &&
              !strcmp(items[1], "192.0.2.1:3128"), "proxy ports preserved", NULL);
    }
    {
        RoutePlan p = route_plan(0, 1, 1, 1, 1, 0);
        check(p.count == 4 && p.steps[0] == ROUTE_SYSTEM && p.steps[1] == ROUTE_DIRECT &&
              p.steps[2] == ROUTE_CUSTOM && p.steps[3] == ROUTE_PUBLIC, "auto fallback order", NULL);
        p = route_plan(0, 0, 1, 0, 1, 0);
        check(p.count == 2 && p.steps[0] == ROUTE_DIRECT && p.steps[1] == ROUTE_CUSTOM,
              "backup without system proxy", NULL);
        p = route_plan(1, 1, 1, 1, 1, 0);
        check(p.count == 1 && p.steps[0] == ROUTE_DIRECT, "direct stays direct", NULL);
        p = route_plan(2, 1, 1, 1, 1, 0);
        check(p.count == 1 && p.steps[0] == ROUTE_CUSTOM, "manual stays manual", NULL);
        p = route_plan(0, 1, 1, 1, 1, 1);
        check(p.count == 1 && p.steps[0] == ROUTE_DIRECT, "local stays local", NULL);
        p = route_plan(0, 0, 1, 1, 0, 0);
        check(p.count == 1 && p.steps[0] == ROUTE_DIRECT, "no automatic backup for HTTP", NULL);
    }
    printf("mock: %s (запустите python tools\\mock_server.py 8123)\n", base);

    /* 1. GET /v1/models */
    snprintf(url, sizeof url, "%s/v1/models", base);
    http_do(url, "GET", NULL, 0, NULL, &resp, &ok);
    check(ok && resp.status == 200 && resp.body && strstr(resp.body, "local-fast") != NULL,
          "GET /v1/models: 200 + local-fast", ok ? resp.error : resp.error);
    net_response_free(&resp);

    /* A broken mandatory proxy must not silently send a request directly. */
    {
        NetRequest r = {0};
        volatile LONG stop = 0;
        r.url = url;
        r.timeout_ms = 2500;
        r.proxy_mode = 2;
        r.proxy = "";
        r.stop_flag = &stop;
        check(!net_request(&r, &resp) && !resp.status, "missing manual proxy", resp.error);
        net_response_free(&resp);
        r.proxy = "127.0.0.1:1";
        check(!net_request(&r, &resp) && !resp.status, "closed manual proxy", resp.error);
        net_response_free(&resp);
        r.proxy = "https=127.0.0.1:1; http=127.0.0.1:8123";
        r.url = "http://127.0.0.1:1/proxy-check";
        check(net_request(&r, &resp) && resp.status == 204, "proxy selected by scheme", resp.error);
        net_response_free(&resp);
        r.url = url;
        r.proxy_mode = 0;
        r.public_proxy_fallback = 1;
        stop = 1;
        check(!net_request(&r, &resp) && !resp.status, "cancel before first route", resp.error);
        net_response_free(&resp);
    }

    /* 2. POST non-stream */
    snprintf(url, sizeof url, "%s/v1/chat/completions", base);
    http_do(url, "POST",
            "{\"model\":\"local-fast\",\"messages\":[{\"role\":\"user\",\"content\":\"ping\"}],\"stream\":false}",
            0, NULL, &resp, &ok);
    check(ok && resp.status == 200 && resp.body && strstr(resp.body, "PING_OK") != NULL,
          "POST non-stream: PING_OK", ok ? resp.error : resp.error);
    net_response_free(&resp);

    /* 3. POST stream: SSE проходит через stream_cb */
    str_init(&streamed);
    http_do(url, "POST",
            "{\"model\":\"local-fast\",\"messages\":[{\"role\":\"user\",\"content\":\"streamping\"}],\"stream\":true}",
            1, &streamed, &resp, &ok);
    check(ok && resp.status == 200 && streamed.data && strstr(streamed.data, "PING_OK") &&
          strstr(streamed.data, "streamed") && strstr(streamed.data, "you said [streamping]"),
          "POST SSE: все части дошли до stream_cb", ok ? resp.error : resp.error);
    net_response_free(&resp);
    str_free(&streamed);

    /* 4. 404 не должен считаться успехом */
    snprintf(url, sizeof url, "%s/no_such_path", base);
    http_do(url, "GET", NULL, 0, NULL, &resp, &ok);
    check(ok && resp.status == 404, "неизвестный путь: HTTP 404", ok ? resp.error : resp.error);
    net_response_free(&resp);

    /* 5. Порт, который никто не слушает: ошибка без зависания */
    {
        DWORD t0 = GetTickCount();
        ok = net_tcp_probe("127.0.0.1", 1, 1500, err, sizeof err);
        check(!ok, "закрытый порт: подключение отклонено", err);
        check(GetTickCount() - t0 < 5000, "закрытый порт: без зависания", "timeout");
    }

    /* 6. net_probe на локальный mock */
    str_init(&probe);
    snprintf(url, sizeof url, "%s/v1/models", base);
    net_probe(url, &probe, &probe_ok);
    check(probe_ok, "net_probe локального URL", probe.data ? probe.data : "пусто");
    str_free(&probe);

    net_global_free();
    printf("\nRESULT: passed %d, failed %d\n", passed, failed);
    return failed ? 1 : 0;
}
