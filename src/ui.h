/* Agent7XP — окно чата. */
#ifndef A7_UI_H
#define A7_UI_H

#include <windows.h>
#include "cfg.h"

/* Виды сообщений в чате. */
enum {
    MSG_USER = 0,
    MSG_AGENT,
    MSG_TOOL,
    MSG_RESULT,
    MSG_PLAN,
    MSG_ERROR,
    MSG_INFO,
    MSG_SYSTEM
};

/* Внутренние сообщения окна. */
#define WM_APP_UI_TEXT   (WM_APP + 10)   /* wParam = вид сообщения, lParam = UTF-8 */
#define WM_APP_UI_STATUS (WM_APP + 11)   /* lParam = UTF-8 текст статуса */
#define WM_APP_UI_BUSY   (WM_APP + 12)   /* wParam = 1/0 — агент занят */
#define WM_APP_UI_APPLY  (WM_APP + 13)   /* применить тему/шрифт после настроек */

typedef struct UI UI;

UI   *ui_create(HINSTANCE inst, Config *cfg, int show_admin_button);
Config *ui_cfg(UI *u);
void  ui_destroy(UI *u);
HWND  ui_hwnd(UI *u);
void  ui_show(UI *u, int cmd_show);
HINSTANCE ui_inst(UI *u);
void  ui_apply_look(UI *u);
int   ui_handle_key(UI *u, const MSG *msg);

/* Добавить готовое сообщение в чат (UTF-8). */
void  ui_add_message(UI *u, int kind, const char *text);

/* Отправить текст от имени пользователя (как будто он его ввёл). */
void  ui_submit_text(UI *u, const char *text);

/* Окно настроек (ui_settings.c). */
void  ui_open_settings(UI *u);

/* Потоковый ответ (можно вызывать из рабочего потока агента). */
void  ui_stream_begin(UI *u);
void  ui_stream_delta(UI *u, const char *text);
void  ui_stream_end(UI *u, const char *full);

#endif /* A7_UI_H */
