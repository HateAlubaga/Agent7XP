/* Agent7XP — сквозной тест net + agent только против 127.0.0.1:8123.
 * Перед запуском: python tools/mock_server.py 8123.
 * build scripts линкуют tests/empty_builtin.c вместо production builtin_key.c,
 * поэтому при ошибке локального профиля внешний fallback невозможен.
 */
#include <stdio.h>
#include <string.h>
#include <windows.h>
#include "app.h"
#include "agent.h"
#include "cfg.h"
#include "net.h"
#include "util.h"

static int passed, failed;
static int got_done, got_error, got_answer, got_begin, got_delta;
static char answer[2048];
static char deltas[2048];
static char error_text[1024];

static void report(int ok, const char *name, const char *detail)
{
    if (ok) {
        passed++;
        printf("PASS: %s\n", name);
    } else {
        failed++;
        printf("FAIL: %s (%s)\n", name, detail ? detail : "no detail");
    }
}

static void set_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    dst[0] = 0;
    if (src) {
        strncpy(dst, src, cap - 1);
        dst[cap - 1] = 0;
    }
}

static void append_text(char *dst, size_t cap, const char *src)
{
    size_t a, b;
    if (!dst || !src || cap == 0) return;
    a = strlen(dst);
    b = strlen(src);
    if (a >= cap - 1) return;
    if (b > cap - a - 1) b = cap - a - 1;
    memcpy(dst + a, src, b);
    dst[a + b] = 0;
}

static void copy_text(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0) return;
    dst[0] = 0;
    append_text(dst, cap, src ? src : "");
}

