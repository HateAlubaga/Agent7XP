/* Agent7XP — запуск консольных команд с захватом вывода.
 *
 * Общая база для всех модулей инструментов: команды выполняются скрыто,
 * вывод декодируется из OEM-кодировки (в русской Windows это cp866) в UTF-8.
 * Только API, доступный в Windows XP SP2. */
#include "tools.h"
#include "util.h"

#include <windows.h>
#include <tlhelp32.h>
#include <string.h>
#include <wchar.h>

/* Читает всё, что доступно в канале, без блокировки. Возвращает 1, если
 * прочитано хоть что-то. */
static int drain_pipe(HANDLE h, Str *raw, int *truncated)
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
        if (raw->len < TOOLS_CMD_OUTPUT_LIMIT) {
            size_t room = TOOLS_CMD_OUTPUT_LIMIT - raw->len;
            size_t keep = (size_t)n < room ? (size_t)n : room;
            if (keep) str_add(raw, buf, keep);
            if (keep < (size_t)n) *truncated = 1;
        } else {
            *truncated = 1;
        }
        got = 1;
    }
    return got;
}

typedef struct { const wchar_t *name; const wchar_t *relative; } SystemExe;

static const SystemExe g_system_exes[] = {
    { L"cmd",         L"cmd.exe" },
    { L"ping",        L"ping.exe" },
    { L"tracert",     L"tracert.exe" },
    { L"netsh",       L"netsh.exe" },
    { L"ipconfig",    L"ipconfig.exe" },
    { L"chkdsk",      L"chkdsk.exe" },
    { L"driverquery", L"driverquery.exe" },
    { L"wmic",        L"wbem\\wmic.exe" },
    { L"sfc",         L"sfc.exe" },
    { L"dism",        L"dism.exe" },
    { L"pnputil",     L"pnputil.exe" },
    { L"rundll32",    L"rundll32.exe" },
    { L"w32tm",       L"w32tm.exe" },
    { L"net",         L"net.exe" }
};

static int system_token_match(const wchar_t *token, size_t len, const wchar_t *name)
{
    size_t n = wcslen(name);
    if (len == n) return _wcsnicmp(token, name, n) == 0;
    if (len == n + 4 && _wcsnicmp(token, name, n) == 0 &&
        _wcsicmp(token + n, L".exe") == 0) return 1;
    return 0;
}

int tools_resolve_system_exe(const wchar_t *command, wchar_t *app, size_t app_chars)
{
    const wchar_t *p, *start;
    size_t len, i;
    wchar_t sysdir[MAX_PATH * 2];
    DWORD n;

    if (app && app_chars) app[0] = 0;
    if (!command || !app || app_chars == 0) return -1;
    p = command;
    while (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n') p++;
    if (*p == L'"') {
        p++;
        start = p;
        while (*p && *p != L'"') p++;
    } else {
        start = p;
        while (*p && *p != L' ' && *p != L'\t' && *p != L'\r' && *p != L'\n') p++;
    }
    len = (size_t)(p - start);
    if (!len) return 0;

    for (i = 0; i < sizeof(g_system_exes) / sizeof(g_system_exes[0]); i++) {
        const wchar_t *rel;
        size_t syslen, rellen;
        if (!system_token_match(start, len, g_system_exes[i].name)) continue;
        n = GetSystemDirectoryW(sysdir, (DWORD)(sizeof(sysdir) / sizeof(sysdir[0])));
        if (!n || n >= sizeof(sysdir) / sizeof(sysdir[0])) return -1;
        syslen = wcslen(sysdir);
        rel = g_system_exes[i].relative;
        rellen = wcslen(rel);
        if (syslen + 1 + rellen + 1 > app_chars) return -1;
        memcpy(app, sysdir, syslen * sizeof(wchar_t));
        app[syslen] = L'\\';
        memcpy(app + syslen + 1, rel, (rellen + 1) * sizeof(wchar_t));
        return 1;
    }
    return 0;
}

/* Fallback для систем, где процесс уже принадлежит job и AssignProcessToJobObject
 * запрещает вложенность (до Windows 8). Сверка creation time уменьшает риск
 * завершения несвязанного процесса при повторном использовании PID. */
static void terminate_descendants(DWORD pid, const FILETIME *root_created, int depth)
{
    HANDLE snap;
    PROCESSENTRY32W pe;
    if (depth > 32 || pid == GetCurrentProcessId()) return;
    snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    memset(&pe, 0, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            HANDLE child;
            FILETIME ct, ex, kt, ut;
            if (pe.th32ParentProcessID != pid || pe.th32ProcessID == GetCurrentProcessId()) continue;
            child = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_INFORMATION,
                                FALSE, pe.th32ProcessID);
            if (!child) continue;
            if (!GetProcessTimes(child, &ct, &ex, &kt, &ut) ||
                CompareFileTime(&ct, root_created) < 0) {
                CloseHandle(child);
                continue;
            }
            terminate_descendants(pe.th32ProcessID, root_created, depth + 1);
            TerminateProcess(child, 1);
            CloseHandle(child);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

static HANDLE create_tree_job(HANDLE process)
{
    HANDLE job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info;
    if (!job) return NULL;
    memset(&info, 0, sizeof(info));
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation,
                                 &info, sizeof(info)) ||
        !AssignProcessToJobObject(job, process)) {
        CloseHandle(job);
        return NULL;
    }
    return job;
}

