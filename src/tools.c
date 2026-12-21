/* Agent7XP — диспетчер действий: объединяет таблицы модулей, даёт каталог
 * для системного промпта и выполняет действия. */
#include "tools.h"

#include <string.h>

/* ---------------- поиск и обход ---------------- */

static const ToolDef *find_in(const ToolDef *tab, size_t n, const char *name)
{
    size_t i;
    if (!tab || !name) return NULL;
    for (i = 0; i < n; i++) {
        if (tab[i].name && strcmp(tab[i].name, name) == 0) return &tab[i];
    }
    return NULL;
}

const ToolDef *tools_find(const char *action)
{
    const ToolDef *d;
    if (!action || !*action) return NULL;
    d = find_in(g_tools_sys, g_tools_sys_count, action);
    if (d) return d;
    d = find_in(g_tools_net, g_tools_net_count, action);
    if (d) return d;
    return find_in(g_tools_fs, g_tools_fs_count, action);
}

size_t tools_total(void)
{
    return g_tools_sys_count + g_tools_net_count + g_tools_fs_count;
}

const ToolDef *tools_at(size_t i)
{
    if (i < g_tools_sys_count) return &g_tools_sys[i];
    i -= g_tools_sys_count;
    if (i < g_tools_net_count) return &g_tools_net[i];
    i -= g_tools_net_count;
    if (i < g_tools_fs_count) return &g_tools_fs[i];
    return NULL;
}

int tool_is_dangerous(const char *action)
{
    const ToolDef *d = tools_find(action);
    if (!d || !d->danger) return 1;              /* неизвестное — считаем опасным */
    return strcmp(d->danger, "safe") != 0;
}

/* ---------------- описание ---------------- */

char *tools_generic_desc(const char *action, const JVal *args)
{
    Str s;
    str_init(&s);
    str_addf(&s, "Выполняю действие: %s", action ? action : "?");

    if (args && args->type == J_OBJ && args->u.obj.count > 0) {
        size_t i;
        int first = 1;
        str_addz(&s, " (");
        for (i = 0; i < args->u.obj.count; i++) {
            const char *k = args->u.obj.keys[i];
            const JVal *v = args->u.obj.vals[i];
            if (!k || strcmp(k, "action") == 0) continue;
            if (!first) str_addz(&s, ", ");
            first = 0;
            str_addf(&s, "%s=", k);
            if (v && v->type == J_STR) {
                /* длинные значения обрезаем, чтобы не засорять чат */
                size_t len = v->u.str.len;
                if (len > 80) {
                    str_add(&s, v->u.str.s, 80);
                    str_addz(&s, "…");
                } else {
                    str_addz(&s, v->u.str.s);
                }
            } else if (v && v->type == J_NUM) {
                str_addf(&s, "%g", v->u.n);
            } else if (v && v->type == J_BOOL) {
                str_addz(&s, v->u.b ? "да" : "нет");
            } else {
                str_addz(&s, "…");
            }
        }
        str_addch(&s, ')');
    }
    return str_take(&s);
}

char *tool_describe(const char *action, const JVal *args)
{
    const ToolDef *d = tools_find(action);
    if (!d) {
        Str s;
        str_init(&s);
        str_addf(&s, "Неизвестное действие: %s", action ? action : "?");
        return str_take(&s);
    }
    if (d->desc) {
        char *r = d->desc(args);
        if (r) return r;
    }
    return tools_generic_desc(action, args);
}

/* ---------------- выполнение ---------------- */

char *tool_execute(const char *action, const JVal *args, ToolCtx *ctx)
{
    const ToolDef *d = tools_find(action);
    ToolCtx local;

    if (!d) {
        Str s;
        str_init(&s);
        str_addf(&s, "Неизвестное действие: %s", action ? action : "?");
        return str_take(&s);
    }
    if (!d->run) {
        Str s;
        str_init(&s);
        str_addf(&s, "Действие \"%s\" не реализовано в этой сборке.", d->name);
        return str_take(&s);
    }

    if (!ctx) {
        memset(&local, 0, sizeof(local));
        ctx = &local;
    }
    return d->run(args, ctx);
}

/* ---------------- каталог для системного промпта ---------------- */

static void write_group(Str *out, const char *title, const char *danger)
{
    size_t i, total = tools_total();
    int written = 0;

    for (i = 0; i < total; i++) {
        const ToolDef *d = tools_at(i);
        if (!d || !d->name) continue;
        if (strcmp(d->danger ? d->danger : "safe", danger) != 0) continue;
        if (!written) {
            str_addline(out, "");
            str_addline(out, "%s", title);
            written = 1;
        }
        str_addline(out, "  %s", d->usage ? d->usage : "");
    }
}

void tools_prompt_section(Str *out)
{
    if (!out) return;
    str_addline(out, "ДОСТУПНЫЕ ДЕЙСТВИЯ (каждое — один JSON-объект в ответе):");
    write_group(out, "Диагностика и чтение (выполняются сразу, подтверждения не требуют):",
                "safe");
    write_group(out, "Действия, требующие подтверждения пользователя:", "confirm");
    write_group(out, "Опасные действия (требуют подтверждения и помечаются в чате):",
                "danger");
}
