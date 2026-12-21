/* headless smoke: init cfg/keys, create window, process messages, done. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "app.h"
#include "cfg.h"
#include "ui.h"
#include "agent.h"
#include "util.h"

int main(void)
{
    Config cfg;
    UI *u = NULL;
    int ret = 0;

    cfg_defaults(&cfg);
    cfg_load(&cfg);
    printf("cfg_load=%d api_url=%s\n", ret, cfg.api_url);
    keys_init();

    u = ui_create(GetModuleHandleW(NULL), &cfg, 1);
    printf("ui_create=%p hwnd=%p\n", (void *)u, (void *)(u ? ui_hwnd(u) : NULL));
    if (u && ui_hwnd(u)) {
        MSG msg;
        ShowWindow(ui_hwnd(u), SW_SHOW);
        UpdateWindow(ui_hwnd(u));
        ui_add_message(u, MSG_SYSTEM, "РџСЂРёРІРµС‚, headless-СЂРµР¶РёРј СЂР°Р±РѕС‚Р°РµС‚.");
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        ui_destroy(u);
        printf("ui_destroy ok\n");
    }
    keys_wipe();
    return 0;
}