static void terminate_tree(PROCESS_INFORMATION *pi, HANDLE *job)
{
    if (*job) {
        CloseHandle(*job);       /* KILL_ON_JOB_CLOSE завершает всё дерево */
        *job = NULL;
    } else {
        FILETIME ct, ex, kt, ut;
        if (GetProcessTimes(pi->hProcess, &ct, &ex, &kt, &ut))
            terminate_descendants(pi->dwProcessId, &ct, 0);
        TerminateProcess(pi->hProcess, 1);
    }
    if (WaitForSingleObject(pi->hProcess, 3000) != WAIT_OBJECT_0) {
        TerminateProcess(pi->hProcess, 1);
        WaitForSingleObject(pi->hProcess, 3000);
    }
}

char *tools_run_cmd(const char *command, int timeout_ms, int *exit_code,
                    volatile LONG *stop_flag)
{
    SECURITY_ATTRIBUTES sa;
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    HANDLE rd = NULL, wr = NULL;
    HANDLE job = NULL;
    wchar_t *wcmd = NULL;
    wchar_t app[MAX_PATH * 2];
    int app_resolved;
    Str raw;
    char *out_text = NULL;
    Str res;
    DWORD code = 0;
    int timed_out = 0;
    int stopped = 0;
    int truncated = 0;
    double t0;

    if (exit_code) *exit_code = -1;
    if (!command || !*command) return xstrdup("Пустая команда.");
    if (stop_flag && *stop_flag) return xstrdup("Остановлено пользователем до запуска команды.");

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

    app_resolved = tools_resolve_system_exe((const wchar_t *)wcmd, app,
                                            sizeof(app) / sizeof(app[0]));
    if (app_resolved < 0) {
        CloseHandle(rd);
        CloseHandle(wr);
        xfree(wcmd);
        return xstrdup("Не удалось безопасно определить путь к системной утилите.");
    }

    if (!CreateProcessW(app_resolved > 0 ? app : NULL, wcmd, NULL, NULL, TRUE,
                        CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, NULL, &si, &pi)) {
        DWORD err = GetLastError();
        CloseHandle(rd);
        CloseHandle(wr);
        xfree(wcmd);
        str_addf(&res, "Не удалось запустить процесс (код ошибки %lu).", (unsigned long)err);
        return str_take(&res);
    }
    xfree(wcmd);
    wcmd = NULL;
    job = create_tree_job(pi.hProcess);
    if (ResumeThread(pi.hThread) == (DWORD)-1) {
        DWORD err = GetLastError();
        terminate_tree(&pi, &job);
        CloseHandle(rd);
        CloseHandle(wr);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        str_addf(&res, "Не удалось запустить процесс (код ошибки %lu).", (unsigned long)err);
        return str_take(&res);
    }
    CloseHandle(wr);
    wr = NULL;

    if (timeout_ms <= 0) timeout_ms = 120000;
    t0 = now_ms();

    for (;;) {
        int alive;
        drain_pipe(rd, &raw, &truncated);

        alive = (WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT);
        if (!alive) break;

        if (stop_flag && *stop_flag) { stopped = 1; break; }
        if (now_ms() - t0 > (double)timeout_ms) { timed_out = 1; break; }
        Sleep(40);
    }

    if (timed_out || stopped) {
        terminate_tree(&pi, &job);
    } else if (job) {
        /* Корневой процесс завершился: не оставляем фоновых потомков команды. */
        CloseHandle(job);
        job = NULL;
    }

    /* Дочитываем остаток вывода после завершения. */
    {
        double t1 = now_ms();
        for (;;) {
            if (!drain_pipe(rd, &raw, &truncated)) break;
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
    if (truncated) str_addf(&res, " (вывод обрезан до %u байт)", TOOLS_CMD_OUTPUT_LIMIT);
    str_addline(&res, "");
    if (out_text && *out_text) {
        str_addz(&res, out_text);
    } else {
        str_addz(&res, "(вывода нет)");
    }
    xfree(out_text);

    return str_take(&res);
}
