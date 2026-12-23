/* Agent7XP — консольный тест модуля «Система» (tools_sys.c).
 * Выполняет только безопасные действия и печатает результаты.
 * Опасные действия не выполняются — проверяется лишь отказ при ctx->confirm == 0. */
/* build_module.ps1 линкует тест без -I, поэтому заголовки подключаем относительно. */
#include "../src/tools.h"
#include "../src/util.h"
#include "../src/json.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>

static volatile LONG g_stop = 0;
static int g_fail = 0;

static int deny_confirm(const char *title, const char *text, void *ud)
{
    (void)title; (void)text; (void)ud;
    printf("    [confirm вызван] -> отказ\n");
    return 0;
}

static void progress(const char *msg, void *ud)
{
    (void)ud;
    printf("    [progress] %s\n", msg);
}

static const ToolDef *find(const char *name)
{
    size_t i;
    for (i = 0; i < g_tools_sys_count; i++)
        if (strcmp(g_tools_sys[i].name, name) == 0) return &g_tools_sys[i];
    return NULL;
}

static void run_safe(const char *action, const char *json_args, size_t max_chars)
{
    const ToolDef *d = find(action);
    JVal *args = NULL;
    ToolCtx ctx;
    char *res;
    size_t n;

    printf("\n================ %s ================\n", action);
    if (!d) { printf("НЕТ В ТАБЛИЦЕ!\n"); g_fail++; return; }
    printf("danger=%s usage=%s\n", d->danger, d->usage);

    if (d->desc) {
        char *ds = d->desc(NULL);
        printf("desc: %s\n", ds ? ds : "(null)");
        xfree(ds);
    }

    if (json_args) {
        char err[128];
        args = json_parse_str(json_args, err, sizeof(err));
        if (!args) printf("Не удалось разобрать аргументы: %s\n", err);
    }

    memset(&ctx, 0, sizeof(ctx));
    ctx.confirm = deny_confirm;
    ctx.progress = progress;
    ctx.ud = NULL;
    ctx.stop_flag = &g_stop;

    res = d->run(args, &ctx);
    if (!res) { printf("РЕЗУЛЬТАТ: NULL\n"); g_fail++; }
    else {
        n = strlen(res);
        printf("---- результат (%lu символов) ----\n", (unsigned long)n);
        if (max_chars && n > max_chars) {
            fwrite(res, 1, max_chars, stdout);
            printf("\n… (обрезано, всего %lu символов)\n", (unsigned long)n);
        } else {
            fputs(res, stdout);
        }
        xfree(res);
    }
    if (args) json_free(args);
}

static void check_table(void)
{
    static const char *names[] = {
        "sysinfo", "profile", "memory", "devices", "devices_all", "drivers", "driver_detail",
        "services", "service_detail", "start_service", "stop_service", "restart_service",
        "set_service_startup", "startup", "processes", "kill", "installed_apps", "eventlog",
        "diskcheck", "health_report", "restore_point", "system_restore_list", "sfc", "chkdsk",
        "clean_temp", "enable_device", "disable_device", "install_driver", "scan_drivers",
        "backup_drivers", "sync_time"
    };
    size_t i;
    int ok = 1;

    printf("\n================ проверка таблицы ================\n");
    printf("Действий в таблице: %lu\n", (unsigned long)g_tools_sys_count);
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        const ToolDef *d = find(names[i]);
        if (!d) { printf("ОТСУТСТВУЕТ: %s\n", names[i]); ok = 0; continue; }
        if (!d->run)  { printf("НЕТ run: %s\n", names[i]); ok = 0; }
        if (!d->desc) { printf("НЕТ desc: %s\n", names[i]); ok = 0; }
        if (!d->usage || !*d->usage) { printf("НЕТ usage: %s\n", names[i]); ok = 0; }
        if (!d->danger || !*d->danger) { printf("НЕТ danger: %s\n", names[i]); ok = 0; }
        if (strcmp(d->danger, "safe") != 0 && strcmp(d->danger, "confirm") != 0 &&
            strcmp(d->danger, "danger") != 0) {
            printf("НЕВЕРНЫЙ danger у %s: %s\n", names[i], d->danger);
            ok = 0;
        }
    }
    printf("Таблица: %s\n", ok ? "ОК" : "ЕСТЬ ПРОБЛЕМЫ");
    if (!ok) g_fail++;
}

