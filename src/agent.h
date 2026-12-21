/* Agent7XP — агентский цикл: обращение к модели, разбор JSON-действий,
 * выполнение инструментов, диалог с пользователем. */
#ifndef A7_AGENT_H
#define A7_AGENT_H

#include <windows.h>
#include "cfg.h"

/* Сообщения, которые агент посылает окну. lParam — строка UTF-8
 * (освобождается получателем через xfree), если не сказано иное. */
#define WM_APP_AGENT_EVENT   (WM_APP + 1)
#define WM_APP_AGENT_CONFIRM (WM_APP + 2)

typedef enum {
    AE_STATUS = 1,      /* текст в строке состояния */
    AE_INFO,            /* информационное сообщение в чате */
    AE_PLAN,            /* [план] ... */
    AE_TOOL,            /* описание выполняемого действия */
    AE_TOOL_RESULT,     /* результат действия */
    AE_ANSWER_BEGIN,    /* начался потоковый ответ агента */
    AE_ANSWER_DELTA,    /* кусок текста ответа */
    AE_ANSWER_END,      /* ответ закончен; lParam — полный текст (для перерисовки) */
    AE_ERROR,           /* ошибка */
    AE_DONE             /* цикл завершён, можно снова вводить */
} AgentEventType;

/* Запрос подтверждения. Окно показывает диалог, пишет result и вызывает SetEvent. */
typedef struct {
    char  *title;
    char  *text;
    HANDLE event;
    int    result;      /* 1 = разрешено, 0 = отказ */
} AgentConfirmReq;

typedef struct Agent Agent;

Agent *agent_create(HWND hwnd_notify, Config *cfg);
void   agent_set_hwnd(Agent *a, HWND hwnd);
void   agent_destroy(Agent *a);

/* Поставить задачу в работу. 0 = агент занят. */
int    agent_submit(Agent *a, const char *user_text_utf8);
void   agent_stop(Agent *a);
int    agent_busy(Agent *a);
void   agent_clear_history(Agent *a);

/* Синхронные проверки для окна настроек (вызывать из рабочего потока). */
int    agent_test_connection(const char *url, const char *key, const char *model,
                             char *err, size_t errlen);
/* Список моделей: malloc-строка, id моделей через '\n'. NULL при ошибке. */
char  *agent_list_models(const char *models_url, const char *key,
                         char *err, size_t errlen);

#endif /* A7_AGENT_H */
