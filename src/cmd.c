/* Agent7XP — запуск консольных команд с захватом вывода.
 *
 * Общая база для всех модулей инструментов: команды выполняются скрыто,
 * вывод декодируется из OEM-кодировки (в русской Windows это cp866) в UTF-8.
 * Только API, доступный в Windows XP SP2. */
#include "tools.h"
#include "util.h"

#include <windows.h>
#include <string.h>

/* Читает всё, что доступно в канале, без блокировки. Возвращает 1, если
 * прочитано хоть что-то. */
static int drain_pipe(HANDLE h, Str *raw)
{
    DWORD avail = 0;
    int got = 0;
    char buf[4096];

    for (;;) {
        DWORD n = 0;
        if (!PeekNamedPipe(h, NULL, 0, NULL, &avail, NULL)) break;
        if (avail == 0) break;
        if (avail > sizeof(buf)) avail = sizeof(buf);
        if (!ReadFile(h, buf, avail, &n, NULL) || n == 0) break;
        str_add(raw, buf, (size_t)n);
        got = 1;
    }
    return got;
}

char *tools_run_cmd(const char *command, int timeout_ms, int *exit_code,
                    volatile LONG *stop_flag)
{
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE rd = NULL, wr = NULL;
    wchar_t *wcmd = NULL;
    Str raw;
    char *out_text = NULL;
    Str res;
    DWORD code = 0;
    int timed_out = 0;
    int stopped = 0;
    double t0;

    if (exit_code) *exit_code = -1;
    if (!command || !*command) return xstrdup("Пустая команда.");

    str_init(&raw);
    str_init(&res);

    wcmd = u8_to_w(command);
    if (!wcmd) return xstrdup("Не удалось преобразовать команду.");

    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    sa.lpSecurityDescriptor = NULL;

    if (!CreatePipe(&rd, &wr, &sa, 64 * 1024)) {
        xfree(wcmd);
        return xstrdup("Не удалось создать канал вывода.");
    }
    /* Второй конец не должен наследоваться потомком. */
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);

    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = NULL;

    ZeroMemory(&pi, sizeof(pi));

    if (!CreateProcessW(NULL, wcmd, NULL, NULL, TRUE,
                        CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        DWORD err = GetLastError();
        CloseHandle(rd);
        CloseHandle(wr);
        xfree(wcmd);
        str_addf(&res, "Не удалось запустить процесс (код ошибки %lu).", (unsigned long)err);
        return str_take(&res);
    }
    xfree(wcmd);
    CloseHandle(wr);
    wr = NULL;

    if (timeout_ms <= 0) timeout_ms = 120000;
    t0 = now_ms();

    for (;;) {
        int alive;
        drain_pipe(rd, &raw);

        alive = (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT);
        if (!alive) break;

        if (stop_flag && *stop_flag) { stopped = 1; break; }
        if (now_ms() - t0 > (double)timeout_ms) { timed_out = 1; break; }
        Sleep(40);
    }

    if (timed_out || stopped) {
        TerminateProcess(pi.hProcess, 1);
        WaitForSingleObject(pi.hProcess, 3000);
    }

    /* Дочитываем остаток вывода после завершения. */
    {
        double t1 = now_ms();
        for (;;) {
            if (!drain_pipe(rd, &raw)) break;
            if (now_ms() - t1 > 2000.0) break;
            Sleep(20);
        }
    }

    GetExitCodeProcess(pi.hProcess, &code);
    if (exit_code) *exit_code = (int)code;

    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    out_text = cp_to_u8_auto(raw.data ? raw.data : "", raw.len);
    str_free(&raw);

    str_addf(&res, "Код возврата: %lu", (unsigned long)code);
    if (timed_out) str_addz(&res, " (превышено время ожидания)");
    if (stopped) str_addz(&res, " (остановлено пользователем)");
    str_addline(&res, "");
    if (out_text && *out_text) {
        str_addz(&res, out_text);
    } else {
        str_addz(&res, "(вывода нет)");
    }
    xfree(out_text);

    return str_take(&res);
}
