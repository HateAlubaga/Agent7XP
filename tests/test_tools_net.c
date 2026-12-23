/* Консольный ЛОКАЛЬНЫЙ тест модуля действий «Сеть» (без интернета).
 * Перед запуском: python tools/mock_server.py 8123.
 * Опасные и внешние действия (Winsock/TCP/IP reset, публичные прокси,
 * скачивание, смена DNS) здесь НЕ выполняются — только проверка таблицы. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <stdio.h>
#include <string.h>

#include "../src/tools.h"
#include "../src/util.h"
#include "../src/json.h"
#include "../src/net.h"

static void on_progress(const char *msg, void *ud)
{
    (void)ud;
    printf("    [ход] %s\n", msg);
}

static int on_confirm(const char *title, const char *text, void *ud)
{
    (void)ud;
    printf("    [подтверждение] %s: %s\n", title, text);
    return 1;
}

static const ToolDef *find_local(const char *name)
{
    size_t i;
    for (i = 0; i < g_tools_net_count; i++)
        if (strcmp(g_tools_net[i].name, name) == 0) return &g_tools_net[i];
    return NULL;
}

static void run_action(const char *name, const char *args_json, ToolCtx *ctx)
{
    const ToolDef *def = find_local(name);
    JVal *args = NULL;
    char *res;
    char err[256];

    printf("\n=== действие %s %s ===\n", name, args_json ? args_json : "");
    if (!def) {
        printf("    ОШИБКА: действие не найдено в таблице\n");
        return;
    }
    printf("    опасность: %s\n", def->danger);
    if (def->desc) {
        char *d = def->desc(NULL);
        printf("    описание: %s\n", d ? d : "(нет)");
        if (d) xfree(d);
    }

    if (args_json) {
        err[0] = 0;
        args = json_parse_str(args_json, err, sizeof err);
        if (!args) printf("    ВНИМАНИЕ: не удалось разобрать аргументы: %s\n", err);
    }

    res = def->run(args, ctx);
    printf("%s\n", res ? res : "(пустой результат)");
    if (res) xfree(res);
    if (args) json_free(args);
}

int main(void)
{
    ToolCtx ctx;
    size_t i;
    int missing;

    memset(&ctx, 0, sizeof ctx);
    ctx.confirm = on_confirm;
    ctx.progress = on_progress;
    ctx.ud = NULL;
    ctx.stop_flag = NULL;

    net_global_init();
    {
        char *info = tool_execute("network", NULL, &ctx);
        if (!info || strstr(info, "отключён (oper=5)") ||
            strstr(info, "подключён (oper=1)")) {
            puts("FAIL: incorrect Windows interface state");
            xfree(info);
            net_global_free();
            return 1;
        }
        xfree(info);
    }

    printf("Действий в таблице «Сеть»: %lu\n", (unsigned long)g_tools_net_count);
    for (i = 0; i < g_tools_net_count; i++)
        printf("  %-20s %s\n", g_tools_net[i].name, g_tools_net[i].danger);

    missing = (find_local("no_such_action_12345") == NULL);
    printf("Проверка: неизвестное действие отсутствует в таблице: %s\n",
           missing ? "да" : "НЕТ — ОШИБКА");

    /* только безопасные действия против localhost/локальной сети */
    run_action("network", NULL, &ctx);
    run_action("ping", "{\"host\":\"127.0.0.1\",\"count\":2}", &ctx);
    run_action("dns_test", "{\"host\":\"localhost\"}", &ctx);
    run_action("http_check", "{\"url\":\"http://127.0.0.1:8123/v1/models\"}", &ctx);

    printf("\nОпасные действия в тесте не выполняются.\n");
    net_global_free();
    return missing ? 0 : 1;
}
