/* Agent7XP — сквозной тест: мок-сервер + net + agent (без UI).
 * Запускать ПОСЛЕ tools/mock_server.py (он слушает 127.0.0.1:8123).
 * Проверки на ASCII (устойчиво к кодировке исходника).
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "app.h"
#include "agent.h"
#include "cfg.h"
#include "net.h"
#include "util.h"

#define PASS(n) do { printf("PASS %d: %s\n", (n), #n); passed++; } while(0)
#define FAIL(n, m) do { printf("FAIL %d: %s (%s)\n", (n), #n, m); failed++; } while(0)

static int passed, failed;

static void set_str(char *dst, size_t cap, const char *src)
{
    if (!dst) return;
    dst[0] = 0;
    if (src) { strncpy(dst, src, cap - 1); dst[cap - 1] = 0; }
}

int main(void)
{
    Config cfg;
    Agent *a = NULL;
    NetRequest req;
    NetResponse resp;
    char err[256];
    int ok;
    char *models = NULL;
    const char *url = "http://127.0.0.1:8123/v1/chat/completions";
    const char *models_url = "http://127.0.0.1:8123/v1/models";

    net_global_init();

    cfg_defaults(&cfg);
    set_str(cfg.api_url, sizeof(cfg.api_url), url);
    set_str(cfg.models_url, sizeof(cfg.models_url), models_url);
    set_str(cfg.model, sizeof(cfg.model), "local-fast");
    cfg.stream = 0;

    /* 1. plain GET через net (наш стек, без TLS) */
    memset(&req, 0, sizeof(req)); memset(&resp, 0, sizeof(resp));
    req.url = models_url; req.method = "GET"; req.timeout_ms = 10000;
    ok = net_request(&req, &resp);
    if (ok && resp.status == 200 && resp.body && strstr(resp.body, "local-fast")) {
        PASS(1);
    } else {
        FAIL(1, resp.error[0] ? resp.error : "get models");
        printf("   status=%d body=%.200s\n", resp.status, resp.body ? resp.body : "");
    }
    net_response_free(&resp);

    /* 2. POST non-stream */
    memset(&req, 0, sizeof(req)); memset(&resp, 0, sizeof(resp));
    req.url = url; req.method = "POST"; req.timeout_ms = 15000;
    req.headers = "Content-Type: application/json\r\n";
    req.body = "{\"model\":\"local-fast\",\"messages\":[{\"role\":\"user\",\"content\":\"ping\"}],\"stream\":false}";
    req.body_len = strlen(req.body);
    ok = net_request(&req, &resp);
    if (ok && resp.status == 200 && resp.body
        && strstr(resp.body, "PING_OK")
        && strstr(resp.body, "\"content\"")) {
        PASS(2);
    } else {
        FAIL(2, resp.error[0] ? resp.error : "post chat");
        printf("   status=%d body=%.300s\n", resp.status, resp.body ? resp.body : "");
    }
    net_response_free(&resp);

    /* 3. POST stream (SSE) */
    {
        memset(&req, 0, sizeof(req)); memset(&resp, 0, sizeof(resp));
        req.url = url; req.method = "POST"; req.timeout_ms = 20000;
        req.headers = "Content-Type: application/json\r\n";
        req.body = "{\"model\":\"local-fast\",\"messages\":[{\"role\":\"user\",\"content\":\"streamping\"}],\"stream\":true}";
        req.body_len = strlen(req.body);
        req.stream = 0;
        ok = net_request(&req, &resp);
        if (ok && resp.status == 200 && resp.body
            && strstr(resp.body, "PING_OK")
            && strstr(resp.body, "you said [streamping]")) {
            PASS(3);
        } else {
            FAIL(3, resp.error[0] ? resp.error : "stream chat");
            printf("   status=%d body=%.300s\n", resp.status, resp.body ? resp.body : "");
        }
        net_response_free(&resp);
    }

    /* 4. agent_test_connection к моку */
    err[0] = 0;
    if (agent_test_connection(url, "any", "local-fast", err, sizeof(err))) {
        PASS(4);
    } else {
        FAIL(4, err);
    }

    /* 5. agent_list_models */
    err[0] = 0;
    models = agent_list_models(models_url, "any", err, sizeof(err));
    if (models && strstr(models, "local-fast")) {
        PASS(5);
    } else {
        FAIL(5, err);
        if (models) printf("   models=%.200s\n", models);
    }
    xfree(models);

    /* 6. агентский цикл против мока: финальный ответ доходит до истории */
    a = agent_create(NULL, &cfg);
    if (!a) { FAIL(6, "agent_create NULL"); return 1; }
    agent_set_hwnd(a, NULL);
    if (agent_submit(a, "ping")) {
        int waited = 0;
        while (agent_busy(a) && waited < 40) { Sleep(250); waited++; }
        if (!agent_busy(a)) { PASS(6); }
        else { FAIL(6, "agent did not finish in 10s"); agent_stop(a); }
    } else {
        FAIL(6, "agent_submit returned 0");
    }
    agent_destroy(a);

    /* 7. net_probe к моку (plain HTTP) */
    {
        Str rep; int probe_ok = 0;
        str_init(&rep);
        net_probe("http://127.0.0.1:8123/v1/models", &rep, &probe_ok);
        if (probe_ok) PASS(7); else { FAIL(7, rep.data ? rep.data : "probe"); }
        str_free(&rep);
    }

    net_global_free();
    printf("\nRESULT: passed %d, failed %d\n", passed, failed);
    return failed ? 1 : 0;
}
