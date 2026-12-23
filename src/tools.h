/* Agent7XP — инструменты (действия) агента: диагностика, лечение, файлы, ввод. */
#ifndef A7_TOOLS_H
#define A7_TOOLS_H

#include "util.h"
#include "json.h"

/* Подтверждение опасного действия. Возвращает 1 = разрешено, 0 = отказ.
 * Вызывается из рабочего потока; реализация обязана переключиться в UI-поток. */
typedef int  (*ToolConfirmFn)(const char *title, const char *text, void *ud);
typedef void (*ToolProgressFn)(const char *msg, void *ud);

typedef struct {
    ToolConfirmFn  confirm;      /* NULL = опасные действия запрещены */
    ToolProgressFn progress;     /* NULL = без прогресса */
    void          *ud;
    volatile LONG *stop_flag;    /* != NULL: при *stop_flag != 0 действие прерывается */
} ToolCtx;

/* Описание одного действия. desc/run могут быть NULL:
 *  - desc == NULL  -> используется tools_generic_desc();
 *  - run  == NULL  -> действие не реализовано в этом модуле. */
typedef struct {
    const char *name;        /* имя действия, как его пишет модель */
    const char *danger;      /* "safe" | "confirm" | "danger" */
    const char *usage;       /* строка для системного промпта, напр. {"action":"ping","host":"8.8.8.8"} */
    char *(*desc)(const JVal *args);                        /* по-русски, malloc */
    char *(*run)(const JVal *args, ToolCtx *ctx);           /* результат, malloc, UTF-8 */
} ToolDef;

/* Таблицы действий модулей (реализуются в tools_sys.c / tools_net.c / tools_fs.c). */
extern const ToolDef  g_tools_sys[];
extern const size_t   g_tools_sys_count;
extern const ToolDef  g_tools_net[];
extern const size_t   g_tools_net_count;
extern const ToolDef  g_tools_fs[];
extern const size_t   g_tools_fs_count;

/* Общий каталог (объединяет таблицы модулей). */
const ToolDef *tools_find(const char *action);
size_t         tools_total(void);
const ToolDef *tools_at(size_t i);

int   tool_is_dangerous(const char *action);   /* 1 = требует подтверждения */
char *tool_describe(const char *action, const JVal *args);          /* malloc, по-русски */
char *tool_execute(const char *action, const JVal *args, ToolCtx *ctx); /* malloc, UTF-8 */

/* Текст для системного промпта: полный каталог действий с пометками опасности. */
void  tools_prompt_section(Str *out);

/* Утилиты для модулей инструментов. */
char *tools_generic_desc(const char *action, const JVal *args);  /* "Выполняю: <action>" */
/* Максимум сохраняемого OEM/UTF-8 вывода одной команды. Излишек читается и
 * отбрасывается, чтобы ребёнок не заблокировался на заполненном pipe. */
#define TOOLS_CMD_OUTPUT_LIMIT (256u * 1024u)

/* Запустить консольную команду с захватом вывода. Возвращает UTF-8 текст
 * (код возврата + stdout + stderr, декодированный из OEM-кодировки), malloc.
 * timeout_ms = 0 -> 120000. Код возврата пишется в *exit_code (может быть NULL). */
char *tools_run_cmd(const char *command, int timeout_ms, int *exit_code, volatile LONG *stop_flag);

/* Для известной системной утилиты без пути возвращает абсолютный путь в
 * System32 (wmic — в System32\\wbem). 1 = resolved, 0 = не системная утилита,
 * -1 = утилита распознана, но безопасный путь построить нельзя. */
int tools_resolve_system_exe(const wchar_t *command, wchar_t *app, size_t app_chars);

#ifdef A7XP_TEST_HOOKS
/* Изолированные тестовые seams; в production-сборке отсутствуют. */
void tools_fs_test_set_send_input(void *fn);
void tools_net_test_set_request(void *fn);
void tools_net_test_set_run_cmd(void *fn);
void tools_sys_test_clean_dir(const wchar_t *root, unsigned long *count,
                              unsigned long *skipped);
DWORD tools_sys_test_eventlog_capacity(DWORD current, DWORD needed, DWORD error);
void tools_sys_test_init_propchange(void *params, int enable);
#endif

#endif /* A7_TOOLS_H */
