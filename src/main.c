/* Agent7XP — entry. console-subsystem + FreeConsole: надёжный запуск
 * окна из EXE без возни с WinMain/CRT-entry на mingw-сборке. */
#include <windows.h>
#include <objbase.h>
#include <commctrl.h>

#include "app.h"
#include "cfg.h"
#include "net.h"
#include "ui.h"
#include "agent.h"
#include "util.h"

int main(void)
{
    Config cfg;
    UI *ui = NULL;
    MSG msg = {0};
    HRESULT com_hr;
    int com_ok;
    int rc = 0;

    FreeConsole(); /* консоль не нужна при запуске из Проводника */

    com_hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    com_ok = SUCCEEDED(com_hr);
    if (!com_ok) {
        com_hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
        com_ok = SUCCEEDED(com_hr);
    }
    InitCommonControls();

    log_init(NULL);
    log_msg("Запуск Agent7XP, pid=%lu", (unsigned long)GetCurrentProcessId());
    net_global_init();

    cfg_defaults(&cfg);
    cfg_load(&cfg);
    keys_init();

    ui = ui_create(GetModuleHandleW(NULL), &cfg, is_admin() ? 1 : 0);
    if (!ui) {
        log_msg("Не удалось создать главное окно");
        MessageBoxW(NULL, L"Не удалось создать окно.", L"Agent7XP", MB_OK | MB_ICONERROR);
        rc = 1;
        goto done;
    }
    ui_show(ui, SW_SHOW);

    if (!cfg.first_run_done) {
        ui_add_message(ui, MSG_SYSTEM,
                       "Что случилось с компьютером?\n\n"
                       "Если пропал интернет, нажмите «Сеть». Если компьютер тормозит, начните с «Диагностики».\n"
                       "Для чата подключите провайдера в «Настройках».");
        cfg.first_run_done = 1;
        cfg_save(&cfg);
    }

    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (ui_handle_key(ui, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    rc = (int)msg.wParam;

done:
    if (ui) ui_destroy(ui);
    keys_wipe();
    net_global_free();
    log_close();
    if (com_ok) CoUninitialize();
    return rc;
}

/* Обёртка для сборки Windows-подсистемы (без консоли): entry WinMain → main(). */
int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmd, int show)
{
    (void)inst; (void)prev; (void)cmd; (void)show;
    return main();
}