static LRESULT CALLBACK test_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    const char *text = (const char *)lp;
    if (msg == WM_APP_AGENT_EVENT) {
        if (wp == AE_ANSWER_BEGIN) {
            got_begin = 1;
        } else if (wp == AE_ANSWER_DELTA && text) {
            got_delta = 1;
            append_text(deltas, sizeof(deltas), text);
        } else if (wp == AE_ANSWER_END && text && *text) {
            got_answer = 1;
            copy_text(answer, sizeof(answer), text);
        } else if (wp == AE_ERROR) {
            got_error = 1;
            append_text(error_text, sizeof(error_text), text ? text : "error");
        } else if (wp == AE_DONE) {
            got_done = 1;
        }
        /* agent.c передаёт владение каждой непустой строкой получателю. */
        if (text) xfree((void *)text);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void reset_events(void)
{
    got_done = got_error = got_answer = got_begin = got_delta = 0;
    answer[0] = deltas[0] = error_text[0] = 0;
}

static int run_one(Agent *a, DWORD timeout_ms)
{
    DWORD start = GetTickCount();
    reset_events();
    if (!agent_submit(a, "ping")) return 0;
    while (!got_done && (DWORD)(GetTickCount() - start) < timeout_ms) {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        Sleep(10);
    }
    if (!got_done) agent_stop(a);
    return got_done && !got_error && got_answer;
}

static void collect_stream(const char *data, size_t len, void *ud)
{
    Str *s = (Str *)ud;
    if (s && data && len) str_add(s, data, len);
}

static void clean_test_keys(void)
{
    wchar_t *p = cfg_path(APP_KEYS_NAME);
    if (p) {
        file_delete_w(p);
        xfree(p);
    }
}

int main(void)
{
    Config cfg;
    Agent *a = NULL;
    NetRequest req;
    NetResponse resp;
    HWND hwnd = NULL;
    WNDCLASSEXW wc;
    char err[256];
    char *models = NULL;
    const char *url = "http://127.0.0.1:8123/v1/chat/completions";
    const char *models_url = "http://127.0.0.1:8123/v1/models";
    int ok;
    int keys_ready = 0;

    net_global_init();
    clean_test_keys();

    cfg_defaults(&cfg);
    set_str(cfg.api_url, sizeof(cfg.api_url), url);
    set_str(cfg.models_url, sizeof(cfg.models_url), models_url);
    set_str(cfg.model, sizeof(cfg.model), "local-fast");
    cfg.proxy_mode = 1;
    cfg.proxy_public_fallback = 0;
    cfg.active_tier = 1;
    cfg.tiers[1].enabled = 1;
    cfg.tiers[1].profile = 0;
    cfg.tiers[1].retries = 1;
    cfg.tiers[1].max_steps = 2;
    cfg.stream = 0;

    report(builtin_key() == NULL && builtin_key_url() && builtin_key_url()[0] == 0,
           "empty built-in: external fallback is impossible", "built-in profile is not empty");

    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.url = models_url;
    req.method = "GET";
    req.timeout_ms = 10000;
    req.proxy_mode = 1;
    ok = net_request(&req, &resp);
    report(ok && resp.status == 200 && resp.body && strstr(resp.body, "local-fast"),
           "local GET models", resp.error);
    net_response_free(&resp);

    memset(&req, 0, sizeof(req));
    memset(&resp, 0, sizeof(resp));
    req.url = url;
    req.method = "POST";
    req.timeout_ms = 15000;
    req.proxy_mode = 1;
    req.headers = "Content-Type: application/json\r\n";
    req.body = "{\"model\":\"local-fast\",\"messages\":[{\"role\":\"user\",\"content\":\"ping\"}],\"stream\":false}";
    req.body_len = strlen(req.body);
    ok = net_request(&req, &resp);
    report(ok && resp.status == 200 && resp.body && strstr(resp.body, "PING_OK") &&
           strstr(resp.body, "\"content\""), "local POST non-stream", resp.error);
    net_response_free(&resp);

    {
        Str streamed;
        str_init(&streamed);
        memset(&req, 0, sizeof(req));
        memset(&resp, 0, sizeof(resp));
        req.url = url;
        req.method = "POST";
        req.timeout_ms = 20000;
        req.proxy_mode = 1;
        req.headers = "Content-Type: application/json\r\n";
        req.body = "{\"model\":\"local-fast\",\"messages\":[{\"role\":\"user\",\"content\":\"streamping\"}],\"stream\":true}";
        req.body_len = strlen(req.body);
        req.stream = 1;
        req.stream_cb = collect_stream;
        req.ud = &streamed;
        ok = net_request(&req, &resp);
        report(ok && resp.status == 200 && streamed.data &&
               strstr(streamed.data, "PING_OK") &&
               strstr(streamed.data, "you said [streamping]"),
               "local SSE reaches net stream callback", resp.error);
        str_free(&streamed);
        net_response_free(&resp);
    }

    err[0] = 0;
    report(agent_test_connection(url, "local-only", "local-fast", err, sizeof(err)),
           "agent_test_connection uses local mock", err);

    err[0] = 0;
    models = agent_list_models(models_url, "local-only", err, sizeof(err));
    report(models && strstr(models, "local-fast"), "agent_list_models uses local mock", err);
    xfree(models);
    models = NULL;

    if (keys_init() == 0 &&
        keys_add_ex("local-only", "custom", url, "local-fast", 1, NULL, "local-only") == 0) {
        keys_ready = 1;
    }
    report(keys_ready, "single direct localhost key profile", "keys_init/keys_add_ex failed");

    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = test_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"A7TestAgentEvents";
    if (!RegisterClassExW(&wc)) {
        report(0, "message-only event window class", "RegisterClassExW failed");
    } else {
        hwnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0,
                               HWND_MESSAGE, NULL, wc.hInstance, NULL);
    }
    if (keys_ready && hwnd) a = agent_create(hwnd, &cfg);
    if (!a) {
        report(0, "agent event test setup", "agent_create/CreateWindowExW failed");
    } else {
        ok = run_one(a, 20000);
        report(ok && got_begin && strstr(answer, "PING_OK") != NULL,
               "plain agent response reaches AE_ANSWER_END", error_text);

        agent_clear_history(a);
        cfg.stream = 1;
        ok = run_one(a, 20000);
        report(ok && got_begin && strstr(answer, "PING_OK") != NULL,
               "SSE agent response reaches AE_ANSWER_END", error_text);
        report(got_delta && strstr(deltas, "PING_OK") != NULL &&
               strstr(deltas, "streamed") != NULL && strstr(deltas, "you said [ping]") != NULL,
               "all SSE deltas reach AE_ANSWER_DELTA", deltas);
    }

    {
        Str rep;
        int probe_ok = 0;
        str_init(&rep);
        net_probe(models_url, &rep, &probe_ok);
        report(probe_ok, "net_probe stays on local mock", rep.data ? rep.data : "probe failed");
        str_free(&rep);
    }

    agent_destroy(a);
    if (hwnd) DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    keys_wipe();
    clean_test_keys();
    net_global_free();
    printf("\nRESULT: passed %d, failed %d\n", passed, failed);
    return failed ? 1 : 0;
}
