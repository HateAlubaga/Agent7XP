/* headless smoke: init cfg/keys, create window, process messages, done. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include "app.h"
#include "cfg.h"
#include "ui.h"
#include "agent.h"
#include "util.h"

static int click_and_wait(HWND hwnd, int id, const wchar_t *expected)
{
    DWORD start = GetTickCount();
    wchar_t chat[8192];
    int confirmed = 0;
    SendMessageW(hwnd, WM_COMMAND, id, 0);
    do {
        MSG msg;
        while (PeekMessageW(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_APP_AGENT_CONFIRM) {
                AgentConfirmReq *req = (AgentConfirmReq *)msg.lParam;
                wchar_t *title = u8_to_w(req->title);
                confirmed = title && wcsstr(title, expected);
                xfree(title);
                agent_confirm_complete(req, 0);
            } else {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        if (IsWindowEnabled(GetDlgItem(hwnd, 1103))) {
            if (id == 1114 || id == 1119) return confirmed;
            GetDlgItemTextW(hwnd, 1101, chat, 8192);
            return wcsstr(chat, expected) != NULL;
        }
        Sleep(10);
    } while (GetTickCount() - start < 10000);
    return 0;
}

int main(void)
{
    Config cfg;
    UI *u = NULL;
    int ret = 0;

    cfg_defaults(&cfg);
    strcpy(cfg.api_url, "http://127.0.0.1:1");

    u = ui_create(GetModuleHandleW(NULL), &cfg, 1);
    printf("ui_create=%p hwnd=%p\n", (void *)u, (void *)(u ? ui_hwnd(u) : NULL));
    if (u && ui_hwnd(u)) {
        HWND hwnd = ui_hwnd(u);
        RECT r;
        GetWindowRect(GetDlgItem(hwnd, 1101), &r);
        if (r.right - r.left <= 100) { puts("FAIL initial layout"); ret++; }
        RECT small, large;
        HWND input = GetDlgItem(hwnd, 1102);
        GetWindowRect(input, &small);
        SetWindowTextW(input, L"1\r\n2\r\n3\r\n4\r\n5\r\n6");
        GetWindowRect(input, &large);
        if (large.bottom-large.top <= small.bottom-small.top) { puts("FAIL growing input"); ret++; }
        SetWindowTextW(input, L"");
        if (!click_and_wait(hwnd, 1111, L"Сетевые адаптеры")) { puts("FAIL network without key"); ret++; }
        if (!click_and_wait(hwnd, 1112, L"Системный диск")) { puts("FAIL offline diagnosis"); ret++; }
        if (!click_and_wait(hwnd, 1113, L"Устройства с проблемами")) { puts("FAIL devices"); ret++; }
        SendMessageW(hwnd, WM_COMMAND, 1116, 0);
        if (!click_and_wait(hwnd, 1114, L"Отчёт")) { puts("FAIL report confirmation"); ret++; }
        if (!click_and_wait(hwnd, 1119, L"DNS")) { puts("FAIL DNS confirmation"); ret++; }
        ui_destroy(u);
        printf("ui_destroy ok\n");
    } else ret++;
    keys_wipe();
    return ret;
}
