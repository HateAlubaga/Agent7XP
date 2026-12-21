/* Agent7XP — entry. console-subsystem + FreeConsole: надёжный запуск
 * окна из EXE без возни с WinMain/CRT-entry на mingw-сборке. */
#include <windows.h>
#include <objbase.h>
#include <commctrl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "cfg.h"
#include "ui.h"
#include "agent.h"
#include "util.h"

int main(void)
{
    Config cfg;
    UI *ui = NULL;
    MSG msg = {0};

    FreeConsole(); /* консоль не нужна при запуске из Проводника */

    { FILE *lg = fopen("C:\\Users\\Admin\\AppData\\Local\\Temp\\a7_main.log", "a");
      if (lg) { SYSTEMTIME st; GetLocalTime(&st); fprintf(lg, "[%02d:%02d:%02d] main pid=%lu\n", st.wHour, st.wMinute, st.wSecond, GetCurrentProcessId()); fclose(lg); } }

    if (CoInitializeEx(NULL, COINIT_APARTMENTTHREADED) != S_OK) {
        CoInitializeEx(NULL, COINIT_MULTITHREADED);
    }
    InitCommonControls();

    log_init(NULL);

    cfg_defaults(&cfg);
    cfg_load(&cfg);
    keys_init();

    ui = ui_create(GetModuleHandleW(NULL), &cfg, is_admin() ? 1 : 0);
    { FILE *lg = fopen("C:\\Users\\Admin\\AppData\\Local\\Temp\\a7_main.log", "a");
      if (lg) { fprintf(lg, "ui_create=%p hwnd=%p\n", (void*)ui, ui ? (void*)ui_hwnd(ui) : NULL); fclose(lg); } }
    if (!ui) {
        MessageBoxW(NULL, L"Не удалось создать окно.", L"Agent7XP", MB_OK | MB_ICONERROR);
        return 1;
    }
    ui_show(ui, SW_SHOW);

    if (!cfg.first_run_done) {
        ui_add_message(ui, MSG_SYSTEM,
                       "Добро пожаловать в Agent7XP. Это нативный ИИ-агент для диагностики и "
                       "лечения ПК на Windows XP / 7 / 10 / 11.\n\n"
                       "Если API-ключ ещё не задан - откройте «Настройки» → «Ключи» и добавьте его "
                       "(или оставьте встроенный ключ по умолчанию).");
        cfg.first_run_done = 1;
        cfg_save(&cfg);
    }

    { FILE *lg = fopen("C:\\Users\\Admin\\AppData\\Local\\Temp\\a7_main.log", "a");
      if (lg) { fprintf(lg, "loop start\n"); fclose(lg); } }

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (ui) ui_destroy(ui);
    keys_wipe();
    log_close();
    return (int)msg.wParam;
}

/* Обёртка для сборки Windows-подсистемы (без консоли): entry WinMain → main(). */
int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    (void)inst; (void)prev; (void)cmd; (void)show;
    return main();
}