/* Проверка отказа: опасное действие при confirm == 0 должно вернуть отказ. */
static void check_deny(void)
{
    static const char *dangerous[] = {
        "start_service", "stop_service", "restart_service", "set_service_startup", "kill",
        "health_report", "restore_point", "sfc", "chkdsk", "clean_temp", "enable_device",
        "disable_device", "install_driver", "backup_drivers", "sync_time"
    };
    size_t i;
    int ok = 1;

    printf("\n================ проверка отказа (confirm=0) ================\n");
    for (i = 0; i < sizeof(dangerous) / sizeof(dangerous[0]); i++) {
        const ToolDef *d = find(dangerous[i]);
        ToolCtx ctx;
        char *res;
        JVal *args = NULL;
        char err[128];

        if (!d) { printf("ОТСУТСТВУЕТ: %s\n", dangerous[i]); ok = 0; continue; }

        /* аргументы: несуществующий путь / несуществующая служба — ничего не выполняется,
         * так как подтверждение возвращает 0. */
        if (strcmp(d->name, "install_driver") == 0)
            args = json_parse_str("{\"path\":\"C:\\\\нет\\\\такого\\\\файла.inf\"}", err, sizeof(err));
        else if (strcmp(d->name, "kill") == 0)
            args = json_parse_str("{\"pid\":999999}", err, sizeof(err));
        else
            args = json_parse_str("{\"name\":\"нет-такой-службы\",\"device_id\":\"нет\",\"drive\":\"C:\"}",
                                  err, sizeof(err));

        memset(&ctx, 0, sizeof(ctx));
        ctx.confirm = deny_confirm;
        ctx.stop_flag = &g_stop;

        res = d->run(args, &ctx);
        if (!res || strstr(res, "отклонил") == NULL) {
            printf("НЕТ ОТКАЗА: %s -> %s\n", dangerous[i], res ? res : "(null)");
            ok = 0;
        } else {
            printf("отказ получен: %-22s -> %s\n", dangerous[i], res);
        }
        xfree(res);
        if (args) json_free(args);
    }

    /* ctx->confirm == NULL — тоже должен быть отказ */
    {
        const ToolDef *d = find("install_driver");
        ToolCtx ctx;
        char *res;
        memset(&ctx, 0, sizeof(ctx));
        ctx.confirm = NULL;
        res = d->run(NULL, &ctx);
        if (!res || strstr(res, "отклонил") == NULL) {
            printf("НЕТ ОТКАЗА при confirm==NULL: %s\n", res ? res : "(null)");
            ok = 0;
        } else {
            printf("отказ при confirm==NULL получен: %s\n", res);
        }
        xfree(res);
    }

    printf("Проверка отказа: %s\n", ok ? "ОК" : "ЕСТЬ ПРОБЛЕМЫ");
    if (!ok) g_fail++;
}

int main(void)
{
    log_init(NULL);

    printf("Agent7XP — тест модуля «Система»\n");
    printf("Действий в таблице: %lu\n", (unsigned long)g_tools_sys_count);

    check_table();
    check_deny();

    /* ---- безопасные действия ---- */
    run_safe("sysinfo", NULL, 4000);
    run_safe("profile", NULL, 6000);
    run_safe("memory", NULL, 3000);
    run_safe("devices", NULL, 4000);
    run_safe("devices_all", "{\"limit\":15}", 4000);
    run_safe("services", "{\"filter\":\"win\"}", 4000);
    run_safe("service_detail", "{\"name\":\"Dnscache\"}", 3000);
    run_safe("startup", NULL, 4000);
    run_safe("processes", "{\"top\":10}", 4000);
    run_safe("installed_apps", NULL, 3000);
    run_safe("eventlog", "{\"log\":\"system\",\"count\":5,\"level\":\"all\"}", 4000);
    run_safe("diskcheck", NULL, 4000);
    run_safe("scan_drivers", "{\"path\":\"C:\\\\Windows\\\\inf\",\"limit\":10}", 3000);

    /* driver_detail: берём первое устройство из devices_all? Здесь — безопасная проверка
     * на несуществующем ID. */
    run_safe("driver_detail", "{\"device_id\":\"НЕТ-ТАКОГО-УСТРОЙСТВА\"}", 2000);

    printf("\nГотово.\n");
    if (g_fail) printf("ИТОГО: проблем %d\n", g_fail);
    else printf("ИТОГО: ОК\n");
    log_close();
    return g_fail ? 1 : 0;
}
